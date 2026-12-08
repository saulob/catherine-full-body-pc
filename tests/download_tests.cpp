// Download tests: TRG's HttpGet, DownloadFile and redirect policy against scripted loopback HTTP servers, with files
// only in a temporary folder outside the repository. Nothing is sent beyond 127.0.0.x and nothing is launched.
// Run: cfb-download-tests

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winhttp.h>
#include <winioctl.h>
#else
#include <arpa/inet.h>
#include <signal.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>
#include <sys/file.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <trg/download.h>
#include <trg/platform.h>

#include "support/test_isolation.h"
#if defined(_WIN32)
#include "support/windows_junction.h"
#endif

namespace {

int g_failures = 0;
int g_checks = 0;
std::atomic<bool> g_disk_full{false};
#if !defined(_WIN32)
std::atomic<bool> g_replace_blocked{false};
#endif

#define CHECK(cond)                                                 \
  do {                                                              \
    ++g_checks;                                                     \
    if (!(cond)) {                                                  \
      ++g_failures;                                                 \
      std::printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); \
    }                                                               \
  } while (0)

}  // namespace

// Stands in for the C library's fwrite in this program, so a download can meet a full disk.
#if defined(_WIN32)
extern "C" size_t __cdecl fwrite(const void* data, size_t size, size_t count, FILE* file) {
  using Write = size_t(__cdecl*)(const void*, size_t, size_t, FILE*);
  static const Write real = [] {
    HMODULE crt = GetModuleHandleW(L"ucrtbase.dll");
    if (!crt) {
      crt = GetModuleHandleW(L"api-ms-win-crt-stdio-l1-1-0.dll");
    }
    return reinterpret_cast<Write>(reinterpret_cast<void*>(GetProcAddress(crt, "fwrite")));
  }();
  if (g_disk_full.load() && file != stdout && file != stderr) {
    errno = ENOSPC;
    return 0;
  }
  return real(data, size, count, file);
}
#else
extern "C" size_t fwrite(const void* data, size_t size, size_t count, FILE* file) {
  using Write = size_t (*)(const void*, size_t, size_t, FILE*);
  static const Write real = reinterpret_cast<Write>(dlsym(RTLD_NEXT, "fwrite"));
  if (g_disk_full.load() && file != stdout && file != stderr) {
    errno = ENOSPC;
    return 0;
  }
  return real(data, size, count, file);
}

// Linux lets a file in use be replaced, even by root: the replacement a Windows file lock refuses is refused here.
extern "C" int rename(const char* from, const char* to) noexcept {
  using Rename = int (*)(const char*, const char*);
  static const Rename real = reinterpret_cast<Rename>(dlsym(RTLD_NEXT, "rename"));
  if (g_replace_blocked.load()) {
    errno = EBUSY;
    return -1;
  }
  return real(from, to);
}
#endif

namespace {

#if defined(_WIN32)
// WinHTTP reports a connection closed before any answer as an invalid response; curl as an empty reply.
constexpr const char* kDroppedReason = "invalid";
constexpr int kSendFlags = 0;
constexpr const char* kBusyLockLine = "download request: failed stage=lock error=32 reason=busy";

unsigned long ProcessNumber() { return GetCurrentProcessId(); }
#else
using SOCKET = int;
constexpr SOCKET INVALID_SOCKET = -1;
constexpr const char* kDroppedReason = "interrupted";
constexpr int kSendFlags = MSG_NOSIGNAL;
constexpr const char* kBusyLockLine = "download request: failed stage=lock error=11 reason=busy";

void closesocket(SOCKET socket) { close(socket); }
unsigned long ProcessNumber() { return static_cast<unsigned long>(getpid()); }
#endif

bool Readable(SOCKET socket, int milliseconds) {
  fd_set set;
  FD_ZERO(&set);
  FD_SET(socket, &set);
  timeval timeout{milliseconds / 1000, (milliseconds % 1000) * 1000};
  return select(static_cast<int>(socket) + 1, &set, nullptr, nullptr, &timeout) > 0;
}

struct Step {
  enum class Kind { kBody, kStatus, kRedirect, kCutShort, kStall, kNoLength, kChunked, kChunkedCut, kDrip, kSilent, kRaw, kDrop };
  Kind kind = Kind::kBody;
  int status = 200;
  std::string body;
  std::string location;
  std::string extra;  // more header lines, each ending in \r\n
  int interval_ms = 100;
};

Step Body(std::string body) { return {Step::Kind::kBody, 200, std::move(body), {}, {}, 0}; }
Step Status(int status, std::string extra = {}) {
  return {Step::Kind::kStatus, status, "unavailable", {}, std::move(extra), 0};
}
Step Redirect(std::string location, std::string extra = {}) {
  return {Step::Kind::kRedirect, 302, {}, std::move(location), std::move(extra), 0};
}
Step CutShort(std::string body) { return {Step::Kind::kCutShort, 200, std::move(body), {}, {}, 0}; }
Step Stall(std::string body) { return {Step::Kind::kStall, 200, std::move(body), {}, {}, 0}; }
Step NoLength(std::string body) { return {Step::Kind::kNoLength, 200, std::move(body), {}, {}, 0}; }
Step Chunked(std::string body) { return {Step::Kind::kChunked, 200, std::move(body), {}, {}, 0}; }
Step ChunkedCut(std::string body) { return {Step::Kind::kChunkedCut, 200, std::move(body), {}, {}, 0}; }
// One byte per interval, each well inside the receive timeout.
Step Drip(std::string body, int interval_ms = 100) {
  return {Step::Kind::kDrip, 200, std::move(body), {}, {}, interval_ms};
}
// Reads the request and never answers.
Step Silent() { return {Step::Kind::kSilent, 200, {}, {}, {}, 0}; }
// Reads the request and closes the connection without an answer.
Step Drop() { return {Step::Kind::kDrop, 0, {}, {}, {}, 0}; }
// Status line and headers exactly as given, then the body.
Step Raw(std::string head, std::string body) { return {Step::Kind::kRaw, 200, std::move(body), {}, std::move(head), 0}; }

// Serves one connection at a time on a loopback address. A path's steps answer its requests in order; the last one
// repeats. In hold mode a connection is accepted and never read; in garbage mode it gets plain text whatever it sent.
class Server {
 public:
  enum class Mode { kScripted, kHold, kGarbage };

  explicit Server(const char* address = "127.0.0.1", unsigned short port = 0, Mode mode = Mode::kScripted)
      : address_(address), mode_(mode) {
    listener_ = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in where{};
    where.sin_family = AF_INET;
    inet_pton(AF_INET, address, &where.sin_addr);
    where.sin_port = htons(port);
    bound_ = bind(listener_, reinterpret_cast<sockaddr*>(&where), sizeof(where)) == 0 && listen(listener_, 8) == 0;
    socklen_t length = sizeof(where);
    getsockname(listener_, reinterpret_cast<sockaddr*>(&where), &length);
    port_ = ntohs(where.sin_port);
    thread_ = std::thread([this] { Run(); });
  }
  ~Server() {
    stop_ = true;
    thread_.join();
    closesocket(listener_);
  }
  Server(const Server&) = delete;
  Server& operator=(const Server&) = delete;

  bool bound() const { return bound_; }
  unsigned short port() const { return port_; }
  std::string Url(const std::string& path, const char* scheme = "http") const {
    return std::string(scheme) + "://" + address_ + ":" + std::to_string(port_) + path;
  }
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
  int Connections() const { return connections_.load(); }
  std::string LastRequest(const std::string& path) {
    std::lock_guard<std::mutex> lock(mutex_);
    return requests_[path];
  }

 private:
  void Run() {
    while (!stop_) {
      if (!Readable(listener_, 20)) {
        continue;
      }
      const SOCKET client = accept(listener_, nullptr, nullptr);
      if (client == INVALID_SOCKET) {
        continue;
      }
      ++connections_;
      if (mode_ == Mode::kHold) {
        WaitForClose(client);
      } else if (mode_ == Mode::kGarbage) {
        Readable(client, 2000);
        char buffer[4096];
        recv(client, buffer, sizeof(buffer), 0);
        Send(client, "HTTP/1.1 400 Not TLS\r\nContent-Length: 0\r\n\r\n");
      } else {
        Serve(client);
      }
      closesocket(client);
    }
  }

  // Until the peer closes the connection or the server stops; anything it sends is drained.
  void WaitForClose(SOCKET client) {
    char buffer[4096];
    while (!stop_) {
      if (Readable(client, 20) && recv(client, buffer, sizeof(buffer), 0) <= 0) {
        return;
      }
    }
  }

