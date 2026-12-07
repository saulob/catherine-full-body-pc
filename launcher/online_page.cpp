#include "online_page.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <exception>

#include <imgui.h>
#include <imgui_internal.h>

#include "cfb_frame_rate.h"
#include "net/online_version.h"
#include "online_settings.h"
#include "localization/ui_text.h"
#include "settings.h"

namespace cfb {
namespace {

const char* kOnlineHelp =
    "Lets the game's own Online menus find and start matches, and friends see each other. Players meet in the online "
    "service; the match itself runs directly between your PCs, or through the service's relay when they cannot reach "
    "each other.";
const char* kOfflineHelp = "The game runs offline: the launcher and the game make no online connections.";
const char* kNameHelp = "What other players see: up to 16 letters, digits, - or _.";
const char* kFriendCodeHelp = "Share this code so another player can add you.";
const char* kTestHelp = "Checks that you can reach the online service and that other players can reach you. Takes a few "
                        "seconds.";
const char* kUnreachable = "Cannot reach the online service right now. Run the Connection test for details.";
const char* kLobbyHiddenHelp =
    "Turn this on to let other Catherine: Full Body players see your Online name and send you a friend request.";
const char* kLobbyShownHelp = "Other Catherine: Full Body players can see your Online name and send you a friend request.";
constexpr float kLobbyListMinHeight = 180.0f;

bool OnWindows() { return net::host_platform() == "Windows"; }

int EngineHzOf(const trg::SettingsStore& settings) {
    return frame_rate::EngineHz(frame_rate::Parse(settings.Get(kFrameRateKey, frame_rate::kDefault.id)));
}

ImVec4 StateColor(const trg::Theme& t, ConnectionState state) {
    switch (state) {
    case ConnectionState::kConnected: return t.good_dot;
    case ConnectionState::kLimited:
    case ConnectionState::kConnecting: return t.accent;
    case ConnectionState::kNotReady: return t.warn_dot;
    case ConnectionState::kOffline: break;
    }
    return t.dim;
}

ImVec4 Mix(const ImVec4& a, const ImVec4& b, float t) {
    return ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t);
}

void BeginCard(const ImVec4& background, const ImVec4& border, float border_width, ImGuiChildFlags flags = 0,
               float height = 0.0f) {
    const float s = ImGui::GetFontSize() / trg::layout::kTextBody;
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 10.0f * s);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, border_width * s);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f * s, 10.0f * s));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, background);
    ImGui::PushStyleColor(ImGuiCol_Border, border);
    ImGui::BeginChild("##card", ImVec2(-FLT_MIN, height),
                      ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding |
                          (height > 0.0f ? 0 : ImGuiChildFlags_AutoResizeY) | flags);
}

void EndCard() {
    ImGui::EndChild();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(3);
}

// Online play is the saved switch: a shown launcher has no environment override for it.
net::OnlineConfig ConfigOf(const trg::SettingsStore& settings) {
    net::OnlineConfig config = OnlineConfigOf(settings);
    const bool on = config.enabled;
    net::apply_environment(config);
    config.enabled = on;
    return config;
}

// The name, then the status line in the row's help style with "Incompatible" in the attention colour.
void FriendRow(trg::Ui& ui, const OnlinePlayer& player, const OnlineClient::Game& game) {
    const FriendStatus status = FriendStatusOf(player, game.build, game.compat);
    ui.RowLeft(player.name.c_str());
    ImGui::PushFont(nullptr, trg::layout::kTextHelp);
    ImGui::TextColored(ui.theme().dim, "%s", Verbatim(status.text));
    if (status.incompatible) {
        ImGui::SameLine(0.0f, 0.0f);
        ImGui::TextColored(ui.theme().dim, " \xC2\xB7 ");
        ImGui::SameLine(0.0f, 0.0f);
        ImGui::TextColored(ui.theme().warn_dot, "%s", Tr("Incompatible"));
    }
    ImGui::PopFont();
    ui.RowControl();
}

} // namespace

