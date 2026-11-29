#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

#include "net/connection_test.h"
#include "online_client.h"
#include "online_view.h"
#include "trg/launcher.h"
#include "trg/settings.h"

namespace cfb {

class LauncherSettings;

// The launcher's Online page: Online play, then with it on the Settings, Friends and Lobby tabs. The Lobby lists
// players, not rooms: matches start in the game's own Online menu, never here. Its lobby link (OnlineClient) runs on every launcher frame, not only while the
// page is shown.
class OnlinePage {
public:
    explicit OnlinePage(std::filesystem::path user_dir) : user_dir_(user_dir), client_(std::move(user_dir)) {}
    ~OnlinePage();
    OnlinePage(const OnlinePage&) = delete;
    OnlinePage& operator=(const OnlinePage&) = delete;

    void Tick(LauncherSettings& settings, const OnlineClient::Game& game, double now);
    // Friend requests waiting for an answer: the sidebar badge.
    size_t PendingRequests() const { return client_.state().incoming.size(); }
    // Online play is on and no Connection test has finished on the game's UDP port, or one is running.
    bool PlayNeedsTest(const trg::SettingsStore& settings) const;
    // PLAY was pressed while it waits for the test: the next Draw opens its tab, scrolls to the section, brightens it for
    // a moment and focuses Run test.
    void PointToConnectionTest() {
        tab_ = OnlineTab::kSettings;
        pointed_ = true;
    }
    void Draw(trg::Ui& ui);

private:
    struct TestResult {
        bool done = false;
        net::ConnectionReport report;
        uint16_t port = 0;
        bool recorded = false;
    };

    void RunTest(trg::Ui& ui);
    void ClearTest();
    void RecordFinishedTest(LauncherSettings& settings, bool online_on);
    void DrawOnlinePlay(trg::Ui& ui, bool on);
    void DrawTabs(trg::Ui& ui, size_t friend_requests);
    void DrawFriendRequests(trg::Ui& ui);
    void DrawFriendCode(trg::Ui& ui);
    void DrawConnectionTest(trg::Ui& ui);
    ConnectionStatus Status() const;
    void DrawStatusLine(trg::Ui& ui);
    void DrawStatusRows(trg::Ui& ui, const ConnectionStatus& status);
    bool DrawRequiredTestRow(trg::Ui& ui, const ConnectionTestLook& look, const char* button, bool focus);
    void DrawFriends(trg::Ui& ui);
    void DrawLobbyVisibility(trg::Ui& ui);
    void DrawLobbyPlayers(trg::Ui& ui);
    void DrawLobbyHeader(trg::Ui& ui, const OnlineClient::State& state);
    void DrawLobbyList(trg::Ui& ui, const OnlineClient::State& state);
    void DrawLobbyPlayer(trg::Ui& ui, const LobbyPlayer& player);

    std::filesystem::path user_dir_;
    OnlineClient::Game game_;
    bool online_on_ = false;
    std::string last_test_text_;
    bool has_last_test_ = false;
    net::ConnectionFacts last_test_;
    int64_t last_test_at_ = 0;
    OnlineClient client_;
    OnlineTab tab_ = OnlineTab::kSettings;
    bool was_on_ = false;
    bool pointed_ = false;
    double pointed_at_ = -1e9;
    std::mutex mutex_;
    std::thread worker_;
    std::atomic<bool> testing_{false};
    TestResult test_;
    char add_code_[16] = {};
    int updated_minutes_ = -1;
    std::string updated_text_;
};

} // namespace cfb
