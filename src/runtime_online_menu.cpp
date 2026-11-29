// The in-game Online overlay's model on the game thread: fed from the local player's pad samples, read by the runtime
// UI on the present thread. Nothing exists with Online play off.
#include <chrono>
#include <cstdio>
#include <mutex>

extern "C" {
#include "runtime.h"
}
#include "cfb_online_view.h"
#include "online_menu.h"
#include "runtime_online.h"

// Weak: tests link the runtime without the launcher's controller prompts.
extern "C" __attribute__((weak)) int cfb_controller_prompts_xbox(void);

namespace cfb::online {
namespace {

class ServiceApi final : public menu::Api {
public:
    MenuSnapshot Snapshot() override { return menu_snapshot(); }
    bool Invite(const std::string& account, const std::string& name) override { return menu_invite(account, name); }
    void Answer(const std::string& invitation, bool accept) override { menu_answer(invitation, accept); }
    void ChooseRoom(const std::string& account, const std::string& name) override { menu_choose_room(account, name); }
};

std::mutex g_mutex;
ServiceApi g_api;
menu::OnlineMenu g_menu(g_api);

double Now() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

void Copy(char* out, const std::string& text) { std::snprintf(out, CFB_ONLINE_VIEW_TEXT, "%s", text.c_str()); }

} // namespace
} // namespace cfb::online

using namespace cfb;

extern "C" uint32_t runtime_online_menu_buttons(uint32_t buttons) {
    if (!runtime_online_active()) return buttons;
    std::lock_guard<std::mutex> lock(online::g_mutex);
    return online::g_menu.Feed(buttons, online::Now());
}

extern "C" int runtime_online_menu_captures(void) {
    if (!runtime_online_active()) return 0;
    std::lock_guard<std::mutex> lock(online::g_mutex);
    return online::g_menu.Captures() ? 1 : 0;
}

extern "C" int runtime_online_menu_view(CfbOnlineView* view) {
    if (!view || !runtime_online_active()) return 0;
    std::lock_guard<std::mutex> lock(online::g_mutex);
    *view = CfbOnlineView{};
    const bool xbox = !cfb_controller_prompts_xbox || cfb_controller_prompts_xbox() != 0;
    const online::MenuSnapshot& snap = online::g_menu.snapshot();
    online::Copy(view->prompt, menu::RoomPrompt(snap));
    if (menu::InviteShortcut(snap)) std::snprintf(view->prompt_button, sizeof(view->prompt_button), "%s", xbox ? "Y" : "Triangle");
    if (online::g_menu.Captures()) {
        view->dialog_open = 1;
        online::Copy(view->dialog_title, online::g_menu.Title());
        for (const menu::Row& row : online::g_menu.Rows()) {
            if (view->row_count == CFB_ONLINE_VIEW_ROWS) break;
            view->row_selectable[view->row_count] = row.selectable;
            online::Copy(view->rows[view->row_count++], row.text);
        }
        view->cursor = online::g_menu.cursor();
    }
    std::snprintf(view->confirm, sizeof(view->confirm), "%s", xbox ? "A" : "Cross");
    std::snprintf(view->back, sizeof(view->back), "%s", xbox ? "B" : "Circle");
    online::Copy(view->note, online::g_menu.Note());
    return view->prompt[0] || view->dialog_open || view->note[0];
}