OnlinePage::~OnlinePage() {
    if (worker_.joinable()) worker_.join();
}

void OnlinePage::Tick(LauncherSettings& settings, const OnlineClient::Game& game, double now) {
    game_ = game;
    const net::OnlineConfig config = ConfigOf(settings);
    const bool on = config.enabled;
    if (on != was_on_) {
        was_on_ = on;
        ClearTest();
        tab_ = OnlineTab::kSettings;
    }
    ForgetConnectionTestWhenOff(settings, on);
    RecordFinishedTest(settings, on);
    online_on_ = on;
    if (const std::string text = settings.Get(kConnectionTestResultKey, ""); text != last_test_text_) {
        last_test_text_ = text;
        has_last_test_ = net::decode_connection_facts(text, last_test_, last_test_at_);
    }
    client_.Update(on, config, game, now);
}

ConnectionStatus OnlinePage::Status() const {
    return ConnectionStatusOf(online_on_, client_.state().link, has_last_test_ ? &last_test_ : nullptr, testing_);
}

bool OnlinePage::PlayNeedsTest(const trg::SettingsStore& settings) const {
    const net::OnlineConfig config = ConfigOf(settings);
    if (OnlineFrameRateNotice(config.enabled, EngineHzOf(settings))) return false;
    return ConnectionTestNeeded(settings, config.enabled, testing_, net::connection_test_port(config));
}

void OnlinePage::RunTest(trg::Ui& ui) {
    if (testing_.exchange(true)) return;
    if (worker_.joinable()) worker_.join();
    const net::OnlineConfig config = ConfigOf(ui.settings());
    const uint16_t port = net::connection_test_port(config);
    worker_ = std::thread([this, config, port, user_dir = user_dir_] {
        net::ConnectionReport report;
        try {
            const net::Identity identity = net::load_identity(user_dir);
            report = net::run_connection_test(config, identity, net::online_id(config.name, identity.account),
                                              net::kOnlineGame, port);
        } catch (const std::exception& e) {
            std::printf("Connection test: stopped: %s\n", e.what());
            testing_ = false;
            return;
        }
        for (const std::string& detail : report.details) std::printf("Connection test: %s\n", detail.c_str());
        std::printf("Connection test: %s\n", report.verdict.c_str());
        {
            std::lock_guard<std::mutex> lock(mutex_);
            test_ = {true, std::move(report), port};
        }
        testing_ = false;
    });
}

void OnlinePage::RecordFinishedTest(LauncherSettings& settings, bool online_on) {
    uint16_t port = 0;
    std::string result;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!test_.done || test_.recorded) return;
        test_.recorded = true;
        port = test_.port;
        result = net::encode_connection_facts(test_.report.facts, int64_t(std::time(nullptr)));
    }
    if (online_on && !RecordConnectionTest(settings, port, result)) {
        std::printf("Connection test: could not save that it finished\n");
    }
}

void OnlinePage::ClearTest() {
    std::lock_guard<std::mutex> lock(mutex_);
    test_ = {};
}

void OnlinePage::Draw(trg::Ui& ui) {
    const bool on = ui.settings().GetBool(kOnlineEnabledKey, false);
    const bool lobby_visible = ui.settings().GetBool(kLobbyVisibleKey, false);
    const size_t requests = client_.state().incoming.size();
    for (const OnlineSection section : OnlinePageSections(on, tab_, requests, lobby_visible)) {
        switch (section) {
        case OnlineSection::kOnlinePlay: DrawOnlinePlay(ui, on); break;
        case OnlineSection::kTabs: DrawTabs(ui, requests); break;
        case OnlineSection::kStatusLine: DrawStatusLine(ui); break;
        case OnlineSection::kFriendRequests: DrawFriendRequests(ui); break;
        case OnlineSection::kOnlineName: ui.InputText("Online name", kNameHelp, kOnlineNameKey, net::kDefaultOnlineName); break;
        case OnlineSection::kFriendCode: DrawFriendCode(ui); break;
        case OnlineSection::kConnectionTest: DrawConnectionTest(ui); break;
        case OnlineSection::kFriends: DrawFriends(ui); break;
        case OnlineSection::kLobbyVisibility: DrawLobbyVisibility(ui); break;
        case OnlineSection::kLobbyPlayers: DrawLobbyPlayers(ui); break;
        }
    }
    ui.EndRows();
}

