// Update network tests: the controller against a scripted loopback HTTP server. Every failure must end in a
// terminal state that offers a retry, and a retry must start clean.
// Run: cfb-update-network-tests

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <trg/download.h>

#include "updater/sha256.h"
#include <miniz.h>
#include "updater/update_controller.h"
#include "updater/update_paths.h"
#include "updater/update_platform.h"
#include "support/test_isolation.h"

using namespace trg::update;

namespace {

int g_failures = 0;
int g_checks = 0;

#define CHECK(cond)                                                 \
  do {                                                              \
    ++g_checks;                                                     \
    if (!(cond)) {                                                  \
      ++g_failures;                                                 \
      std::printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); \
    }                                                               \
  } while (0)

#ifdef _WIN32
using Socket = SOCKET;
constexpr Socket kNoSocket = INVALID_SOCKET;
constexpr int kNoSignal = 0;
void CloseSocket(Socket s) { closesocket(s); }
#else
using Socket = int;
constexpr Socket kNoSocket = -1;
constexpr int kNoSignal = MSG_NOSIGNAL;
void CloseSocket(Socket s) { close(s); }
#endif

bool Readable(Socket socket, int milliseconds) {
  fd_set set;
  FD_ZERO(&set);
  FD_SET(socket, &set);
  timeval timeout{milliseconds / 1000, (milliseconds % 1000) * 1000};
  return select(int(socket) + 1, &set, nullptr, nullptr, &timeout) > 0;
}

struct Step {
  enum class Kind { kBody, kStatus, kRedirect, kCutShort, kStall };
  Kind kind = Kind::kBody;
  int status = 200;
  std::string body;
  std::string location;
};

Step Body(std::string body) { return {Step::Kind::kBody, 200, std::move(body), {}}; }
Step Status(int status) { return {Step::Kind::kStatus, status, "unavailable", {}}; }
Step Redirect(std::string location) { return {Step::Kind::kRedirect, 302, {}, std::move(location)}; }
Step CutShort(std::string body) { return {Step::Kind::kCutShort, 200, std::move(body), {}}; }
Step Stall(std::string body) { return {Step::Kind::kStall, 200, std::move(body), {}}; }

// Serves one connection at a time. A path's steps answer its requests in order; the last one repeats.
class Server {
 public:
  Server() {
#ifdef _WIN32
    WSADATA data;
    WSAStartup(MAKEWORD(2, 2), &data);
#endif
    listener_ = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = 0;
    bind(listener_, reinterpret_cast<sockaddr*>(&address), sizeof(address));
    listen(listener_, 8);
    socklen_t length = sizeof(address);
    getsockname(listener_, reinterpret_cast<sockaddr*>(&address), &length);
    port_ = ntohs(address.sin_port);
    thread_ = std::thread([this] { Run(); });
  }
  ~Server() {
    stop_ = true;
    thread_.join();
    CloseSocket(listener_);
#ifdef _WIN32
    WSACleanup();
#endif
  }

  std::string Url(const std::string& path) const { return "http://127.0.0.1:" + std::to_string(port_) + path; }
  bool Allows(const std::string& url) const { return url.rfind(Url("/"), 0) == 0; }

  void Script(const std::string& path, std::vector<Step> steps) {
    std::lock_guard<std::mutex> lock(mutex_);
    scripts_[path] = std::move(steps);
    counts_[path] = 0;
  }
  int Requests(const std::string& path) {
    std::lock_guard<std::mutex> lock(mutex_);
    return counts_[path];
  }

 private:
  void Run() {
    while (!stop_) {
      if (!Readable(listener_, 50)) {
        continue;
      }
      const Socket client = accept(listener_, nullptr, nullptr);
      if (client != kNoSocket) {
        Serve(client);
        CloseSocket(client);
      }
    }
  }

  void Send(Socket client, const std::string& text) { send(client, text.data(), int(text.size()), kNoSignal); }

  void Serve(Socket client) {
    std::string request;
    char buffer[2048];
    while (request.find("\r\n\r\n") == std::string::npos && Readable(client, 2000)) {
      const int count = recv(client, buffer, sizeof(buffer), 0);
      if (count <= 0) {
        return;
      }
      request.append(buffer, size_t(count));
    }
    const size_t start = request.find(' ');
    const size_t end = request.find(' ', start + 1);
    if (start == std::string::npos || end == std::string::npos) {
      return;
    }
    const std::string path = request.substr(start + 1, end - start - 1);

    Step step = Status(404);
    {
      std::lock_guard<std::mutex> lock(mutex_);
      const auto script = scripts_.find(path);
      if (script != scripts_.end()) {
        const int index = counts_[path]++;
        step = script->second[std::min<size_t>(size_t(index), script->second.size() - 1)];
      }
    }

    const auto head = [&](int status, size_t length, const std::string& extra) {
      return "HTTP/1.1 " + std::to_string(status) + " Scripted\r\nContent-Length: " + std::to_string(length) +
             "\r\nConnection: close\r\n" + extra + "\r\n";
    };
    switch (step.kind) {
      case Step::Kind::kBody:
      case Step::Kind::kStatus:
        Send(client, head(step.status, step.body.size(), "") + step.body);
        break;
      case Step::Kind::kRedirect:
        Send(client, head(step.status, 0, "Location: " + step.location + "\r\n"));
        break;
      case Step::Kind::kCutShort:
        Send(client, head(200, step.body.size(), "") + step.body.substr(0, step.body.size() / 2));
        break;
      case Step::Kind::kStall:
        Send(client, head(200, step.body.size(), "") + step.body.substr(0, step.body.size() / 2));
        while (!stop_ && Readable(client, 50) == false) {
        }
        break;
    }
  }

  Socket listener_ = kNoSocket;
  unsigned short port_ = 0;
  std::atomic<bool> stop_{false};
  std::thread thread_;
  std::mutex mutex_;
  std::map<std::string, std::vector<Step>> scripts_;
  std::map<std::string, int> counts_;
};