  void Send(SOCKET client, const std::string& text) {
    send(client, text.data(), static_cast<int>(text.size()), kSendFlags);
  }

  void Serve(SOCKET client) {
    std::string request;
    char buffer[2048];
    while (request.find("\r\n\r\n") == std::string::npos && Readable(client, 2000)) {
      const int count = static_cast<int>(recv(client, buffer, sizeof(buffer), 0));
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
      requests_[path] = request;
      const auto script = scripts_.find(path);
      if (script != scripts_.end()) {
        const int index = counts_[path]++;
        step = script->second[std::min<size_t>(size_t(index), script->second.size() - 1)];
      }
    }

    const auto head = [&](int status, size_t length) {
      return "HTTP/1.1 " + std::to_string(status) + " Scripted\r\nContent-Length: " + std::to_string(length) +
             "\r\nConnection: close\r\n" + step.extra + "\r\n";
    };
    switch (step.kind) {
      case Step::Kind::kBody:
      case Step::Kind::kStatus:
        Send(client, head(step.status, step.body.size()) + step.body);
        break;
      case Step::Kind::kRedirect:
        step.extra = "Location: " + step.location + "\r\n" + step.extra;
        Send(client, head(step.status, 0));
        break;
      case Step::Kind::kCutShort:
        Send(client, head(200, step.body.size()) + step.body.substr(0, step.body.size() / 2));
        break;
      case Step::Kind::kStall:
        Send(client, head(200, step.body.size()) + step.body.substr(0, step.body.size() / 2));
        WaitForClose(client);
        break;
      case Step::Kind::kNoLength:
        Send(client, "HTTP/1.1 200 Scripted\r\nConnection: close\r\n\r\n" + step.body);
        break;
      case Step::Kind::kChunked:
      case Step::Kind::kChunkedCut: {
        char size[32];
        std::snprintf(size, sizeof(size), "%zx\r\n", step.body.size());
        std::string text = "HTTP/1.1 200 Scripted\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n" +
                           std::string(size) + step.body;
        if (step.kind == Step::Kind::kChunked) {
          text += "\r\n0\r\n\r\n";
        } else {
          text.resize(text.size() - step.body.size() / 2);
        }
        Send(client, text);
        break;
      }
      case Step::Kind::kDrip:
        Send(client, head(200, step.body.size()));
        for (size_t i = 0; i < step.body.size() && !stop_ && !Readable(client, step.interval_ms); ++i) {
          Send(client, step.body.substr(i, 1));
        }
        break;
      case Step::Kind::kSilent:
        WaitForClose(client);
        break;
      case Step::Kind::kDrop:
        break;
      case Step::Kind::kRaw:
        Send(client, step.extra + "\r\n" + step.body);
        break;
    }
  }

  std::string address_;
  Mode mode_;
  SOCKET listener_ = INVALID_SOCKET;
  bool bound_ = false;
  unsigned short port_ = 0;
  std::atomic<bool> stop_{false};
  std::atomic<int> connections_{0};
  std::thread thread_;
  std::mutex mutex_;
  std::map<std::string, std::vector<Step>> scripts_;
  std::map<std::string, int> counts_;
  std::map<std::string, std::string> requests_;
};

std::string Utf8(const std::filesystem::path& path) {
  const std::u8string text = path.u8string();
  return std::string(text.begin(), text.end());
}

std::filesystem::path FromUtf8(const std::string& text) {
  return std::filesystem::path(std::u8string(text.begin(), text.end()));
}

std::filesystem::path Canonical(const std::filesystem::path& path) {
  std::error_code ec;
  const std::filesystem::path canonical = std::filesystem::weakly_canonical(path, ec);
  return ec ? std::filesystem::path() : canonical;
}

bool IsWithin(const std::filesystem::path& path, const std::filesystem::path& root) {
  const std::filesystem::path relative = path.lexically_relative(root);
  return !relative.empty() && *relative.begin() != "..";
}

// A fresh folder under the system temporary folder, removed afterwards only when it is still that folder and lies
// outside the repository.
class TempDir {
 public:
  TempDir() {
    const std::filesystem::path temp = Canonical(std::filesystem::temp_directory_path());
    const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
    const std::filesystem::path candidate =
        temp / ("cfb-download-tests-" + std::to_string(ProcessNumber()) + "-" + std::to_string(now));
    const std::filesystem::path source = Canonical(FromUtf8(CFB_SOURCE_DIR));
    std::error_code ec;
    if (!temp.empty() && !source.empty() && IsWithin(candidate, temp) && !IsWithin(candidate, source) &&
        !IsWithin(source, candidate) && std::filesystem::create_directory(candidate, ec) && !ec) {
      path = candidate;
    }
    // An empty path would send the test files to the current folder.
    if (path.empty()) {
      std::printf("BLOCKED: cannot create an isolated test folder\n");
      std::exit(isolation::kBlockedExitCode);
    }
  }
  ~TempDir() {
    const std::string name = path.filename().string();
    std::error_code ec;
    if (!path.empty() && name.rfind("cfb-download-tests-", 0) == 0 &&
        IsWithin(path, Canonical(std::filesystem::temp_directory_path())) &&
        !std::filesystem::is_symlink(path, ec)) {
      std::filesystem::remove_all(path, ec);
    }
  }
  TempDir(const TempDir&) = delete;
  TempDir& operator=(const TempDir&) = delete;
  std::filesystem::path path;
};

std::string ReadText(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
}

void WriteText(const std::filesystem::path& path, const std::string& text) {
  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  file << text;
}

std::string LowerText(std::string text) {
  for (char& c : text) {
    if (c >= 'A' && c <= 'Z') {
      c = static_cast<char>(c - 'A' + 'a');
    }
  }
  return text;
}

int FilesEndingWith(const std::filesystem::path& dir, const std::string& suffix, const std::string& except) {
  int count = 0;
  std::error_code ec;
  for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
    const std::string name = it->path().filename().string();
    if (name.size() > suffix.size() && name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0 &&
        name != except) {
      ++count;
    }
  }
  return count;
}

// The temporary download files in `dir` other than `except`.
int PartFiles(const std::filesystem::path& dir, const std::string& except = {}) {
  return FilesEndingWith(dir, ".part", except);
}

int LockFiles(const std::filesystem::path& dir) { return FilesEndingWith(dir, ".download-lock", {}); }

long long MillisecondsSince(std::chrono::steady_clock::time_point started) {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
}

struct Fetched {
  std::string error;
  std::string body;
  trg::HttpReport report;
  std::vector<std::string> log;
  long long elapsed_ms = 0;
};

Fetched Fetch(const std::string& url, trg::HttpOptions options) {
  Fetched result;
  options.report = &result.report;
  options.log = [&result](const std::string& line) { result.log.push_back(line); };
  const auto started = std::chrono::steady_clock::now();
  result.error = trg::HttpGet(url, result.body, nullptr, options);
  result.elapsed_ms = MillisecondsSince(started);
  return result;
}

trg::HttpOptions LoopbackOptions(Server& server) {
  trg::HttpOptions options;
  options.connect_timeout_ms = 2000;
  options.receive_timeout_ms = 400;
  options.total_timeout_ms = 10000;
  options.retry_delay_ms = 20;
  options.max_retry_delay_ms = 200;
  options.allow_url = [&server](const std::string& url) { return server.Allows(url); };
  return options;
}