void OnlinePage::DrawOnlinePlay(trg::Ui& ui, bool on) {
    ui.Toggle("Online play", on ? kOnlineHelp : kOfflineHelp, kOnlineEnabledKey, false);
    if (const char* notice = OnlineFrameRateNotice(on, EngineHzOf(ui.settings()))) {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(ui.theme().accent, "%s", Verbatim(notice));
        ImGui::PopTextWrapPos();
        ui.Spacer(4);
    }
}

// Plain buttons so keyboard navigation and its highlight work as anywhere else on the page.
void OnlinePage::DrawTabs(trg::Ui& ui, size_t friend_requests) {
    ui.EndRows();
    ui.Spacer(4);
    const trg::Theme& t = ui.theme();
    const float s = ui.scale();
    const float left = ImGui::GetCursorScreenPos().x;
    const float width = ImGui::GetContentRegionAvail().x;
    float bottom = 0.0f;
    ImVec2 selected_min, selected_max;
    ImGui::PushFont(ui.fonts().semibold, trg::layout::kTextLabel);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(14.0f * s, 7.0f * s));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, t.frame_hot);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, t.frame_active);
    for (const OnlineTab tab : kOnlineTabs) {
        const bool selected = tab == tab_;
        std::string label = OnlineTabLabel(tab);
        if (tab == OnlineTab::kFriends && friend_requests > 0) label += " (" + std::to_string(friend_requests) + ")";
        if (tab != kOnlineTabs[0]) ImGui::SameLine(0.0f, 0.0f);
        ImGui::PushID(static_cast<int>(tab));
        ImGui::PushStyleColor(ImGuiCol_Text, selected ? t.accent : t.dim);
        if (ImGui::Button(Verbatim(label))) tab_ = tab;
        ImGui::PopStyleColor();
        ImGui::PopID();
        const ImVec2 min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
        bottom = max.y;
        if (selected) {
            selected_min = min;
            selected_max = max;
        }
    }
    ImGui::PopStyleColor(3);
    ImGui::PopStyleVar(3);
    ImGui::PopFont();
    // Pixel-aligned rectangles, as the row separators are: a long antialiased line is not drawn completely everywhere.
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const float base = std::floor(bottom) - 1.0f;
    draw->AddRectFilled(ImVec2(left, base), ImVec2(left + width, base + 1.0f), trg::Col(t.border_row));
    const float thick = std::max(2.0f, std::round(2.0f * s));
    draw->AddRectFilled(ImVec2(selected_min.x, std::floor(bottom) - thick), ImVec2(selected_max.x, std::floor(bottom)),
                        trg::Col(t.accent));
    ui.Spacer(4);
}

void OnlinePage::DrawFriendRequests(trg::Ui& ui) {
    const std::vector<OnlinePlayer> incoming = client_.state().incoming;
    const trg::Theme& t = ui.theme();
    const float s = ui.scale();
    ui.Heading(FriendSectionTitle("Incoming requests", incoming.size()).c_str());
    ui.Spacer(4);
    for (const OnlinePlayer& sender : incoming) {
        ImGui::PushID(("request" + sender.account).c_str());
        BeginCard(ImVec4(t.panel.x, t.panel.y, t.panel.z, 0.96f), ImVec4(t.accent.x, t.accent.y, t.accent.z, 0.55f), 1.0f);
        ImGui::PushFont(ui.fonts().semibold, 0.0f);
        ImGui::TextUnformatted(Tr("New friend request"));
        ImGui::PopFont();
        ImGui::PushStyleColor(ImGuiCol_Text, t.dim);
        ImGui::TextUnformatted(TrValue(sender.name + " wants to be your friend").c_str());
        ImGui::PopStyleColor();
        ImGui::Dummy(ImVec2(0, 2.0f * s));
        const float gap = ImGui::GetStyle().ItemSpacing.x;
        const float half = std::min(160.0f * s, (ImGui::GetContentRegionAvail().x - gap) * 0.5f);
        if (ui.AccentButton("Accept", ImVec2(half, 0))) client_.Accept(sender.account);
        ImGui::SameLine(0.0f, gap);
        if (ImGui::Button(Tr("Decline"), ImVec2(half, 0))) client_.Decline(sender.account);
        EndCard();
        ImGui::PopID();
        ui.Spacer(4);
    }
}