class TempDir {
 public:
  TempDir() : dir_("cfb-update-network-tests", CFB_SOURCE_DIR) {
    if (!dir_.ok()) {
      std::printf("BLOCKED: cannot create an isolated test folder\n");
      std::exit(isolation::kBlockedExitCode);
    }
    path = dir_.path();
  }
  std::filesystem::path path;

 private:
  isolation::IsolatedTempDir dir_;
};

std::string MakeZip(const std::string& name, const std::string& content) {
  mz_zip_archive archive{};
  if (mz_zip_writer_init_heap(&archive, 0, 0) == MZ_FALSE ||
      mz_zip_writer_add_mem(&archive, name.c_str(), content.data(), content.size(), MZ_BEST_COMPRESSION) == MZ_FALSE) {
    return {};
  }
  void* data = nullptr;
  size_t size = 0;
  std::string result;
  if (mz_zip_writer_finalize_heap_archive(&archive, &data, &size) != MZ_FALSE) {
    result.assign(static_cast<const char*>(data), size);
    mz_free(data);
  }
  mz_zip_writer_end(&archive);
  return result;
}

constexpr const char* kPackageName = "Package-v1.1.0.zip";
constexpr const char* kChecksumName = "Package-v1.1.0.zip.sha256";

struct Fixture {
  Server server;
  TempDir temp;
  std::string package = MakeZip("app.exe", "new launcher");

  std::string ReleaseJson(bool with_digest) {
    const std::string digest = with_digest ? ",\"digest\":\"sha256:" + Sha256Hex(package) + "\"" : std::string();
    const std::string checksum = "{\"name\":\"" + std::string(kChecksumName) + "\",\"browser_download_url\":\"" +
                                 server.Url("/checksum") + "\",\"size\":100}";
    return "{\"tag_name\":\"v1.1.0\",\"draft\":false,\"prerelease\":false,\"html_url\":\"" + server.Url("/page") +
           "\",\"assets\":[{\"name\":\"" + kPackageName + "\",\"browser_download_url\":\"" + server.Url("/package") +
           "\",\"size\":" + std::to_string(package.size()) + digest + "}," + checksum + "]}";
  }

  UpdateConfig Config() {
    UpdateConfig config;
    config.current_version = "1.0.0";
    config.releases_url = server.Url("/release");
    config.user_agent = "update-network-tests";
    config.asset_name = [](const SemanticVersion&) { return std::string(kPackageName); };
    config.checksum_asset_name = [](const SemanticVersion&) { return std::string(kChecksumName); };
    config.install_dir = temp.path / "install";
    config.restart_executable = config.install_dir / "app.exe";
    config.required_staged_files = {"app.exe"};
    config.install_supported = true;
    config.url_filter = [this](const std::string& url) { return server.Allows(url); };
    config.connect_timeout_ms = 2000;
    config.receive_timeout_ms = 400;
    return config;
  }

  void ServeRelease(bool with_digest) { server.Script("/release", {Body(ReleaseJson(with_digest))}); }
  void ServeChecksum() { server.Script("/checksum", {Body(Sha256Hex(package) + "  " + kPackageName + "\n")}); }
};

bool Working(UpdateState state) {
  return state == UpdateState::kChecking || state == UpdateState::kDownloading || state == UpdateState::kVerifying;
}

// Polls like the launcher does until the controller leaves its working states, or the deadline passes.
UpdateSnapshot Settle(UpdateController& controller, int limit_ms = 15000) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(limit_ms);
  do {
    controller.Poll();
    if (!Working(controller.snapshot().state) && !controller.Busy()) {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  } while (std::chrono::steady_clock::now() < deadline);
  return controller.snapshot();
}

UpdateSnapshot CheckAndSettle(UpdateController& controller) {
  controller.StartCheck(true);
  return Settle(controller);
}

UpdateSnapshot DownloadAndSettle(UpdateController& controller) {
  controller.StartDownload();
  return Settle(controller);
}

UpdateSnapshot RetryAndSettle(UpdateController& controller) {
  controller.Retry();
  return Settle(controller);
}

int Workspaces() {
  int count = 0;
  const std::string prefix = std::string(kWorkspacePrefix) + std::to_string(CurrentProcessId()) + "-";
  std::error_code ec;
  for (std::filesystem::directory_iterator it(std::filesystem::temp_directory_path(), ec), end; !ec && it != end;
       it.increment(ec)) {
    if (Utf8Path(it->path().filename()).rfind(prefix, 0) == 0) {
      ++count;
    }
  }
  return count;
}

void ExpectFailedWithRetry(const UpdateSnapshot& snapshot) {
  CHECK(snapshot.state == UpdateState::kFailed);
  CHECK(snapshot.retry_available);
  CHECK(!snapshot.error.empty());
}