bool WaitForRequest(Server& server, const std::string& path, int count = 1) {
  for (int i = 0; i < 500 && server.Requests(path) < count; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return server.Requests(path) >= count;
}

bool WaitForConnection(Server& server) {
  for (int i = 0; i < 500 && server.Connections() == 0; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return server.Connections() > 0;
}

bool Logged(const Fetched& fetched, const std::string& text) {
  return std::any_of(fetched.log.begin(), fetched.log.end(),
                     [&text](const std::string& line) { return line.find(text) != std::string::npos; });
}

void TestTimeouts() {
  std::printf("connection, receive and total timeouts\n");
  // A TLS handshake the server never answers: the connection stage runs out.
  Server hold("127.0.0.1", 0, Server::Mode::kHold);
  trg::HttpOptions options;
  options.connect_timeout_ms = 300;
  options.receive_timeout_ms = 300;
  options.total_timeout_ms = 10000;
  options.max_retries = 0;
  Fetched fetched = Fetch(hold.Url("/", "https"), options);
  CHECK(!fetched.error.empty() && fetched.body.empty());
  CHECK(fetched.report.timed_out && fetched.report.transient && fetched.report.status == 0);
  CHECK(fetched.report.reason == "timeout");
  CHECK(fetched.elapsed_ms < 3000);

  // Nothing listens: refused, a network failure (Windows retries a refused connection for about two seconds).
  options.connect_timeout_ms = 8000;
  fetched = Fetch("http://127.0.0.1:1/ok", options);
  CHECK(!fetched.error.empty() && fetched.report.reason == "network" && !fetched.report.timed_out);
  CHECK(fetched.report.system_error != 0 && fetched.report.transient && fetched.elapsed_ms < 8000);

  Server server;
  options = LoopbackOptions(server);
  options.connect_timeout_ms = 300;
  options.receive_timeout_ms = 300;
  options.total_timeout_ms = 5000;
  server.Script("/silent", {Silent()});
  fetched = Fetch(server.Url("/silent"), options);
  CHECK(fetched.report.timed_out && fetched.report.status == 0 && fetched.body.empty());
  CHECK(fetched.elapsed_ms < 3000);

  server.Script("/stall", {Stall("0123456789")});
  fetched = Fetch(server.Url("/stall"), options);
  CHECK(fetched.report.timed_out && fetched.report.status == 200 && fetched.body.empty());
  CHECK(fetched.report.bytes == 5 && fetched.report.expected == 10);
  CHECK(fetched.elapsed_ms < 3000);

  // Bytes inside the receive timeout cannot outlast the total timeout, which also covers the redirect before them.
  options.receive_timeout_ms = 1000;
  options.total_timeout_ms = 1200;
  server.Script("/to-drip", {Redirect(server.Url("/drip"))});
  server.Script("/drip", {Drip(std::string(100, 'x'))});
  fetched = Fetch(server.Url("/to-drip"), options);
  CHECK(fetched.report.timed_out && fetched.body.empty() && fetched.report.redirects == 1);
  CHECK(fetched.elapsed_ms >= 1000 && fetched.elapsed_ms < 4000);

  // Slow but steady inside both limits is not a failure.
  options.receive_timeout_ms = 1000;
  options.total_timeout_ms = 10000;
  server.Script("/slow", {Drip("slow but steady", 40)});
  fetched = Fetch(server.Url("/slow"), options);
  CHECK(fetched.error.empty() && fetched.body == "slow but steady");
  CHECK(fetched.elapsed_ms >= 400);
}

void TestContentLength() {
  std::printf("content length, framing and size limits\n");
  Server server;
  const auto get = [&server](const std::string& path, Step step, long long max_bytes = 1 << 20) {
    server.Script(path, {std::move(step)});
    trg::HttpOptions options = LoopbackOptions(server);
    options.max_bytes = max_bytes;
    return Fetch(server.Url(path), options);
  };

  Fetched fetched = get("/exact", Body("hello"));
  CHECK(fetched.error.empty() && fetched.body == "hello" && fetched.report.bytes == 5 && fetched.report.expected == 5);
  fetched = get("/empty", Body(""));
  CHECK(fetched.error.empty() && fetched.body.empty() && fetched.report.bytes == 0);
  fetched = get("/unsized", NoLength("no length"));
  CHECK(fetched.error.empty() && fetched.body == "no length" && fetched.report.expected == -1);
  fetched = get("/chunked", Chunked("chunked body"));
  CHECK(fetched.error.empty() && fetched.body == "chunked body");
  fetched = get("/repeated", Raw("HTTP/1.1 200 OK\r\nContent-Length: 5\r\nContent-Length: 5\r\nConnection: close\r\n",
                                 "hello"));
  CHECK(fetched.error.empty() && fetched.body == "hello");

  fetched = get("/cut", CutShort("0123456789"));
  CHECK(!fetched.error.empty() && fetched.body.empty());
  CHECK(fetched.report.interrupted && fetched.report.transient && !fetched.report.timed_out);
  CHECK(fetched.report.reason == "interrupted" && fetched.report.bytes == 5 && fetched.report.expected == 10);
  fetched = get("/chunk-cut", ChunkedCut("0123456789abcdef"));
  CHECK(!fetched.error.empty() && fetched.body.empty() && fetched.report.transient);

  for (const char* length : {"abc", "-1", "5x", "0x5", "+5", "99999999999999999999999", "5, 6", ""}) {
    fetched = get("/bad-length", Raw(std::string("HTTP/1.1 200 OK\r\nContent-Length: ") + length +
                                         "\r\nConnection: close\r\n",
                                     "hello"));
    CHECK(fetched.error == "The server sent an invalid response." && fetched.body.empty());
    CHECK(fetched.report.reason == "invalid" && fetched.report.bytes == 0);
#if defined(_WIN32)
    // WinHTTP refuses these itself, with the error it also gives a connection closed before any answer.
    CHECK(fetched.report.transient && fetched.report.attempts == 3);
    CHECK(fetched.report.system_error == ERROR_WINHTTP_INVALID_SERVER_RESPONSE);
#else
    // curl refuses some itself (exit 8); the transport's own Content-Length check refuses the rest.
    CHECK(!fetched.report.transient && fetched.report.attempts == 1);
    CHECK(fetched.report.system_error == 0 || fetched.report.system_error == 8);
#endif
  }
  fetched = get("/conflict", Raw("HTTP/1.1 200 OK\r\nContent-Length: 5\r\nContent-Length: 6\r\nConnection: close\r\n",
                                 "hello!"));
  // The transport's own Content-Length check refuses these two.
  CHECK(fetched.report.reason == "invalid" && fetched.body.empty() && !fetched.report.transient);
  CHECK(fetched.report.system_error == 0);
  fetched = get("/ambiguous", Raw("HTTP/1.1 200 OK\r\nContent-Length: 5\r\nTransfer-Encoding: chunked\r\n"
                                  "Connection: close\r\n",
                                  "5\r\nhello\r\n0\r\n\r\n"));
  CHECK(fetched.report.reason == "invalid" && fetched.body.empty() && !fetched.report.transient);
  CHECK(fetched.report.system_error == 0);

  CHECK(get("/limit", Body("12345"), 5).error.empty());
  fetched = get("/over", Body("123456"), 5);
  CHECK(fetched.error.find("more data") != std::string::npos && fetched.body.empty() && fetched.report.bytes == 0);
  CHECK(fetched.report.reason == "too_large" && !fetched.report.transient);
  fetched = get("/unsized-over", NoLength(std::string(200000, 'x')), 100000);
  CHECK(fetched.report.reason == "too_large" && fetched.body.empty() && fetched.report.bytes <= 100000);
  fetched = get("/chunked-over", Chunked(std::string(200000, 'x')), 100000);
  CHECK(fetched.report.reason == "too_large" && fetched.body.empty() && fetched.report.bytes <= 100000);
}

int RetryLines(const Fetched& fetched) {
  return int(std::count_if(fetched.log.begin(), fetched.log.end(),
                           [](const std::string& line) { return line.find(": retry attempt=") != std::string::npos; }));
}

void TestStatusRetries() {
  std::printf("retries: transient statuses repeated a bounded number of times, final ones never\n");
  Server server;
  for (const int status : {408, 429, 500, 502, 503, 504}) {
    const std::string path = "/recover" + std::to_string(status);
    server.Script(path, {Status(status), Body("recovered")});
    Fetched fetched = Fetch(server.Url(path), LoopbackOptions(server));
    CHECK(fetched.error.empty() && fetched.body == "recovered" && fetched.report.reason.empty());
    CHECK(fetched.report.attempts == 2 && server.Requests(path) == 2);
    CHECK(Logged(fetched, "failed host=127.0.0.1 status=" + std::to_string(status)));
    CHECK(Logged(fetched, "retry attempt=2 delay_ms=20 after=http"));

    const std::string exhausted = "/exhaust" + std::to_string(status);
    server.Script(exhausted, {Status(status)});
    fetched = Fetch(server.Url(exhausted), LoopbackOptions(server));
    CHECK(fetched.error == "The server answered " + std::to_string(status) + ".");
    CHECK(fetched.report.status == status && fetched.report.transient && fetched.report.reason == "http");
    CHECK(fetched.report.attempts == 3 && server.Requests(exhausted) == 3 && fetched.body.empty());
    CHECK(Logged(fetched, "retry attempt=2 delay_ms=20") && Logged(fetched, "retry attempt=3 delay_ms=40"));
    CHECK(RetryLines(fetched) == 2);
  }
  for (const int status : {400, 401, 403, 404, 410, 501, 505}) {
    const std::string path = "/final" + std::to_string(status);
    server.Script(path, {Status(status), Body("never")});
    const Fetched fetched = Fetch(server.Url(path), LoopbackOptions(server));
    CHECK(fetched.error.find(std::to_string(status)) != std::string::npos && !fetched.report.transient);
    CHECK(fetched.report.attempts == 1 && server.Requests(path) == 1 && RetryLines(fetched) == 0);
  }

  trg::HttpOptions none = LoopbackOptions(server);
  none.max_retries = 0;
  server.Script("/no-retries", {Status(503), Body("never")});
  CHECK(Fetch(server.Url("/no-retries"), none).report.attempts == 1 && server.Requests("/no-retries") == 1);
  trg::HttpOptions five = LoopbackOptions(server);
  five.max_retries = 5;
  five.retry_delay_ms = 1;
  server.Script("/five", {Status(500)});
  const Fetched many = Fetch(server.Url("/five"), five);
  CHECK(many.report.attempts == 6 && server.Requests("/five") == 6);
  CHECK(Logged(many, "retry attempt=6 delay_ms=16"));

  // A dropped connection is repeated; a refused TLS handshake is not.
  server.Script("/dropped", {Drop(), Body("after drop")});
  const Fetched dropped = Fetch(server.Url("/dropped"), LoopbackOptions(server));
  CHECK(dropped.error.empty() && dropped.body == "after drop" && dropped.report.attempts == 2);
  CHECK(Logged(dropped, std::string("retry attempt=2 delay_ms=20 after=") + kDroppedReason));
  server.Script("/cut-then-whole", {CutShort("0123456789"), Body("0123456789")});
  const Fetched rejoined = Fetch(server.Url("/cut-then-whole"), LoopbackOptions(server));
  CHECK(rejoined.error.empty() && rejoined.body == "0123456789" && Logged(rejoined, "after=interrupted"));

  Server garbage("127.0.0.1", 0, Server::Mode::kGarbage);
  trg::HttpOptions tls_options;
  tls_options.connect_timeout_ms = 2000;
  tls_options.receive_timeout_ms = 2000;
  tls_options.total_timeout_ms = 5000;
  const Fetched tls = Fetch(garbage.Url("/", "https"), tls_options);
  CHECK(!tls.error.empty() && tls.body.empty() && !tls.report.timed_out && tls.report.status == 0);
  CHECK(!tls.report.transient && tls.report.attempts == 1 && garbage.Connections() == 1);
}

void TestRetryAfter() {
  std::printf("retries: Retry-After within the caller's bound, a longer one ends the retries\n");
  Server server;
  trg::HttpOptions options = LoopbackOptions(server);
  options.retry_delay_ms = 10;
  options.max_retry_delay_ms = 1500;
  server.Script("/after-one", {Status(503, "Retry-After: 1\r\n"), Body("waited")});
  Fetched fetched = Fetch(server.Url("/after-one"), options);
  CHECK(fetched.error.empty() && fetched.body == "waited" && Logged(fetched, "retry attempt=2 delay_ms=1000"));
  CHECK(fetched.elapsed_ms >= 1000 && fetched.elapsed_ms < 3000);

  server.Script("/after-long", {Status(429, "Retry-After: 3600\r\n"), Body("never")});
  fetched = Fetch(server.Url("/after-long"), options);
  CHECK(fetched.report.status == 429 && fetched.report.retry_after_ms == 3600000 && fetched.report.attempts == 1);
  CHECK(server.Requests("/after-long") == 1 && fetched.elapsed_ms < 1000 && RetryLines(fetched) == 0);

  server.Script("/after-date", {Status(503, "Retry-After: Wed, 21 Oct 2037 07:28:00 GMT\r\n"), Body("dated")});
  fetched = Fetch(server.Url("/after-date"), options);
  CHECK(fetched.error.empty() && fetched.body == "dated" && Logged(fetched, "retry attempt=2 delay_ms=10"));

  // Never shorter than the backoff.
  options.retry_delay_ms = 300;
  server.Script("/after-zero", {Status(503, "Retry-After: 0\r\n"), Body("backoff")});
  fetched = Fetch(server.Url("/after-zero"), options);
  CHECK(fetched.body == "backoff" && Logged(fetched, "delay_ms=300"));
}

void TestRetryDeadlineAndCancel() {
  std::printf("retries: one total deadline, cancellation during the wait\n");
  Server server;
  trg::HttpOptions options = LoopbackOptions(server);
  options.retry_delay_ms = 300;
  options.max_retry_delay_ms = 5000;
  options.total_timeout_ms = 700;
  server.Script("/deadline", {Status(503)});
  Fetched fetched = Fetch(server.Url("/deadline"), options);
  CHECK(fetched.report.status == 503 && fetched.report.attempts == 2 && server.Requests("/deadline") == 2);
  CHECK(fetched.elapsed_ms < 700);

  // Stalled attempts behind a redirect: every attempt and every redirect share the same total.
  options.retry_delay_ms = 20;
  options.receive_timeout_ms = 300;
  options.total_timeout_ms = 1000;
  server.Script("/to-stall", {Redirect(server.Url("/stalled"))});
  server.Script("/stalled", {Stall("0123456789")});
  fetched = Fetch(server.Url("/to-stall"), options);
  CHECK(fetched.report.timed_out && fetched.body.empty() && fetched.report.redirects == 1);
  CHECK(fetched.report.attempts >= 2 && fetched.report.attempts <= 3 && fetched.elapsed_ms < 1500);

  options.total_timeout_ms = 60000;
  options.retry_delay_ms = 5000;
  options.max_retry_delay_ms = 10000;
  server.Script("/cancel-wait", {Status(503), Body("never")});
  trg::HttpReport report;
  trg::HttpOptions cancellable = options;
  cancellable.report = &report;
  std::string body;
  const std::string url = server.Url("/cancel-wait");
  trg::Task task;
  CHECK(task.Start("cancel", [&](trg::Task& self) { return trg::HttpGet(url, body, &self, cancellable); }));
  CHECK(WaitForRequest(server, "/cancel-wait"));
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  const auto started = std::chrono::steady_clock::now();
  task.Cancel();
  while (task.running() && MillisecondsSince(started) < 6000) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  CHECK(MillisecondsSince(started) < 500);
  CHECK(task.Finish() == trg::Task::State::kCancelled);
  CHECK(report.cancelled && report.reason == "cancelled" && body.empty());
  CHECK(server.Requests("/cancel-wait") == 1);
}

void TestNoRetryAfterFinalFailures() {
  std::printf("retries: none after size, framing, address or redirect policy failures\n");
  Server server;
  trg::HttpOptions options = LoopbackOptions(server);
  options.max_bytes = 4;
  server.Script("/large", {Body("too large")});
  CHECK(Fetch(server.Url("/large"), options).report.attempts == 1 && server.Requests("/large") == 1);
  options.max_bytes = 1 << 20;
  server.Script("/framing",
                {Raw("HTTP/1.1 200 OK\r\nContent-Length: 5\r\nContent-Length: 6\r\nConnection: close\r\n", "hello!")});
  CHECK(Fetch(server.Url("/framing"), options).report.reason == "invalid" && server.Requests("/framing") == 1);
  server.Script("/escape", {Redirect("http://127.0.0.2:1/x")});
  CHECK(Fetch(server.Url("/escape"), options).report.reason == "policy" && server.Requests("/escape") == 1);
  server.Script("/loop", {Redirect("/loop")});
  CHECK(Fetch(server.Url("/loop"), options).report.reason == "policy" && server.Requests("/loop") == 1);
}

void TestSafeDefaults() {
  std::printf("limits: finite defaults, explicit limits, unlimited values refused\n");
  const trg::HttpOptions defaults;
  CHECK(defaults.connect_timeout_ms == 15000 && defaults.receive_timeout_ms == 30000);
  CHECK(defaults.total_timeout_ms == 30 * 60 * 1000 && defaults.max_bytes == (1ll << 30));
  CHECK(defaults.max_redirects == 5 && defaults.max_retries == 2);
  CHECK(defaults.retry_delay_ms == 1000 && defaults.max_retry_delay_ms == 10000);

  Server server;
  server.Script("/ok", {Body("hello")});
  std::string body;
  CHECK(trg::HttpGet(server.Url("/ok"), body).empty() && body == "hello");

  TempDir temp;
  CHECK(!temp.path.empty());
  const std::filesystem::path target = temp.path / "asset.bin";
  WriteText(target, "previous");
  const std::vector<std::function<void(trg::HttpOptions&)>> unlimited = {
      [](trg::HttpOptions& o) { o.total_timeout_ms = 0; },   [](trg::HttpOptions& o) { o.total_timeout_ms = -1; },
      [](trg::HttpOptions& o) { o.max_bytes = 0; },          [](trg::HttpOptions& o) { o.max_bytes = -5; },
      [](trg::HttpOptions& o) { o.connect_timeout_ms = 0; }, [](trg::HttpOptions& o) { o.receive_timeout_ms = 0; },
      [](trg::HttpOptions& o) { o.max_redirects = -1; },     [](trg::HttpOptions& o) { o.max_retries = -1; },
      [](trg::HttpOptions& o) { o.max_retries = 6; },        [](trg::HttpOptions& o) { o.retry_delay_ms = -1; },
      [](trg::HttpOptions& o) { o.max_retry_delay_ms = -1; }};
  for (const auto& change : unlimited) {
    trg::HttpOptions options = LoopbackOptions(server);
    change(options);
    trg::HttpReport report;
    options.report = &report;
    CHECK(trg::HttpGet(server.Url("/ok"), body, nullptr, options) == "The download limits are not valid.");
    CHECK(body.empty() && report.reason == "policy");
    trg::Task task;
    CHECK(trg::DownloadFile(task, server.Url("/ok"), Utf8(target), options) == "The download limits are not valid.");
  }
  CHECK(server.Requests("/ok") == 1);
  CHECK(ReadText(target) == "previous" && PartFiles(temp.path) == 0 && LockFiles(temp.path) == 0);

  // Explicit, smaller limits the way release metadata and checksums use them.
  trg::HttpOptions checksum = LoopbackOptions(server);
  checksum.total_timeout_ms = 20000;
  checksum.max_bytes = 64 << 10;
  server.Script("/checksum", {Body(std::string(64 << 10, 'c'))});
  CHECK(Fetch(server.Url("/checksum"), checksum).error.empty());
  server.Script("/checksum-over", {Body(std::string((64 << 10) + 1, 'c'))});
  CHECK(Fetch(server.Url("/checksum-over"), checksum).report.reason == "too_large");
}

void TestCancellation() {
  std::printf("cancellation\n");
  Server server;
  trg::HttpOptions options = LoopbackOptions(server);
  options.receive_timeout_ms = 20000;
  options.total_timeout_ms = 60000;
  server.Script("/cancel-silent", {Silent()});
  server.Script("/cancel-stall", {Stall(std::string(1000, 'x'))});
  for (const std::string path : {"/cancel-silent", "/cancel-stall"}) {
    trg::HttpReport report;
    trg::HttpOptions cancellable = options;
    cancellable.report = &report;
    std::string body;
    const std::string url = server.Url(path);
    trg::Task task;
    CHECK(task.Start("cancel", [&](trg::Task& self) { return trg::HttpGet(url, body, &self, cancellable); }));
    CHECK(WaitForRequest(server, path));
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    const auto started = std::chrono::steady_clock::now();
    task.Cancel();
    while (task.running() && MillisecondsSince(started) < 5000) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(MillisecondsSince(started) < 2000);
    CHECK(task.Finish() == trg::Task::State::kCancelled);
    CHECK(report.cancelled && !report.timed_out && report.reason == "cancelled");
    CHECK(body.empty());
  }

  // During the TLS handshake, before any response.
  Server hold("127.0.0.1", 0, Server::Mode::kHold);
  trg::HttpOptions connect = options;
  connect.allow_url = nullptr;
  connect.connect_timeout_ms = 20000;
  trg::HttpReport report;
  connect.report = &report;
  std::string body;
  trg::Task task;
  const std::string url = hold.Url("/", "https");
  CHECK(task.Start("cancel", [&](trg::Task& self) { return trg::HttpGet(url, body, &self, connect); }));
  CHECK(WaitForConnection(hold));
  const auto started = std::chrono::steady_clock::now();
  task.Cancel();
  while (task.running() && MillisecondsSince(started) < 5000) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  CHECK(MillisecondsSince(started) < 2000);
  CHECK(task.Finish() == trg::Task::State::kCancelled);
  CHECK(report.cancelled && report.reason == "cancelled");
}

std::string Download(Server& server, const std::string& path, Step step, const std::filesystem::path& destination,
                     trg::HttpOptions options, trg::HttpReport* report = nullptr) {
  server.Script(path, {std::move(step)});
  trg::Task task;
  options.report = report;
  return trg::DownloadFile(task, server.Url(path), Utf8(destination), options);
}

void TestDownloadDestination() {
  std::printf("download file: temporary file, verification and the previous file\n");
  Server server;
  TempDir temp;
  CHECK(!temp.path.empty());
  trg::HttpOptions options = LoopbackOptions(server);
  const std::filesystem::path target = temp.path / "asset.bin";
  const std::filesystem::path legacy_part = temp.path / "asset.bin.part";
  WriteText(target, "previous");
  WriteText(legacy_part, "not ours");
  const auto unchanged = [&] {
    return ReadText(target) == "previous" && ReadText(legacy_part) == "not ours" &&
           PartFiles(temp.path, "asset.bin.part") == 0;
  };

  trg::HttpReport report;
  CHECK(!Download(server, "/cut", CutShort("replacement"), target, options, &report).empty());
  CHECK(unchanged() && report.reason == "interrupted");
  CHECK(Download(server, "/missing", Status(404), target, options).find("404") != std::string::npos);
  CHECK(unchanged());
  options.max_bytes = 4;
  CHECK(!Download(server, "/large", Body("replacement"), target, options, &report).empty());
  CHECK(unchanged() && report.reason == "too_large");
  options.max_bytes = 1 << 20;

  // A complete file the caller does not accept is never published.
  trg::HttpOptions verified = options;
  std::string checked;
  verified.verify = [&checked](const std::string& part) {
    checked = part;
    return std::string("The file is not the expected one.");
  };
  CHECK(Download(server, "/wrong", Body("replacement"), target, verified, &report) ==
        "The file is not the expected one.");
  CHECK(unchanged() && report.reason == "integrity" && !report.transient);
  CHECK(!checked.empty() && checked.find(".part") != std::string::npos && !std::filesystem::exists(checked));
  CHECK(FromUtf8(checked).parent_path() == temp.path);

  verified.verify = [](const std::string& part) {
    return ReadText(FromUtf8(part)) == "replacement" ? std::string() : std::string("mismatch");
  };
  CHECK(Download(server, "/ok", Body("replacement"), target, verified, &report).empty());
  CHECK(ReadText(target) == "replacement" && report.reason.empty() && report.bytes == 11);
  CHECK(ReadText(legacy_part) == "not ours" && PartFiles(temp.path, "asset.bin.part") == 0);
  WriteText(target, "previous");

  // A missing folder, an empty name, "." and "..": nothing is created anywhere.
  CHECK(!Download(server, "/ok", Body("replacement"), temp.path / "missing" / "asset.bin", options).empty());
  CHECK(!std::filesystem::exists(temp.path / "missing"));
  const int requests = server.Requests("/ok");
  for (const std::string& bad : {std::string(), std::string("."), std::string(".."), Utf8(temp.path / ""),
                                 Utf8(temp.path / "."), Utf8(temp.path / "..")}) {
    trg::Task task;
    trg::HttpOptions refused = options;
    refused.report = &report;
    CHECK(trg::DownloadFile(task, server.Url("/ok"), bad, refused).rfind("Cannot write", 0) == 0);
    CHECK(report.reason == "file" && report.status == 0);
  }
  CHECK(server.Requests("/ok") == requests && unchanged());

  // Locked by another program: the replacement fails, the file and its contents stay.
  {
    std::vector<std::string> lines;
    trg::HttpOptions logged = options;
    logged.operation = "asset";
    logged.log = [&lines](const std::string& line) { lines.push_back(line); };
#if defined(_WIN32)
    const HANDLE lock = CreateFileW(target.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(lock != INVALID_HANDLE_VALUE);
    const std::string error = Download(server, "/ok", Body("replacement"), target, logged, &report);
    CloseHandle(lock);
    CHECK(report.system_error == ERROR_SHARING_VIOLATION || report.system_error == ERROR_ACCESS_DENIED);
#else
    g_replace_blocked = true;
    const std::string error = Download(server, "/ok", Body("replacement"), target, logged, &report);
    g_replace_blocked = false;
    CHECK(report.system_error == EBUSY);
#endif
    CHECK(error == "Cannot write " + Utf8(target) + ".");
    CHECK(report.reason == "file");
    CHECK(unchanged());
    CHECK(std::any_of(lines.begin(), lines.end(), [](const std::string& line) {
      return line.rfind("download asset: failed stage=replace error=", 0) == 0 && line.find("reason=file") != std::string::npos;
    }));
  }

  // The disk fills up while the body is written.
  g_disk_full = true;
  const std::string full = Download(server, "/big", Body(std::string(200000, 'z')), target, options, &report);
  g_disk_full = false;
  CHECK(full.rfind("Cannot write", 0) == 0 && report.reason == "file" && report.system_error == ENOSPC);
  CHECK(unchanged());

  // Cancelled mid-transfer, and cancelled after the last byte but before the file replaced the destination.
  options.receive_timeout_ms = 20000;
  server.Script("/stall", {Stall(std::string(1000, 'y'))});
  trg::Task task;
  std::thread canceller([&] {
    WaitForRequest(server, "/stall");
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    task.Cancel();
  });
  trg::HttpOptions cancellable = options;
  cancellable.report = &report;
  CHECK(trg::DownloadFile(task, server.Url("/stall"), Utf8(target), cancellable) == "Cancelled.");
  canceller.join();
  CHECK(unchanged() && report.cancelled && report.reason == "cancelled");

  server.Script("/late", {Body("replacement")});
  trg::Task late;
  trg::HttpOptions late_options = options;
  late_options.report = &report;
  late_options.log = [&late](const std::string& line) {
    if (line.find(": done") != std::string::npos) {
      late.Cancel();
    }
  };
  CHECK(trg::DownloadFile(late, server.Url("/late"), Utf8(target), late_options) == "Cancelled.");
  CHECK(unchanged() && report.cancelled && report.reason == "cancelled" && report.bytes == 11);
}

// A directory link where a file goes: a junction on Windows, which needs no privilege, a symbolic link elsewhere.
bool MakeDirectoryLink(const std::filesystem::path& link, const std::filesystem::path& target) {
#if defined(_WIN32)
  return MakeJunction(link, target);
#else
  std::error_code ec;
  std::filesystem::create_directory_symlink(target, link, ec);
  return !ec;
#endif
}

void RemoveDirectoryLink(const std::filesystem::path& link) {
#if defined(_WIN32)
  RemoveDirectoryW(link.c_str());
#else
  std::error_code ec;
  if (std::filesystem::is_symlink(link, ec)) {
    std::filesystem::remove(link, ec);
  }
#endif
}

// Holds a destination's lock file the way another process downloading it would, and removes it on release.
class ForeignLock {
 public:
  explicit ForeignLock(const std::filesystem::path& path) : path_(path) {
#if defined(_WIN32)
    handle_ = CreateFileW(path.c_str(), GENERIC_WRITE | DELETE, 0, nullptr, CREATE_ALWAYS, FILE_FLAG_DELETE_ON_CLOSE,
                          nullptr);
#else
    descriptor_ = open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (descriptor_ >= 0 && flock(descriptor_, LOCK_EX | LOCK_NB) != 0) {
      close(descriptor_);
      descriptor_ = -1;
    }
#endif
  }
  ~ForeignLock() {
#if defined(_WIN32)
    if (handle_ != INVALID_HANDLE_VALUE) {
      CloseHandle(handle_);
    }
#else
    if (descriptor_ >= 0) {
      unlink(path_.c_str());
      close(descriptor_);
    }
#endif
  }
  ForeignLock(const ForeignLock&) = delete;
  ForeignLock& operator=(const ForeignLock&) = delete;

  bool held() const {
#if defined(_WIN32)
    return handle_ != INVALID_HANDLE_VALUE;
#else
    return descriptor_ >= 0;
#endif
  }

 private:
  std::filesystem::path path_;
#if defined(_WIN32)
  HANDLE handle_ = INVALID_HANDLE_VALUE;
#else
  int descriptor_ = -1;
#endif
};

void TestLinksAndConcurrency() {
  std::printf("download file: links and simultaneous downloads\n");
  Server server;
  TempDir temp;
  CHECK(!temp.path.empty());
  trg::HttpOptions options = LoopbackOptions(server);
  trg::HttpReport report;
  options.report = &report;

  const std::filesystem::path real_dir = temp.path / "real";
  std::filesystem::create_directories(real_dir);
  WriteText(real_dir / "keep.txt", "keep");
  const std::filesystem::path junction = temp.path / "junction";
  CHECK(MakeDirectoryLink(junction, real_dir));
  CHECK(Download(server, "/ok", Body("replacement"), junction, options, &report).rfind("Cannot write", 0) == 0);
  CHECK(report.reason == "file" && server.Requests("/ok") == 0);
  CHECK(ReadText(real_dir / "keep.txt") == "keep" && PartFiles(temp.path) == 0);
  RemoveDirectoryLink(junction);

  const std::filesystem::path real_file = temp.path / "real.txt";
  const std::filesystem::path link = temp.path / "link.txt";
  WriteText(real_file, "real");
#if defined(_WIN32)
  const bool linked =
      CreateSymbolicLinkW(link.c_str(), real_file.c_str(), SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE) != 0;
#else
  std::error_code link_error;
  std::filesystem::create_symlink(real_file, link, link_error);
  const bool linked = !link_error;
  CHECK(linked);
#endif
  if (linked) {
    CHECK(Download(server, "/ok", Body("replacement"), link, options, &report).rfind("Cannot write", 0) == 0);
    CHECK(ReadText(real_file) == "real" && server.Requests("/ok") == 0);
    std::error_code ec;
    std::filesystem::remove(link, ec);
  } else {
    std::printf("  file symbolic links need Developer Mode here; the junction covers the link check\n");
  }

  // A second download of a destination that is being written is refused at once: no request, no temporary file, and
  // the running one finishes. Only a download started after it can replace its file.
  Server first;
  Server second;
  const std::string a(40, 'A');
  const std::string b(40, 'B');
  first.Script("/same", {Drip(a, 25)});
  second.Script("/same", {Body(b)});
  const std::filesystem::path target = temp.path / "shared.bin";
  WriteText(target, "previous");
  trg::HttpOptions parallel;
  parallel.receive_timeout_ms = 2000;
  parallel.total_timeout_ms = 10000;
  std::string first_error = "not run";
  std::thread one([&] {
    trg::Task task;
    first_error = trg::DownloadFile(task, first.Url("/same"), Utf8(target), parallel);
  });
  CHECK(WaitForRequest(first, "/same"));
  CHECK(LockFiles(temp.path) == 1);
  trg::HttpReport second_report;
  trg::HttpOptions refused = parallel;
  refused.report = &second_report;
  std::vector<std::string> lines;
  refused.log = [&lines](const std::string& line) { lines.push_back(line); };
  trg::Task task;
  const auto asked = std::chrono::steady_clock::now();
  CHECK(trg::DownloadFile(task, second.Url("/same"), Utf8(target), refused) ==
        "Another download is already writing this file.");
  CHECK(MillisecondsSince(asked) < 500 && second_report.reason == "busy" && second.Requests("/same") == 0);
  CHECK(lines.size() == 1 && lines[0].rfind(kBusyLockLine, 0) == 0);
  CHECK(PartFiles(temp.path) == 1 && ReadText(target) == "previous");
  one.join();
  CHECK(first_error.empty() && ReadText(target) == a);
  CHECK(PartFiles(temp.path) == 0 && LockFiles(temp.path) == 0);
  CHECK(trg::DownloadFile(task, second.Url("/same"), Utf8(target), parallel).empty() && ReadText(target) == b);

  // Another process writing the same destination holds its lock file the same way.
  const std::filesystem::path lock_path = temp.path / "shared.bin.download-lock";
  {
    const ForeignLock other(lock_path);
    CHECK(other.held());
    CHECK(trg::DownloadFile(task, first.Url("/same"), Utf8(target), refused) ==
          "Another download is already writing this file.");
  }
  CHECK(ReadText(target) == b && LockFiles(temp.path) == 0);

  // A lock file left without an owner is taken over, and removed afterwards.
  WriteText(lock_path, "left behind");
  second.Script("/after-stale", {Body("fresh")});
  CHECK(trg::DownloadFile(task, second.Url("/after-stale"), Utf8(target), parallel).empty());
  CHECK(ReadText(target) == "fresh" && LockFiles(temp.path) == 0);

  // A link where the lock file goes is never followed.
  const std::filesystem::path lock_target = temp.path / "lock-target";
  std::filesystem::create_directories(lock_target);
  CHECK(MakeDirectoryLink(lock_path, lock_target));
  CHECK(trg::DownloadFile(task, second.Url("/after-stale"), Utf8(target), refused).rfind("Cannot write", 0) == 0);
  CHECK(second_report.reason == "file" && std::filesystem::is_empty(lock_target) && ReadText(target) == "fresh");
  RemoveDirectoryLink(lock_path);

  // Different destinations download side by side.
  first.Script("/left", {Drip(a, 10)});
  second.Script("/right", {Drip(b, 10)});
  std::string left_error = "not run";
  std::string right_error = "not run";
  std::thread left([&] {
    trg::Task own;
    left_error = trg::DownloadFile(own, first.Url("/left"), Utf8(temp.path / "left.bin"), parallel);
  });
  std::thread right([&] {
    trg::Task own;
    right_error = trg::DownloadFile(own, second.Url("/right"), Utf8(temp.path / "right.bin"), parallel);
  });
  left.join();
  right.join();
  CHECK(left_error.empty() && right_error.empty());
  CHECK(ReadText(temp.path / "left.bin") == a && ReadText(temp.path / "right.bin") == b);
  CHECK(PartFiles(temp.path) == 0 && LockFiles(temp.path) == 0);

  // Retries inside one download reuse its own temporary file, emptied first; exhaustion keeps the previous file.
  trg::HttpOptions retried = LoopbackOptions(first);
  retried.report = &second_report;
  first.Script("/retry", {CutShort("replacement"), Status(503), Body("replacement")});
  CHECK(trg::DownloadFile(task, first.Url("/retry"), Utf8(target), retried).empty());
  CHECK(ReadText(target) == "replacement" && second_report.attempts == 3);
  first.Script("/retry-exhausted", {Status(503)});
  CHECK(trg::DownloadFile(task, first.Url("/retry-exhausted"), Utf8(target), retried).find("503") !=
        std::string::npos);
  CHECK(ReadText(target) == "replacement" && first.Requests("/retry-exhausted") == 3);
  CHECK(PartFiles(temp.path) == 0 && LockFiles(temp.path) == 0);
}

void TestRedirects() {
  std::printf("redirects\n");
  Server first;
  Server second;
  trg::HttpOptions options = LoopbackOptions(first);
  options.allow_url = [&](const std::string& url) {
    return first.Allows(url) || second.Allows(url) || url.rfind("http://127.0.0.2:", 0) == 0;
  };

  first.Script("/dir/relative", {Redirect("target")});
  first.Script("/dir/target", {Body("target")});
  Fetched fetched = Fetch(first.Url("/dir/relative"), options);
  CHECK(fetched.error.empty() && fetched.body == "target" && fetched.report.redirects == 1);
  first.Script("/rooted", {Redirect("/dir/target")});
  CHECK(Fetch(first.Url("/rooted"), options).body == "target");
  first.Script("/c1", {Redirect("/c2")});
  first.Script("/c2", {Redirect(second.Url("/c3"))});
  second.Script("/c3", {Redirect(first.Url("/dir/target"))});
  fetched = Fetch(first.Url("/c1"), options);
  CHECK(fetched.error.empty() && fetched.body == "target" && fetched.report.redirects == 3);

  options.max_redirects = 2;
  fetched = Fetch(first.Url("/c1"), options);
  CHECK(fetched.error.find("too many") != std::string::npos && fetched.report.redirects == 2);
  CHECK(fetched.report.reason == "policy" && !fetched.report.transient);
  options.max_redirects = 5;

  first.Script("/self", {Redirect("/self")});
  fetched = Fetch(first.Url("/self"), options);
  CHECK(fetched.error.find("loop") != std::string::npos && first.Requests("/self") == 1);
  first.Script("/ping", {Redirect(second.Url("/pong"))});
  second.Script("/pong", {Redirect(first.Url("/ping"))});
  fetched = Fetch(first.Url("/ping"), options);
  CHECK(fetched.error.find("loop") != std::string::npos && fetched.report.redirects == 1);
  CHECK(first.Requests("/ping") == 1 && second.Requests("/pong") == 1);

  for (const char* location : {"ftp://127.0.0.1/x", "file:///C:/Windows/win.ini", "javascript:alert(1)",
                               "data:text/plain,x", "mailto:a@b"}) {
    first.Script("/scheme", {Redirect(location)});
    fetched = Fetch(first.Url("/scheme"), options);
    CHECK(fetched.error.find("unsupported") != std::string::npos && fetched.report.reason == "policy");
    CHECK(fetched.body.empty() && fetched.report.redirects == 0);
  }
  for (const char* location : {"::not a url", "http://user:pass@127.0.0.1/x", "http://127.0.0.1:99999/x",
                               "http:///x"}) {
    first.Script("/malformed", {Redirect(location)});
    fetched = Fetch(first.Url("/malformed"), options);
    CHECK(fetched.error == "Not a valid web address." && fetched.report.reason == "policy");
  }

  trg::HttpOptions first_only = options;
  first_only.allow_url = [&](const std::string& url) { return first.Allows(url); };
  first.Script("/escape", {Redirect(second.Url("/never"))});
  fetched = Fetch(first.Url("/escape"), first_only);
  CHECK(fetched.error.find("not allowed") != std::string::npos && fetched.report.reason == "policy");
  CHECK(second.Requests("/never") == 0);
}

void TestRedirectHeaders() {
  std::printf("redirects: headers and cookies stay with their origin\n");
  Server first;
  Server second;
  trg::HttpOptions options = LoopbackOptions(first);
  options.allow_url = nullptr;
  options.headers = {{"Authorization", "Bearer test-secret"}, {"X-Custom-Token", "token-value"}};
  const auto forwarded = [](Server& server, const std::string& path) {
    const std::string request = LowerText(server.LastRequest(path));
    return !request.empty() && (request.find("authorization") != std::string::npos ||
                                request.find("test-secret") != std::string::npos ||
                                request.find("x-custom-token") != std::string::npos);
  };

  first.Script("/same", {Redirect(first.Url("/same-target"))});
  first.Script("/same-target", {Body("same")});
  CHECK(Fetch(first.Url("/same"), options).body == "same");
  CHECK(forwarded(first, "/same") && forwarded(first, "/same-target"));

  // Another port is another origin.
  first.Script("/cross", {Redirect(second.Url("/cross-target"))});
  second.Script("/cross-target", {Body("cross")});
  CHECK(Fetch(first.Url("/cross"), options).body == "cross");
  CHECK(!second.LastRequest("/cross-target").empty() && !forwarded(second, "/cross-target"));

  // Another host on the same port is another origin.
  Server other_host("127.0.0.2", first.port());
  if (other_host.bound()) {
    first.Script("/host", {Redirect("http://127.0.0.2:" + std::to_string(first.port()) + "/host-target")});
    other_host.Script("/host-target", {Body("host")});
    CHECK(Fetch(first.Url("/host"), options).body == "host");
    CHECK(!other_host.LastRequest("/host-target").empty() && !forwarded(other_host, "/host-target"));
  } else {
    std::printf("  127.0.0.2 is not available; the host change is covered by SameOrigin\n");
  }

  // A cookie set by a redirect is not replayed, even to the same origin.
  first.Script("/cookie", {Redirect("/cookie-target", "Set-Cookie: session=cookie-secret; Path=/\r\n")});
  first.Script("/cookie-target", {Body("cookie")});
  CHECK(Fetch(first.Url("/cookie"), options).body == "cookie");
  const std::string request = LowerText(first.LastRequest("/cookie-target"));
  CHECK(!request.empty() && request.find("cookie-secret") == std::string::npos);
}

void TestRedirectPolicy() {
  std::printf("redirect policy: schemes, downgrades, origins\n");
  std::string next;
  const std::string asset = "https://github.com/owner/repo/releases/download/v1.0.0/Package.zip";
  const std::string signed_asset = "https://release-assets.githubusercontent.com/github-production-release-asset/1?sig=a";
  CHECK(trg::RedirectTarget(asset, signed_asset, next).empty() && next == signed_asset);
  CHECK(!trg::SameOrigin(asset, signed_asset));
  CHECK(trg::RedirectTarget(asset, "http://github.com/x", next) == "The server redirected to an insecure address." &&
        next.empty());
  CHECK(!trg::RedirectTarget(asset, "HTTP://github.com/x", next).empty());
  CHECK(trg::RedirectTarget("http://example.com/a", "https://example.com/b", next).empty() &&
        next == "https://example.com/b");
  CHECK(trg::RedirectTarget("https://h.example/a/b?q=1", "c?d=2", next).empty() && next == "https://h.example/a/c?d=2");
  CHECK(trg::RedirectTarget("https://h.example/a/b", "/root", next).empty() && next == "https://h.example/root");
  CHECK(trg::RedirectTarget("https://h.example/a", "//other.example/x", next).empty() &&
        next == "https://other.example/x");
  CHECK(trg::RedirectTarget("https://h.example/a", "HTTPS://Other.Example:443/x", next).empty() &&
        next == "https://other.example/x");
  CHECK(trg::RedirectTarget("http://[::1]:8080/a/b", "c", next).empty() && next == "http://[::1]:8080/a/c");
  for (const char* refused : {"ftp://h.example/x", "file:///C:/x", "javascript:x", "ldap://h/x", "gopher://h/x"}) {
    CHECK(trg::RedirectTarget("https://h.example/a", refused, next) ==
          "The server redirected to an unsupported address.");
  }
  for (const char* bad : {"https://user@h.example/x", "https://h.example:0/x", "https://h.example:65536/x",
                          "https://h.example/a b", "https://"}) {
    CHECK(trg::RedirectTarget("https://h.example/a", bad, next) == "Not a valid web address.");
  }
  CHECK(!trg::RedirectTarget("not a url", "/x", next).empty());

  CHECK(trg::SameOrigin("https://h.example/a", "https://H.Example:443/b?c"));
  CHECK(!trg::SameOrigin("http://h.example:443/a", "https://h.example:443/a"));
  CHECK(!trg::SameOrigin("https://h.example/a", "https://h.example:8443/a"));
  CHECK(!trg::SameOrigin("https://h.example/a", "https://other.example/a"));
  CHECK(!trg::SameOrigin("https://h.example/a", "not a url"));
}

void TestDiagnostics() {
  std::printf("diagnostics: one bounded line per request, nothing secret\n");
  Server server;
  trg::HttpOptions options = LoopbackOptions(server);
  options.operation = "test asset";
  options.headers = {{"Authorization", "Bearer diag-secret"}};
  const std::string path = "/signed/asset.zip?X-Amz-Signature=diag-signature&token=diag-token";
  const std::string body(3 << 20, 'd');
  server.Script(path, {Chunked(body)});
  Fetched fetched = Fetch(server.Url(path), options);
  CHECK(fetched.error.empty() && fetched.body.size() == body.size());
  CHECK(fetched.log.size() == 1);
  CHECK(Logged(fetched, "http test asset: done host=127.0.0.1 status=200 error=0 bytes=3145728/-1 redirects=0"));
  CHECK(!Logged(fetched, "reason="));

  server.Script("/to-signed?token=diag-token", {Redirect(path)});
  server.Script(path, {Status(503)});
  options.max_retries = 0;
  fetched = Fetch(server.Url("/to-signed?token=diag-token"), options);
  CHECK(fetched.log.size() == 2 && Logged(fetched, "http test asset: redirect host=127.0.0.1 status=302"));
  CHECK(Logged(fetched, "http test asset: failed host=127.0.0.1 status=503") && Logged(fetched, "reason=http"));

  server.Script("/cut", {CutShort("0123456789")});
  fetched = Fetch(server.Url("/cut"), options);
  CHECK(Logged(fetched, "status=200") && Logged(fetched, "bytes=5/10") && Logged(fetched, "reason=interrupted"));
  CHECK(Logged(fetched, "elapsed_ms="));

  for (const Fetched& checked : {fetched, Fetch(server.Url("/to-signed?token=diag-token"), options)}) {
    for (const std::string& line : checked.log) {
      CHECK(line.size() < 256);
      for (const char* secret : {"diag-signature", "diag-token", "diag-secret", "Bearer", "/signed", "?"}) {
        CHECK(line.find(secret) == std::string::npos);
      }
    }
    CHECK(checked.error.find("diag-") == std::string::npos && checked.error.find("127.0.0.1") == std::string::npos);
  }
}

#if !defined(_WIN32)
// A server certificate no trust store holds: curl must end the handshake and never send the request.
void TestUntrustedCertificate() {
  std::printf("https: a certificate that cannot be verified is refused\n");
  EVP_PKEY* key = nullptr;
  EVP_PKEY_CTX* generator = EVP_PKEY_CTX_new_id(EVP_PKEY_RSA, nullptr);
  CHECK(generator && EVP_PKEY_keygen_init(generator) > 0 && EVP_PKEY_CTX_set_rsa_keygen_bits(generator, 2048) > 0 &&
        EVP_PKEY_keygen(generator, &key) > 0);
  EVP_PKEY_CTX_free(generator);
  X509* certificate = X509_new();
  X509_set_version(certificate, 2);
  ASN1_INTEGER_set(X509_get_serialNumber(certificate), 1);
  X509_gmtime_adj(X509_getm_notBefore(certificate), -60);
  X509_gmtime_adj(X509_getm_notAfter(certificate), 3600);
  X509_set_pubkey(certificate, key);
  X509_NAME* name = X509_get_subject_name(certificate);
  X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC, reinterpret_cast<const unsigned char*>("127.0.0.1"), -1, -1, 0);
  X509_set_issuer_name(certificate, name);
  X509_EXTENSION* address = X509V3_EXT_conf_nid(nullptr, nullptr, NID_subject_alt_name, "IP:127.0.0.1");
  X509_add_ext(certificate, address, -1);
  X509_EXTENSION_free(address);
  CHECK(X509_sign(certificate, key, EVP_sha256()) > 0);
  SSL_CTX* context = SSL_CTX_new(TLS_server_method());
  CHECK(context && SSL_CTX_use_certificate(context, certificate) == 1 && SSL_CTX_use_PrivateKey(context, key) == 1);

  const SOCKET listener = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
  sockaddr_in where{};
  where.sin_family = AF_INET;
  inet_pton(AF_INET, "127.0.0.1", &where.sin_addr);
  CHECK(bind(listener, reinterpret_cast<sockaddr*>(&where), sizeof(where)) == 0 && listen(listener, 4) == 0);
  socklen_t length = sizeof(where);
  getsockname(listener, reinterpret_cast<sockaddr*>(&where), &length);

  std::atomic<bool> stop{false};
  std::atomic<int> connections{0};
  std::atomic<int> requests{0};
  std::thread server([&] {
    sigset_t pipe_signal;
    sigemptyset(&pipe_signal);
    sigaddset(&pipe_signal, SIGPIPE);
    pthread_sigmask(SIG_BLOCK, &pipe_signal, nullptr);
    while (!stop) {
      if (!Readable(listener, 20)) {
        continue;
      }
      const SOCKET client = accept(listener, nullptr, nullptr);
      if (client == INVALID_SOCKET) {
        continue;
      }
      ++connections;
      const timeval timeout{2, 0};
      setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
      SSL* session = SSL_new(context);
      SSL_set_fd(session, client);
      char buffer[256];
      if (SSL_accept(session) == 1 && SSL_read(session, buffer, sizeof(buffer)) > 0) {
        ++requests;
      }
      SSL_free(session);
      closesocket(client);
    }
  });

  trg::HttpOptions options;
  options.connect_timeout_ms = 5000;
  options.receive_timeout_ms = 5000;
  options.total_timeout_ms = 10000;
  const Fetched fetched = Fetch("https://127.0.0.1:" + std::to_string(ntohs(where.sin_port)) + "/asset", options);
  CHECK(!fetched.error.empty() && fetched.body.empty() && fetched.report.status == 0);
  CHECK(!fetched.report.transient && !fetched.report.timed_out && fetched.report.attempts == 1);
  CHECK(fetched.report.reason == "network" && fetched.report.system_error == 60);
  stop = true;
  server.join();
  CHECK(connections == 1 && requests == 0);
  closesocket(listener);
  SSL_CTX_free(context);
  X509_free(certificate);
  EVP_PKEY_free(key);
}
#endif

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  isolation::TestTemporaryRoot temporary("cfb-dl", FromUtf8(CFB_SOURCE_DIR));
#if defined(_WIN32)
  WSADATA data;
  if (WSAStartup(MAKEWORD(2, 2), &data) != 0) {
    std::printf("WSAStartup failed\n");
    return 1;
  }
#endif
  TestTimeouts();
  TestContentLength();
  TestStatusRetries();
  TestRetryAfter();
  TestRetryDeadlineAndCancel();
  TestNoRetryAfterFinalFailures();
  TestSafeDefaults();
  TestCancellation();
  TestDownloadDestination();
  TestLinksAndConcurrency();
  TestRedirects();
  TestRedirectHeaders();
  TestRedirectPolicy();
  TestDiagnostics();
#if defined(_WIN32)
  WSACleanup();
#else
  TestUntrustedCertificate();
#endif
  const std::string temporary_folder = Utf8(temporary.path());
  if (!temporary.Cleanup()) {
    ++g_failures;
    std::printf("  FAIL cannot clean %s\n", temporary_folder.c_str());
  }
  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