void OnlinePage::DrawFriendCode(trg::Ui& ui) {
    const OnlineClient::State& state = client_.state();
    ui.RowEmphasized("Your friend code", kFriendCodeHelp);
    ImGui::AlignTextToFramePadding();
    if (state.friend_code.empty()) {
        ImGui::TextDisabled("%s", Tr(state.link == OnlineClient::Link::kUnreachable ? "Not available right now" : "Connecting..."));
        return;
    }
    ImGui::PushFont(ui.fonts().semibold, trg::layout::kTextLabel);
    ImGui::TextUnformatted(Verbatim(state.friend_code));
    ImGui::PopFont();
    ImGui::SameLine();
    if (ImGui::Button((std::string(Tr("Copy")) + "##friend_code").c_str(), ImVec2(-FLT_MIN, 0))) {
        ImGui::SetClipboardText(state.friend_code.c_str());
        ui.SetStatus("Friend code copied.");
    }
}

bool OnlinePage::DrawRequiredTestRow(trg::Ui& ui, const ConnectionTestLook& look, const char* button, bool focus) {
    ui.RowLeft("Connection test", kTestHelp);
    ImGui::PushFont(ui.fonts().semibold, 0.0f);
    ImGui::TextColored(ui.theme().accent, "%s", look.required_text);
    ImGui::PopFont();
    ui.RowControl();
    ImGui::PushID("Connection test");
    if (focus) ImGui::SetKeyboardFocusHere();
    const bool clicked = look.primary_button ? ui.AccentButton(button) : ImGui::Button(button, ImVec2(-FLT_MIN, 0));
    ImGui::PopID();
    return clicked;
}

void OnlinePage::DrawConnectionTest(trg::Ui& ui) {
    const bool testing = testing_;
    const ConnectionTestLook look = ConnectionTestLookOf(PlayNeedsTest(ui.settings()));
    const char* button = Tr(testing ? "Testing..." : "Run test");
    const bool point = look.panel && pointed_;
    pointed_ = false;
    bool run = false;
    if (look.panel) {
        const trg::Theme& t = ui.theme();
        ui.EndRows();
        if (point) {
            pointed_at_ = ImGui::GetTime();
            ImGui::SetScrollHereY(0.3f);
        }
        const float emphasis = ConnectionTestEmphasis(ImGui::GetTime() - pointed_at_);
        const ImVec4 background = Mix(ImVec4(t.panel.x, t.panel.y, t.panel.z, 0.96f),
                                      ImVec4(t.accent.x, t.accent.y, t.accent.z, 0.96f), 0.06f + 0.12f * emphasis);
        const ImVec4 border = Mix(ImVec4(t.accent.x, t.accent.y, t.accent.z, 0.85f),
                                  ImVec4(t.accent_hot.x, t.accent_hot.y, t.accent_hot.z, 1.0f), emphasis);
        ui.Spacer(4);
        ImGui::PushID("connection-test");
        BeginCard(background, border, 1.5f + 1.5f * emphasis, ImGuiChildFlags_NavFlattened);
        run = DrawRequiredTestRow(ui, look, button, point);
        ui.EndRows();
        if (testing) {
            if (const char* note = ConnectionTestRunningNote(OnWindows())) ui.Help(note);
        }
        EndCard();
        ImGui::PopID();
        ui.Spacer(4);
    } else {
        run = ui.ButtonRow("Connection test", kTestHelp, button);
    }
    if (run && !testing) RunTest(ui);
    ui.EndRows();
    DrawStatusRows(ui, Status());
    ui.Spacer();
}