bool WaitFor(const std::function<bool()>& condition, int limit_ms = 5000) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(limit_ms);
  while (!condition()) {
    if (std::chrono::steady_clock::now() >= deadline) {
      return false;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return true;
}

// The transport repeats a passing fault twice, 1 s and 2 s apart, before the controller sees a failure.
constexpr int kAttempts = 3;

std::vector<Step> Exhausting(const Step& fault, Step then, int operations = 1) {
  std::vector<Step> steps(size_t(operations) * kAttempts, fault);
  steps.push_back(std::move(then));
  return steps;
}

void TestReleaseCheckFailures() {
  std::printf("release check failures\n");
  Fixture fixture;
  UpdateController controller(fixture.Config());

  fixture.server.Script("/release", Exhausting(Status(504), Body(fixture.ReleaseJson(true))));
  UpdateSnapshot snapshot = CheckAndSettle(controller);
  ExpectFailedWithRetry(snapshot);
  CHECK(snapshot.retry_check);
  CHECK(snapshot.error.find("504") != std::string::npos);
  CHECK(fixture.server.Requests("/release") == kAttempts);
  snapshot = RetryAndSettle(controller);
  CHECK(snapshot.state == UpdateState::kAvailable);
  CHECK(snapshot.latest_version == "1.1.0");
  CHECK(fixture.server.Requests("/release") == kAttempts + 1);

  Fixture closed;
  UpdateController closed_controller(closed.Config());
  closed.server.Script("/release",
                       Exhausting(CutShort(closed.ReleaseJson(true)), Body(closed.ReleaseJson(true))));
  snapshot = CheckAndSettle(closed_controller);
  ExpectFailedWithRetry(snapshot);
  CHECK(snapshot.error.find("interrupted") != std::string::npos);
  CHECK(closed.server.Requests("/release") == kAttempts);
  snapshot = RetryAndSettle(closed_controller);
  CHECK(snapshot.state == UpdateState::kAvailable);

  Fixture stalled;
  UpdateController stalled_controller(stalled.Config());
  stalled.server.Script("/release", Exhausting(Stall(stalled.ReleaseJson(true)), Body(stalled.ReleaseJson(true))));
  const auto started = std::chrono::steady_clock::now();
  snapshot = CheckAndSettle(stalled_controller);
  ExpectFailedWithRetry(snapshot);
  CHECK(std::chrono::steady_clock::now() - started < std::chrono::seconds(10));
  CHECK(stalled.server.Requests("/release") == kAttempts);
  snapshot = RetryAndSettle(stalled_controller);
  CHECK(snapshot.state == UpdateState::kAvailable);

  Fixture large;
  UpdateController large_controller(large.Config());
  large.server.Script("/release", {Body(std::string(size_t(5) << 20, ' '))});
  ExpectFailedWithRetry(CheckAndSettle(large_controller));
  CHECK(large.server.Requests("/release") == 1);
}

void TestChecksumFailures() {
  std::printf("checksum request failures\n");
  Fixture fixture;
  UpdateController controller(fixture.Config());
  fixture.ServeRelease(false);
  fixture.server.Script("/package", {Body(fixture.package)});
  fixture.server.Script("/checksum", Exhausting(Status(504), Body(Sha256Hex(fixture.package) + "  " +
                                                                  kPackageName + "\n")));
  CHECK(CheckAndSettle(controller).state == UpdateState::kAvailable);

  const int workspaces = Workspaces();
  UpdateSnapshot snapshot = DownloadAndSettle(controller);
  ExpectFailedWithRetry(snapshot);
  CHECK(!snapshot.retry_check);
  CHECK(snapshot.error.find("504") != std::string::npos);
  CHECK(fixture.server.Requests("/checksum") == kAttempts);
  CHECK(fixture.server.Requests("/package") == 0);
  CHECK(Workspaces() == workspaces);
  CHECK(!controller.BeginInstall());

  snapshot = RetryAndSettle(controller);
  CHECK(snapshot.state == UpdateState::kReadyToRestart);
  CHECK(fixture.server.Requests("/checksum") == kAttempts + 1);
  CHECK(fixture.server.Requests("/package") == 1);
}

void TestPackageFailures() {
  std::printf("package download failures\n");
  Fixture fixture;
  UpdateController controller(fixture.Config());
  fixture.ServeRelease(true);
  CHECK(CheckAndSettle(controller).state == UpdateState::kAvailable);

  fixture.server.Script("/package", Exhausting(Status(504), Body(fixture.package)));
  const int workspaces = Workspaces();
  UpdateSnapshot snapshot = DownloadAndSettle(controller);
  ExpectFailedWithRetry(snapshot);
  CHECK(snapshot.error.find("504") != std::string::npos);
  CHECK(snapshot.progress < 0.0f);
  CHECK(fixture.server.Requests("/package") == kAttempts);
  CHECK(Workspaces() == workspaces);
  CHECK(!controller.BeginInstall());
  snapshot = RetryAndSettle(controller);
  CHECK(snapshot.state == UpdateState::kReadyToRestart);
  CHECK(fixture.server.Requests("/package") == kAttempts + 1);

  Fixture closed;
  UpdateController closed_controller(closed.Config());
  closed.ServeRelease(true);
  CHECK(CheckAndSettle(closed_controller).state == UpdateState::kAvailable);
  closed.server.Script("/package", Exhausting(CutShort(closed.package), Body(closed.package), 2));
  const int closed_workspaces = Workspaces();
  snapshot = DownloadAndSettle(closed_controller);
  ExpectFailedWithRetry(snapshot);
  CHECK(snapshot.error.find("interrupted") != std::string::npos);
  CHECK(Workspaces() == closed_workspaces);
  snapshot = RetryAndSettle(closed_controller);
  ExpectFailedWithRetry(snapshot);
  CHECK(Workspaces() == closed_workspaces);
  snapshot = RetryAndSettle(closed_controller);
  CHECK(snapshot.state == UpdateState::kReadyToRestart);
  CHECK(closed.server.Requests("/package") == 2 * kAttempts + 1);

  Fixture stalled;
  UpdateController stalled_controller(stalled.Config());
  stalled.ServeRelease(true);
  CHECK(CheckAndSettle(stalled_controller).state == UpdateState::kAvailable);
  stalled.server.Script("/package", Exhausting(Stall(stalled.package), Body(stalled.package)));
  const int stalled_workspaces = Workspaces();
  const auto started = std::chrono::steady_clock::now();
  snapshot = DownloadAndSettle(stalled_controller);
  ExpectFailedWithRetry(snapshot);
  CHECK(!stalled_controller.Busy());
  CHECK(std::chrono::steady_clock::now() - started < std::chrono::seconds(10));
  CHECK(stalled.server.Requests("/package") == kAttempts);
  CHECK(Workspaces() == stalled_workspaces);
  snapshot = RetryAndSettle(stalled_controller);
  CHECK(snapshot.state == UpdateState::kReadyToRestart);

  Fixture oversized;
  UpdateController oversized_controller(oversized.Config());
  oversized.ServeRelease(true);
  CHECK(CheckAndSettle(oversized_controller).state == UpdateState::kAvailable);
  oversized.server.Script("/package", {Body(std::string(size_t(2) << 20, 'x'))});
  ExpectFailedWithRetry(DownloadAndSettle(oversized_controller));
  CHECK(oversized.server.Requests("/package") == 1);

  Fixture corrupt;
  UpdateController corrupt_controller(corrupt.Config());
  corrupt.ServeRelease(true);
  CHECK(CheckAndSettle(corrupt_controller).state == UpdateState::kAvailable);
  std::string altered = corrupt.package;
  altered.back() = static_cast<char>(altered.back() ^ 0x55);
  corrupt.server.Script("/package", {Body(altered)});
  snapshot = DownloadAndSettle(corrupt_controller);
  ExpectFailedWithRetry(snapshot);
  CHECK(snapshot.error.find("SHA-256") != std::string::npos);
  CHECK(corrupt.server.Requests("/package") == 1);
}

// A passing fault is repeated inside the same operation and never reaches the player; a permanent one is not repeated.
void TestAutomaticRetries() {
  std::printf("automatic retries\n");
  Fixture fixture;
  UpdateController controller(fixture.Config());
  fixture.server.Script("/release", {Status(503), Body(fixture.ReleaseJson(false))});
  UpdateSnapshot snapshot = CheckAndSettle(controller);
  CHECK(snapshot.state == UpdateState::kAvailable && snapshot.error.empty());
  CHECK(fixture.server.Requests("/release") == 2);

  fixture.server.Script("/checksum", {Status(500), Body(Sha256Hex(fixture.package) + "  " + kPackageName + "\n")});
  fixture.server.Script("/package", {CutShort(fixture.package), Status(502), Body(fixture.package)});
  snapshot = DownloadAndSettle(controller);
  CHECK(snapshot.state == UpdateState::kReadyToRestart && snapshot.error.empty());
  CHECK(fixture.server.Requests("/checksum") == 2);
  CHECK(fixture.server.Requests("/package") == kAttempts);

  Fixture missing;
  UpdateController missing_controller(missing.Config());
  missing.ServeRelease(true);
  CHECK(CheckAndSettle(missing_controller).state == UpdateState::kAvailable);
  missing.server.Script("/package", {Status(404), Body(missing.package)});
  const int missing_workspaces = Workspaces();
  snapshot = DownloadAndSettle(missing_controller);
  ExpectFailedWithRetry(snapshot);
  CHECK(snapshot.error.find("404") != std::string::npos);
  CHECK(missing.server.Requests("/package") == 1);
  CHECK(Workspaces() == missing_workspaces);

  Fixture waiting;
  UpdateController waiting_controller(waiting.Config());
  waiting.ServeRelease(true);
  CHECK(CheckAndSettle(waiting_controller).state == UpdateState::kAvailable);
  waiting.server.Script("/package", {Status(503)});
  const int waiting_workspaces = Workspaces();
  waiting_controller.StartDownload();
  CHECK(WaitFor([&] { return waiting.server.Requests("/package") == 1; }));
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  waiting_controller.Cancel();
  snapshot = Settle(waiting_controller);
  ExpectFailedWithRetry(snapshot);
  CHECK(waiting.server.Requests("/package") == 1);
  CHECK(Workspaces() == waiting_workspaces);
}

void TestRedirects() {
  std::printf("redirects\n");
  Fixture fixture;
  UpdateController controller(fixture.Config());
  fixture.ServeRelease(true);
  CHECK(CheckAndSettle(controller).state == UpdateState::kAvailable);

  fixture.server.Script("/package", {Redirect(fixture.server.Url("/asset"))});
  fixture.server.Script("/asset", {Body(fixture.package)});
  CHECK(DownloadAndSettle(controller).state == UpdateState::kReadyToRestart);

  Fixture foreign;
  UpdateController foreign_controller(foreign.Config());
  foreign.ServeRelease(true);
  CHECK(CheckAndSettle(foreign_controller).state == UpdateState::kAvailable);
  foreign.server.Script("/package", {Redirect("http://localhost:1/package")});
  const int foreign_workspaces = Workspaces();
  UpdateSnapshot snapshot = DownloadAndSettle(foreign_controller);
  ExpectFailedWithRetry(snapshot);
  CHECK(snapshot.error.find("not allowed") != std::string::npos);
  CHECK(foreign.server.Requests("/package") == 1);
  CHECK(Workspaces() == foreign_workspaces);

  Fixture loop;
  UpdateController loop_controller(loop.Config());
  loop.ServeRelease(true);
  CHECK(CheckAndSettle(loop_controller).state == UpdateState::kAvailable);
  loop.server.Script("/package", {Redirect(loop.server.Url("/package"))});
  snapshot = DownloadAndSettle(loop_controller);
  ExpectFailedWithRetry(snapshot);
  CHECK(snapshot.error.find("redirected in a loop") != std::string::npos);
  CHECK(loop.server.Requests("/package") == 1);

  Fixture chain;
  UpdateController chain_controller(chain.Config());
  chain.ServeRelease(true);
  CHECK(CheckAndSettle(chain_controller).state == UpdateState::kAvailable);
  const auto hop = [](int index) { return "/hop" + std::to_string(index); };
  chain.server.Script("/package", {Redirect(chain.server.Url(hop(1)))});
  for (int index = 1; index <= 5; ++index) {
    chain.server.Script(hop(index), {Redirect(chain.server.Url(hop(index + 1)))});
  }
  chain.server.Script(hop(6), {Body(chain.package)});
  const int chain_workspaces = Workspaces();
  snapshot = DownloadAndSettle(chain_controller);
  ExpectFailedWithRetry(snapshot);
  CHECK(snapshot.error.find("redirected too many times") != std::string::npos);
  CHECK(chain.server.Requests(hop(5)) == 1);
  CHECK(chain.server.Requests(hop(6)) == 0);
  CHECK(Workspaces() == chain_workspaces);

  Fixture malformed;
  UpdateController malformed_controller(malformed.Config());
  malformed.ServeRelease(true);
  CHECK(CheckAndSettle(malformed_controller).state == UpdateState::kAvailable);
  malformed.server.Script("/package", {Redirect("::not a url")});
  ExpectFailedWithRetry(DownloadAndSettle(malformed_controller));
}

void TestAddressPolicyInController() {
  std::printf("address policy in the controller\n");
  Fixture fixture;
  UpdateConfig config = fixture.Config();
  config.url_filter = nullptr;
  config.releases_url = "https://example.com/releases/latest";
  config.download_url_prefix = "https://github.com/saulob/catherine-full-body-pc/releases/download/";
  UpdateController controller(config);
  const UpdateSnapshot snapshot = CheckAndSettle(controller);
  ExpectFailedWithRetry(snapshot);
  CHECK(snapshot.retry_check);

  UpdateConfig http_config = fixture.Config();
  http_config.url_filter = nullptr;
  UpdateController http_controller(http_config);
  fixture.ServeRelease(true);
  ExpectFailedWithRetry(CheckAndSettle(http_controller));
  CHECK(fixture.server.Requests("/release") == 0);
}

void TestTransportTimeouts() {
  std::printf("transport timeouts\n");
  Fixture fixture;
  trg::HttpOptions options;
  options.receive_timeout_ms = 300;
  options.total_timeout_ms = 3000;
  options.allow_url = [&](const std::string& url) { return fixture.server.Allows(url); };
  CHECK(options.max_retries == kAttempts - 1);

  std::string out;
  fixture.server.Script("/slow", {Stall("0123456789")});
  const auto started = std::chrono::steady_clock::now();
  CHECK(!trg::HttpGet(fixture.server.Url("/slow"), out, nullptr, options).empty());
  CHECK(out.empty());
  const auto bound = std::chrono::milliseconds(options.total_timeout_ms + options.receive_timeout_ms * 2);
  CHECK(std::chrono::steady_clock::now() - started < bound);

  fixture.server.Script("/ok", {Body("hello")});
  CHECK(trg::HttpGet(fixture.server.Url("/ok"), out, nullptr, options).empty());
  CHECK(out == "hello");
  CHECK(!trg::HttpGet("http://127.0.0.1:1/ok", out, nullptr, options).empty());
}

UpdateSnapshot StartupCheckAndSettle(UpdateController& controller) {
  controller.StartCheck(false);
  return Settle(controller);
}

// The check at launcher start: an unreachable service or no usable package stay out of sight.
void TestStartupCheckIsQuiet() {
  std::printf("startup check is quiet\n");
  const auto expect_quiet = [](const UpdateSnapshot& snapshot) {
    CHECK(snapshot.state == UpdateState::kIdle);
    CHECK(snapshot.error.empty());
  };

  Fixture unavailable;
  UpdateController unavailable_controller(unavailable.Config());
  unavailable.server.Script("/release", {Status(504)});
  expect_quiet(StartupCheckAndSettle(unavailable_controller));
  CHECK(unavailable.server.Requests("/release") == kAttempts);

  Fixture dropped;
  UpdateController dropped_controller(dropped.Config());
  dropped.server.Script("/release", {CutShort(dropped.ReleaseJson(true))});
  expect_quiet(StartupCheckAndSettle(dropped_controller));
  CHECK(dropped.server.Requests("/release") == kAttempts);

  Fixture unreadable;
  UpdateController unreadable_controller(unreadable.Config());
  unreadable.server.Script("/release", {Body("not json")});
  expect_quiet(StartupCheckAndSettle(unreadable_controller));

  Fixture unreachable;
  UpdateConfig config = unreachable.Config();
  config.releases_url = "http://127.0.0.1:1/release";
  config.url_filter = [](const std::string&) { return true; };
  UpdateController unreachable_controller(config);
  expect_quiet(StartupCheckAndSettle(unreachable_controller));

  Fixture missing_asset;
  UpdateConfig missing_config = missing_asset.Config();
  missing_config.asset_name = [](const SemanticVersion&) { return std::string("Other-v1.1.0.zip"); };
  UpdateController missing_controller(missing_config);
  missing_asset.ServeRelease(true);
  expect_quiet(StartupCheckAndSettle(missing_controller));
  UpdateController manual_controller(missing_config);
  UpdateSnapshot manual = CheckAndSettle(manual_controller);
  ExpectFailedWithRetry(manual);
  CHECK(manual.error.find("does not include") != std::string::npos);
}

// The release in the service against the running version: only a newer stable one is offered.
void TestVersionsOnTheService() {
  std::printf("versions on the service\n");
  const auto check = [](const char* current, const char* find, const char* replace) {
    Fixture fixture;
    UpdateConfig config = fixture.Config();
    config.current_version = current;
    UpdateController controller(config);
    std::string json = fixture.ReleaseJson(true);
    if (*find) {
      const size_t at = json.find(find);
      CHECK(at != std::string::npos);
      if (at != std::string::npos) {
        json.replace(at, std::string(find).size(), replace);
      }
    }
    fixture.server.Script("/release", {Body(json)});
    return StartupCheckAndSettle(controller);
  };
  CHECK(check("1.0.0", "", "").state == UpdateState::kAvailable);
  CHECK(check("1.0.9", "", "").state == UpdateState::kAvailable);
  CHECK(check("1.1.0", "", "").state == UpdateState::kNoUpdate);
  CHECK(check("1.1.1", "", "").state == UpdateState::kNoUpdate);
  CHECK(check("2.0.0", "", "").state == UpdateState::kNoUpdate);
  CHECK(check("1.0.0", "\"prerelease\":false", "\"prerelease\":true").state == UpdateState::kNoUpdate);
  CHECK(check("1.0.0", "\"draft\":false", "\"draft\":true").state == UpdateState::kNoUpdate);
  CHECK(check("1.0.0", "\"tag_name\":\"v1.1.0\"", "\"tag_name\":\"v1.1.0-rc1\"").state == UpdateState::kNoUpdate);
  const UpdateSnapshot offered = check("1.0.0", "", "");
  CHECK(offered.latest_version == "1.1.0" && offered.current_version == "1.0.0");
  CHECK(offered.asset_name == kPackageName);
}

// A package the controller refuses before anything can be installed, whatever it holds.
void ExpectPackageRefused(const std::string& package, std::vector<std::string> required, const char* message) {
  Fixture fixture;
  fixture.package = package;
  UpdateConfig config = fixture.Config();
  config.required_staged_files = std::move(required);
  UpdateController controller(config);
  fixture.ServeRelease(true);
  fixture.server.Script("/package", {Body(fixture.package)});
  CHECK(CheckAndSettle(controller).state == UpdateState::kAvailable);
  const int workspaces = Workspaces();
  const UpdateSnapshot snapshot = DownloadAndSettle(controller);
  ExpectFailedWithRetry(snapshot);
  CHECK(!snapshot.retry_check);
  CHECK(snapshot.error.find(message) != std::string::npos);
  CHECK(Workspaces() == workspaces);
  CHECK(!controller.BeginInstall());
}

void TestRefusedPackages() {
  std::printf("refused packages\n");
  ExpectPackageRefused("this is not a ZIP archive", {"app.exe"}, "ZIP");
  ExpectPackageRefused(MakeZip("app.exe", "launcher"), {"app.exe", "trg-updater.exe", "SDL3.dll"}, "does not contain");
  ExpectPackageRefused(MakeZip("../app.exe", "launcher"), {"app.exe"}, "");
  ExpectPackageRefused(MakeZip("C:/app.exe", "launcher"), {"app.exe"}, "");
  ExpectPackageRefused(MakeZip("user/cfb.ini", "settings"), {"app.exe"}, "protected");
  ExpectPackageRefused(MakeZip("game/prepared/CUSA14836-1.00/eboot.bin", "game"), {"app.exe"}, "protected");
  ExpectPackageRefused(MakeZip("logs/session.log", "log"), {"app.exe"}, "protected");
  ExpectPackageRefused(MakeZip("cfb.ini", "settings"), {"app.exe"}, "protected");
}

class LogLines {
 public:
  std::function<void(std::string_view)> Sink() {
    return [this](std::string_view text) {
      std::lock_guard<std::mutex> lock(mutex_);
      lines_.emplace_back(text);
    };
  }
  bool Contains(const std::string& text) {
    std::lock_guard<std::mutex> lock(mutex_);
    return std::any_of(lines_.begin(), lines_.end(),
                       [&](const std::string& line) { return line.find(text) != std::string::npos; });
  }

 private:
  std::mutex mutex_;
  std::vector<std::string> lines_;
};

// GitHub's latest-release address answers 404 until the first release is published.
void TestNoReleasePublished() {
  std::printf("no release published yet\n");
  for (const bool manual : {false, true}) {
    Fixture fixture;
    fixture.server.Script("/release", {Status(404)});
    LogLines log;
    UpdateConfig config = fixture.Config();
    config.log = log.Sink();
    UpdateController controller(config);
    controller.StartCheck(manual);
    UpdateSnapshot snapshot = Settle(controller);
    CHECK(snapshot.state == UpdateState::kNoUpdate);
    CHECK(snapshot.no_release);
    CHECK(snapshot.error.empty());
    CHECK(!snapshot.retry_available);
    CHECK(fixture.server.Requests("/release") == 1);
    CHECK(log.Contains("No release has been published yet"));
    CHECK(!log.Contains("failed"));
    CHECK(!log.Contains("404"));
    controller.StartCheck(true);
    snapshot = Settle(controller);
    CHECK(snapshot.state == UpdateState::kNoUpdate);
    CHECK(fixture.server.Requests("/release") == 1);
  }

  Fixture published;
  published.server.Script("/release", {Status(404), Body(published.ReleaseJson(true))});
  UpdateController before(published.Config());
  CHECK(CheckAndSettle(before).state == UpdateState::kNoUpdate);
  UpdateController after(published.Config());
  const UpdateSnapshot found = CheckAndSettle(after);
  CHECK(found.state == UpdateState::kAvailable);
  CHECK(!found.no_release);
  CHECK(found.latest_version == "1.1.0");

  for (const int status : {403, 500}) {
    Fixture limited;
    limited.server.Script("/release", {Status(status)});
    LogLines log;
    UpdateConfig config = limited.Config();
    config.log = log.Sink();
    UpdateController quiet(config);
    quiet.StartCheck(false);
    const UpdateSnapshot automatic = Settle(quiet);
    CHECK(automatic.state == UpdateState::kIdle);
    CHECK(!automatic.no_release);
    CHECK(log.Contains("Update check failed"));
    CHECK(log.Contains(std::to_string(status)));
    UpdateController asked(limited.Config());
    const UpdateSnapshot requested = CheckAndSettle(asked);
    ExpectFailedWithRetry(requested);
    CHECK(!requested.no_release);
  }

  Fixture missing;
  missing.ServeRelease(true);
  missing.server.Script("/package", {Status(404)});
  UpdateController package_controller(missing.Config());
  CHECK(CheckAndSettle(package_controller).state == UpdateState::kAvailable);
  const UpdateSnapshot download = DownloadAndSettle(package_controller);
  ExpectFailedWithRetry(download);
  CHECK(download.error.find("404") != std::string::npos);
}

// The stale workspace cleanup runs off the caller's thread: a slow one never delays the controller (the launcher builds
// it before its first frame), and the real one still removes only stale workspaces of the temporary root.
void TestWorkspaceCleanupOffThread() {
  std::printf("workspace cleanup off the thread\n");
  {
    std::atomic<bool> ran{false};
    UpdateConfig config;
    config.current_version = "1.0.0";
    config.workspace_cleanup = [&ran] {
      std::this_thread::sleep_for(std::chrono::milliseconds(1500));
      ran = true;
    };
    const auto started = std::chrono::steady_clock::now();
    {
      UpdateController controller(config);
      CHECK(std::chrono::steady_clock::now() - started < std::chrono::milliseconds(500));
      CHECK(!ran);
    }
    for (int i = 0; i < 100 && !ran; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    CHECK(ran);
  }

  std::error_code ec;
  const std::filesystem::path root = std::filesystem::temp_directory_path(ec);
  CHECK(!ec);
  if (ec) return;
  const auto old = std::filesystem::file_time_type::clock::now() - std::chrono::hours(48);
  const auto workspace = [&](const std::string& name, bool stale) {
    const std::filesystem::path path = root / (std::string(kWorkspacePrefix) + name);
    std::error_code error;
    std::filesystem::create_directories(path / "inner", error);
    MarkUpdateWorkspace(path);
    if (stale) std::filesystem::last_write_time(path, old, error);
    return path;
  };
  const std::filesystem::path stale = workspace("stale", true);
  const std::filesystem::path fresh = workspace("fresh", false);
  std::filesystem::create_directories(root / "other-stale", ec);
  std::filesystem::last_write_time(root / "other-stale", old, ec);
  {
    UpdateConfig config;
    config.current_version = "1.0.0";
    UpdateController controller(config);
    for (int i = 0; i < 100 && std::filesystem::exists(stale); ++i)
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  CHECK(!std::filesystem::exists(stale));
  CHECK(std::filesystem::exists(fresh) && std::filesystem::exists(root / "other-stale"));

  // The scan never outlives the controller: once it is destroyed nothing more is removed.
  for (int i = 0; i < 3000; ++i) workspace("many-" + std::to_string(i), true);
  const std::string many = std::string(kWorkspacePrefix) + "many-";
  const auto stale_left = [&] {
    size_t count = 0;
    std::error_code walk;
    for (std::filesystem::directory_iterator it(root, walk), end; !walk && it != end; it.increment(walk)) {
      count += it->path().filename().string().rfind(many, 0) == 0;
    }
    return count;
  };
  {
    UpdateConfig config;
    config.current_version = "1.0.0";
    UpdateController controller(config);
  }
  const size_t after_destroy = stale_left();
  std::this_thread::sleep_for(std::chrono::milliseconds(500));
  CHECK(stale_left() == after_destroy);
  RemoveStaleUpdateWorkspaces(std::filesystem::file_time_type::clock::now() - std::chrono::hours(24));
  CHECK(stale_left() == 0 && std::filesystem::exists(fresh));

  // An exception from the scan ends neither the process nor the controller.
  {
    std::atomic<bool> ran{false};
    UpdateConfig config;
    config.current_version = "1.0.0";
    config.workspace_cleanup = [&ran] {
      ran = true;
      throw std::runtime_error("unreadable temporary entry");
    };
    {
      UpdateController controller(config);
      CHECK(controller.snapshot().current_version == "1.0.0");
    }
    CHECK(ran);
  }
}

#ifdef _WIN32
std::string ReadBytes(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void WriteBytes(const std::filesystem::path& path, const std::string& content) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream(path, std::ios::binary | std::ios::trunc) << content;
}

std::string MakePackage(const std::vector<std::pair<std::string, std::string>>& files) {
  mz_zip_archive archive{};
  bool ok = mz_zip_writer_init_heap(&archive, 0, 0) != MZ_FALSE;
  for (const auto& [name, content] : files) {
    ok = ok && mz_zip_writer_add_mem(&archive, name.c_str(), content.data(), content.size(), MZ_BEST_SPEED) != MZ_FALSE;
  }
  void* data = nullptr;
  size_t size = 0;
  std::string result;
  if (ok && mz_zip_writer_finalize_heap_archive(&archive, &data, &size) != MZ_FALSE) {
    result.assign(static_cast<const char*>(data), size);
    mz_free(data);
  }
  mz_zip_writer_end(&archive);
  return result;
}

// Waits for the program; the handle stays open so its process id is not given to another one.
HANDLE RunProgram(const std::filesystem::path& program, const std::wstring& arguments, DWORD& exit_code, DWORD& pid) {
  std::wstring command = L"\"" + program.wstring() + L"\" " + arguments;
  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION process{};
  if (!CreateProcessW(program.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                      program.parent_path().c_str(), &startup, &process)) {
    return nullptr;
  }
  if (WaitForSingleObject(process.hProcess, 30000) != WAIT_OBJECT_0) {
    TerminateProcess(process.hProcess, 124);
    WaitForSingleObject(process.hProcess, 5000);
  }
  GetExitCodeProcess(process.hProcess, &exit_code);
  CloseHandle(process.hThread);
  pid = process.dwProcessId;
  return process.hProcess;
}

bool MarkerDone(const std::filesystem::path& record) {
  return WaitFor([&] { return ReadBytes(record).find("done=1") != std::string::npos; }, 10000);
}

// The job, manifest and workspace the controller makes, consumed by the production helper. The installed helper is the
// restart marker, so BeginInstall starts nothing that would wait for this process to exit.
void TestHandoffToProductionHelper(bool locked) {
  std::printf("handoff to the production helper%s\n", locked ? ": locked file rolled back" : "");
  Fixture fixture;
  const std::string marker = ReadBytes(CFB_MARKER_EXE);
  const std::string helper = ReadBytes(CFB_UPDATER_EXE);
  const std::string old_launcher = marker + "old launcher";
  const std::string new_launcher = marker + "new launcher";
  const std::string new_helper = helper + "new helper";
  fixture.package = MakePackage({{"app.exe", new_launcher}, {"data/art.txt", "new art"}, {"trg-updater.exe", new_helper}});

  const std::filesystem::path install = fixture.temp.path / "install";
  const std::filesystem::path restarted = fixture.temp.path / "restarted.txt";
  WriteBytes(install / "app.exe", old_launcher);
  WriteBytes(install / "data" / "art.txt", "old art");
  WriteBytes(install / "trg-updater.exe", marker);
  const std::vector<std::string> player = {"user/cfb.ini", "user/savedata/slot0.dat", "logs/session.log",
                                           "game/prepared/eboot.bin"};
  for (const std::string& name : player) {
    WriteBytes(install / PathFromUtf8(name), "player " + name);
  }

  UpdateConfig config = fixture.Config();
  config.required_staged_files = {"app.exe", "trg-updater.exe"};
  config.restart_arguments = {Utf8Path(restarted), "--launcher"};
  config.receive_timeout_ms = 5000;
  fixture.ServeRelease(true);
  fixture.server.Script("/package", {Body(fixture.package)});
  std::filesystem::path workspace;
  {
    UpdateController controller(config);
    CHECK(CheckAndSettle(controller).state == UpdateState::kAvailable);
    CHECK(DownloadAndSettle(controller).state == UpdateState::kReadyToRestart);
    const std::string prefix = std::string(kWorkspacePrefix) + std::to_string(CurrentProcessId()) + "-";
    CHECK(controller.BeginInstall());
    for (const auto& entry : std::filesystem::directory_iterator(std::filesystem::temp_directory_path())) {
      if (Utf8Path(entry.path().filename()).rfind(prefix, 0) == 0 && std::filesystem::exists(entry.path() / "job.txt")) {
        workspace = entry.path();
      }
    }
  }
  CHECK(!workspace.empty());
  if (workspace.empty()) {
    return;
  }
  const std::filesystem::path job = workspace / "job.txt";
  const std::filesystem::path started = workspace / "--job";
  CHECK(MarkerDone(started));
  CHECK(ReadBytes(started).find("arg1=--job\narg2=" + Utf8Path(job) + "\n") != std::string::npos);

  DWORD exit_code = 1;
  DWORD finished_pid = 0;
  const HANDLE finished = RunProgram(install / "trg-updater.exe",
                                     L"\"" + (fixture.temp.path / "finished.txt").wstring() + L"\"", exit_code, finished_pid);
  CHECK(finished != nullptr);
  std::string text = ReadBytes(job);
  const std::string ours = "parent_pid=" + std::to_string(CurrentProcessId()) + "\n";
  const size_t at = text.find(ours);
  CHECK(at != std::string::npos);
  if (!finished || at == std::string::npos) {
    return;
  }
  text.replace(at, ours.size(), "parent_pid=" + std::to_string(finished_pid) + "\n");
  WriteBytes(job, text);
  const std::filesystem::path copy = workspace / "trg-updater.exe";
  CHECK(WaitFor([&] {
    std::error_code ec;
    std::filesystem::copy_file(CFB_UPDATER_EXE, copy, std::filesystem::copy_options::overwrite_existing, ec);
    return !ec;
  }));

  const HANDLE hold = locked ? CreateFileW((install / "data" / "art.txt").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)
                             : INVALID_HANDLE_VALUE;
  exit_code = 1;
  DWORD helper_pid = 0;
  const HANDLE run = RunProgram(copy, L"--job \"" + job.wstring() + L"\"", exit_code, helper_pid);
  CHECK(run != nullptr);
  if (hold != INVALID_HANDLE_VALUE) {
    CloseHandle(hold);
  }
  if (run) {
    CloseHandle(run);
  }
  CloseHandle(finished);

  CHECK(exit_code == (locked ? 6u : 0u));
  CHECK(MarkerDone(restarted));
  CHECK(ReadBytes(restarted).find("arg2=--launcher\n") != std::string::npos);
  CHECK(ReadBytes(install / "app.exe") == (locked ? old_launcher : new_launcher));
  CHECK(ReadBytes(install / "data" / "art.txt") == (locked ? "old art" : "new art"));
  CHECK(ReadBytes(install / "trg-updater.exe") == (locked ? marker : new_helper));
  for (const std::string& name : player) {
    CHECK(ReadBytes(install / PathFromUtf8(name)) == "player " + name);
  }
  CHECK(!std::filesystem::exists(workspace / "staging") && !std::filesystem::exists(workspace / "backup"));
}
#endif

// Cancelling stops the download without installing anything; retrying starts clean and succeeds.
void TestCancelAndRetry() {
  std::printf("cancel and retry\n");
  Fixture fixture;
  UpdateConfig config = fixture.Config();
  config.receive_timeout_ms = 5000;
  UpdateController controller(config);
  fixture.ServeRelease(true);
  CHECK(CheckAndSettle(controller).state == UpdateState::kAvailable);
  fixture.server.Script("/package", {Stall(fixture.package), Body(fixture.package)});
  const int workspaces = Workspaces();
  controller.StartDownload();
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  const auto cancelled_at = std::chrono::steady_clock::now();
  controller.Cancel();
  UpdateSnapshot snapshot = Settle(controller);
  CHECK(std::chrono::steady_clock::now() - cancelled_at < std::chrono::seconds(4));
  ExpectFailedWithRetry(snapshot);
  CHECK(snapshot.state != UpdateState::kReadyToRestart);
  CHECK(!controller.Busy());
  CHECK(Workspaces() == workspaces);
  CHECK(!controller.BeginInstall());

  snapshot = RetryAndSettle(controller);
  CHECK(snapshot.state == UpdateState::kReadyToRestart);
  CHECK(fixture.server.Requests("/package") == 2);
  // Proves the counts above look for the name the controller really uses.
  CHECK(Workspaces() == workspaces + 1);
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  isolation::TestTemporaryRoot temporary("cfb-net", CFB_SOURCE_DIR);
  TestReleaseCheckFailures();
  TestChecksumFailures();
  TestPackageFailures();
  TestAutomaticRetries();
  TestRedirects();
  TestAddressPolicyInController();
  TestTransportTimeouts();
  TestStartupCheckIsQuiet();
  TestNoReleasePublished();
  TestVersionsOnTheService();
  TestRefusedPackages();
  TestCancelAndRetry();
  TestWorkspaceCleanupOffThread();
#ifdef _WIN32
  TestHandoffToProductionHelper(false);
  TestHandoffToProductionHelper(true);
#endif
  const std::string temporary_folder = Utf8Path(temporary.path());
  if (!temporary.Cleanup()) {
    ++g_failures;
    std::printf("  FAIL cannot clean %s\n", temporary_folder.c_str());
  }
  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