void OnlinePage::DrawStatusLine(trg::Ui& ui) {
    const ConnectionStatus status = Status();
    const trg::Theme& t = ui.theme();
    const float size = ImGui::GetFontSize();
    const ImVec2 at = ImGui::GetCursorScreenPos();
    ImGui::GetWindowDrawList()->AddCircleFilled(ImVec2(at.x + size * 0.3f, at.y + size * 0.55f), size * 0.3f,
                                                ImGui::GetColorU32(StateColor(t, status.state)));
    ImGui::Dummy(ImVec2(size * 0.6f, size));
    ImGui::SameLine();
    ImGui::PushFont(ui.fonts().semibold, 0.0f);
    ImGui::TextColored(StateColor(t, status.state), "%s", ConnectionStateText(status.state));
    ImGui::PopFont();
    ImGui::SameLine();
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextColored(t.dim, "%s", Verbatim(status.headline));
    ImGui::PopTextWrapPos();
    ui.Spacer(4);
}

// One row per area: its name, its status in the status colour, then what was measured.
void OnlinePage::DrawStatusRows(trg::Ui& ui, const ConnectionStatus& status) {
    using Mark = net::ConnectionReport::Mark;
    const trg::Theme& t = ui.theme();
    const std::string title = std::string(Tr("Connection status")) + ": " + ConnectionStateText(status.state);
    ui.Heading(title.c_str());
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextColored(StateColor(t, status.state), "%s", Verbatim(status.headline));
    ImGui::PopTextWrapPos();
    if (status.tested) {
        ImGui::PushFont(nullptr, trg::layout::kTextHelp);
        ImGui::TextColored(t.dim, "%s", Verbatim(TestedAgoText(int64_t(std::time(nullptr)) - last_test_at_)));
        ImGui::PopFont();
    }
    ui.Spacer(4);
    float label_width = ImGui::CalcTextSize(Tr("Router")).x * 1.6f;
    for (const ConnectionStatusRow& row : status.rows) label_width = std::max(label_width, ImGui::CalcTextSize(row.label.c_str()).x * 1.15f);
    const float status_width =
        std::max({ImGui::CalcTextSize(Tr("Connecting")).x, ImGui::CalcTextSize(Tr("Not tested")).x, ImGui::CalcTextSize(Tr("Not ready")).x}) +
        ImGui::GetStyle().ItemSpacing.x * 2.0f;
    for (const ConnectionStatusRow& row : status.rows) {
        const bool measured = std::string(row.status) != Tr("Not tested");
        const ImVec4 color = !measured                ? t.dim
                             : row.mark == Mark::kOk   ? t.good_dot
                             : row.mark == Mark::kNote ? t.accent
                                                       : t.warn_dot;
        const float left = ImGui::GetCursorPosX();
        ImGui::PushFont(ui.fonts().semibold, 0.0f);
        ImGui::TextUnformatted(Verbatim(row.label));
        ImGui::PopFont();
        ImGui::SameLine(left + label_width);
        ImGui::TextColored(color, "%s", row.status);
        ImGui::SameLine(left + label_width + status_width);
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(t.dim, "%s", Verbatim(row.text));
        ImGui::PopTextWrapPos();
    }
}

void OnlinePage::DrawFriends(trg::Ui& ui) {
    const OnlineClient::State state = client_.state();
    if (state.link == OnlineClient::Link::kUnreachable) {
        ui.Help(kUnreachable);
    } else if (!state.notice.empty()) {
        ui.Help(state.notice.c_str());
    }
    ui.Row("Add a friend", "Their friend code, for example ABCD-EFGH.");
    const char* send = Tr("Send request");
    const float send_width = ImGui::CalcTextSize(send).x + ImGui::GetStyle().FramePadding.x * 2.0f;
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - send_width - ImGui::GetStyle().ItemSpacing.x);
    ImGui::InputTextWithHint("##add_code", "XXXX-XXXX", add_code_, sizeof(add_code_), ImGuiInputTextFlags_CharsUppercase);
    ImGui::SameLine();
    if (ImGui::Button(send) && add_code_[0]) {
        client_.AddFriend(add_code_);
        add_code_[0] = 0;
    }
    if (!state.outgoing.empty()) {
        ui.EndRows();
        ui.Heading(FriendSectionTitle("Outgoing requests", state.outgoing.size()).c_str());
    }
    for (const OnlinePlayer& r : state.outgoing) {
        ui.Row(r.name.c_str(), "Not a friend yet: your request is waiting for an answer.");
        ImGui::PushID(("out" + r.account).c_str());
        if (ImGui::Button(Tr("Cancel request"), ImVec2(-FLT_MIN, 0))) client_.Decline(r.account);
        ImGui::PopID();
    }
    ui.EndRows();
    ui.Heading(FriendSectionTitle("Friends", state.friends.size()).c_str());
    for (const OnlinePlayer& f : state.friends) {
        FriendRow(ui, f, game_);
        ImGui::PushID(("f" + f.account).c_str());
        if (ImGui::Button(Tr("Remove"), ImVec2(-FLT_MIN, 0))) client_.Remove(f.account);
        ImGui::PopID();
    }
    if (state.fetched && state.friends.empty()) {
        ui.EndRows();
        ui.Help("No friends yet. Share your friend code, or add a friend's code above.");
        ui.Help(kFriendsOnlyByRequest);
    }
    ui.EndRows();
}

void OnlinePage::DrawLobbyVisibility(trg::Ui& ui) {
    const bool visible = ui.settings().GetBool(kLobbyVisibleKey, false);
    ui.Toggle("Show me in Lobby", visible ? kLobbyShownHelp : kLobbyHiddenHelp, kLobbyVisibleKey, false);
    ui.EndRows();
}

// The name, then its version (and platform when the lobby says) with "Incompatible" or "Other version" after it.
void OnlinePage::DrawLobbyPlayer(trg::Ui& ui, const LobbyPlayer& player) {
    const LobbyAction action = LobbyActionOf(player.relation);
    const LobbyStatus status = LobbyStatusOf(player, game_.compat, net::port_version());
    ui.RowLeft(player.name.c_str());
    ImGui::PushFont(nullptr, trg::layout::kTextHelp);
    ImGui::TextColored(ui.theme().dim, "%s", Verbatim(status.text));
    if (status.incompatible || status.other_version) {
        ImGui::SameLine(0.0f, 0.0f);
        ImGui::TextColored(ui.theme().dim, " \xC2\xB7 ");
        ImGui::SameLine(0.0f, 0.0f);
        ImGui::TextColored(status.incompatible ? ui.theme().warn_dot : ui.theme().accent, "%s",
                           Tr(status.incompatible ? "Incompatible" : "Other version"));
    }
    ImGui::PopFont();
    ui.RowControl();
    ImGui::PushID(player.player.c_str());
    if (!action.enabled) {
        ImGui::BeginDisabled();
        ImGui::Button(action.text, ImVec2(-FLT_MIN, 0));
        ImGui::EndDisabled();
    } else if (action.decline) {
        const float gap = ImGui::GetStyle().ItemSpacing.x;
        const float half = (ImGui::GetContentRegionAvail().x - gap) * 0.5f;
        if (ui.AccentButton(action.text, ImVec2(half, 0))) client_.RequestFromLobby(player.player);
        ImGui::SameLine(0.0f, gap);
        if (ImGui::Button(Tr("Decline"), ImVec2(half, 0))) client_.DeclineFromLobby(player.player);
    } else if (ImGui::Button(action.text, ImVec2(-FLT_MIN, 0))) {
        client_.RequestFromLobby(player.player);
    }
    ImGui::PopID();
}

void OnlinePage::DrawLobbyHeader(trg::Ui& ui, const OnlineClient::State& state) {
    const std::string title = FriendSectionTitle("Players in Lobby", state.lobby.size());
    ui.Heading(title.c_str());
    const float title_height = ImGui::GetItemRectSize().y;
    const float right = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
    const ImGuiStyle& style = ImGui::GetStyle();
    const char* idle = Tr("Refresh lobby");
    const char* busy = Tr("Refreshing...");
    const float button_width = std::max(ImGui::CalcTextSize(idle).x, ImGui::CalcTextSize(busy).x) + style.FramePadding.x * 2.0f;
    float left = right - button_width;
    ImGui::SameLine();
    const float line = ImGui::GetCursorPosY();
    if (state.lobby_fetched) {
        const int minutes = static_cast<int>((ImGui::GetTime() - state.lobby_updated_at) / 60.0);
        if (minutes != updated_minutes_) {
            updated_minutes_ = minutes;
            updated_text_ = LobbyUpdatedText(minutes);
        }
        ImGui::PushFont(nullptr, trg::layout::kTextHelp);
        const ImVec2 text = ImGui::CalcTextSize(updated_text_.c_str());
        left -= text.x + style.ItemSpacing.x;
        ImGui::SameLine(left);
        ImGui::SetCursorPosY(line + (title_height - text.y) * 0.5f);
        ImGui::TextColored(ui.theme().dim, "%s", Verbatim(updated_text_));
        ImGui::PopFont();
    }
    const bool refreshing = client_.LobbyRefreshing();
    ImGui::SameLine(right - button_width);
    ImGui::SetCursorPosY(line + (title_height - ImGui::GetFrameHeight()) * 0.5f);
    ImGui::BeginDisabled(refreshing || state.link != OnlineClient::Link::kUp);
    if (ImGui::Button(Verbatim(std::string(refreshing ? busy : idle) + "###refresh_lobby"), ImVec2(button_width, 0))) {
        client_.RefreshLobby(ImGui::GetTime());
    }
    ImGui::EndDisabled();
}

void OnlinePage::DrawLobbyList(trg::Ui& ui, const OnlineClient::State& state) {
    const trg::Theme& t = ui.theme();
    const float s = ui.scale();
    ui.Spacer(4);
    const float height = std::max(ImGui::GetContentRegionAvail().y - 2.0f * s, kLobbyListMinHeight * s);
    ImGui::PushID("lobby-list");
    BeginCard(ImVec4(t.panel.x, t.panel.y, t.panel.z, 0.96f), t.border_panel, 1.0f, ImGuiChildFlags_NavFlattened, height);
    switch (LobbyListStateOf(state.link, state.lobby_fetched, !state.lobby_problem.empty(), state.lobby.size())) {
    case LobbyListState::kConnecting: ui.Help("Connecting..."); break;
    case LobbyListState::kUnavailable: ui.Help(kLobbyUnavailable); break;
    case LobbyListState::kEmpty: ui.Help(kLobbyEmpty); break;
    case LobbyListState::kRows:
        for (const LobbyPlayer& player : state.lobby) DrawLobbyPlayer(ui, player);
        ui.EndRows();
        if (state.lobby_total > state.lobby.size()) {
            ui.Help((std::to_string(state.lobby_total - state.lobby.size()) + " more players are not shown.").c_str());
        }
        break;
    }
    EndCard();
    ImGui::PopID();
}

void OnlinePage::DrawLobbyPlayers(trg::Ui& ui) {
    client_.WatchLobby(ImGui::GetTime());
    const OnlineClient::State state = client_.state();
    DrawLobbyHeader(ui, state);
    if (state.link == OnlineClient::Link::kUnreachable) {
        ui.Help(kUnreachable);
    } else if (!state.lobby_problem.empty()) {
        ui.Help(state.lobby_problem.c_str());
    } else if (!state.notice.empty()) {
        ui.Help(state.notice.c_str());
    }
    DrawLobbyList(ui, state);
}

} // namespace cfb
