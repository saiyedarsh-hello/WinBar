#include "core/app.hpp"
#include "widgets/registry.hpp"

#include <dwmapi.h>
#include <shellapi.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <string>

namespace dw {

namespace {

constexpr wchar_t kMsgClassName[] = L"DeskWidgets.MessageWindow";
constexpr wchar_t kRunKeyPath[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kRunValueName[] = L"winBar";
constexpr UINT_PTR kLayerSyncTimerId = 100;

App* g_active_app = nullptr;

std::wstring get_window_class(HWND hwnd) {
    std::array<wchar_t, 128> buf{};
    const int len = GetClassNameW(hwnd, buf.data(), static_cast<int>(buf.size()));
    return (len > 0) ? std::wstring(buf.data(), static_cast<size_t>(len)) : std::wstring{};
}

HWND find_desktop_host_window() {
    HWND progman = FindWindowW(L"Progman", nullptr);
    if (progman && FindWindowExW(progman, nullptr, L"SHELLDLL_DefView", nullptr) != nullptr) {
        return progman;
    }

    HWND found = nullptr;
    EnumWindows([](HWND hwnd, LPARAM lparam) -> BOOL {
        if (FindWindowExW(hwnd, nullptr, L"SHELLDLL_DefView", nullptr) != nullptr) {
            *reinterpret_cast<HWND*>(lparam) = hwnd;
            return FALSE;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&found));

    return found ? found : progman;
}

bool is_normal_visible_app_window(HWND hwnd) {
    if (!hwnd || !IsWindowVisible(hwnd) || IsIconic(hwnd)) return false;

    const LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if ((ex & WS_EX_TOOLWINDOW) != 0) return false;
    if ((ex & WS_EX_NOACTIVATE) != 0) return false;
    if ((ex & WS_EX_TOPMOST) != 0) return false;

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == GetCurrentProcessId()) return false;

    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0) {
        return false;
    }

    RECT r{};
    if (!GetWindowRect(hwnd, &r) || (r.right - r.left) < 120 || (r.bottom - r.top) < 80) {
        return false;
    }

    const std::wstring cls = get_window_class(hwnd);
    if (cls == L"Progman" || cls == L"WorkerW" || cls == L"SHELLDLL_DefView" ||
        cls == L"Shell_TrayWnd" || cls == L"Shell_SecondaryTrayWnd" ||
        cls == L"Windows.UI.Core.CoreWindow") {
        return false;
    }
    return true;
}

// Walks the Z-order upward from the desktop host (Progman / WorkerW with SHELLDLL_DefView).
// Returns true only when NO visible non-minimized normal app sits above the desktop
// (i.e. real Show Desktop / Win+D / 4-finger swipe down / all apps minimized).
bool is_desktop_above_normal_apps() {
    HWND desktop = find_desktop_host_window();
    if (!desktop) return false;

    for (HWND cur = GetWindow(desktop, GW_HWNDPREV); cur != nullptr; cur = GetWindow(cur, GW_HWNDPREV)) {
        if (is_normal_visible_app_window(cur)) {
            return false;
        }
    }
    return true;
}

bool is_desktop_window(HWND hwnd) {
    if (!hwnd) return false;
    const std::wstring cls = get_window_class(hwnd);
    if (cls == L"Progman" || cls == L"SHELLDLL_DefView") {
        return true;
    }
    if (cls == L"WorkerW") {
        return FindWindowExW(hwnd, nullptr, L"SHELLDLL_DefView", nullptr) != nullptr;
    }
    return false;
}

bool is_transient_shell_window(HWND hwnd) {
    if (!hwnd) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == GetCurrentProcessId()) return true;

    const std::wstring cls = get_window_class(hwnd);
    return cls == L"Shell_TrayWnd" ||
           cls == L"Shell_SecondaryTrayWnd" ||
           cls == L"#32768" ||
           cls == L"NotifyIconOverflowWindow" ||
           cls == L"TopLevelWindowForOverflowXamlIsland";
}

void write_stdout_utf8(const std::string& s) {
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!h || h == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    WriteFile(h, s.data(), static_cast<DWORD>(s.size()), &written, nullptr);
}

std::string wide_to_utf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int needed = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (needed <= 1) return {};
    std::string out(static_cast<size_t>(needed - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, out.data(), needed, nullptr, nullptr);
    return out;
}

} // namespace

App::App() : top_bar_(*this), tray_(*this) {}

App::~App() {
    remove_desktop_hooks();
    top_bar_.destroy();
    tray_.destroy();
    hosts_.clear();
    if (msg_hwnd_) {
        DestroyWindow(msg_hwnd_);
        msg_hwnd_ = nullptr;
    }
    graphics_.shutdown();
}

void App::load_settings() {
    accent_ = static_cast<AccentPreset>(std::clamp(config_.get_int(L"general", L"accent", 0), 0, 4));
    opacity_ = std::clamp(config_.get_int(L"general", L"opacity_pct", 96) / 100.0f, 0.25f, 1.0f);
    locked_ = config_.get_bool(L"general", L"locked", false);
    click_through_ = config_.get_bool(L"general", L"click_through", false);
    always_on_top_ = config_.get_bool(L"general", L"always_on_top", false);
    snap_to_grid_ = config_.get_bool(L"general", L"snap_to_grid", false);
    auto_align_ = config_.get_bool(L"general", L"auto_align", true);
    top_bar_mode_ = true;
    reserve_top_space_ = config_.get_bool(L"general", L"reserve_top_space", true);
    pause_on_fullscreen_ = config_.get_bool(L"general", L"pause_on_fullscreen", true);
    bar_show_media_ = config_.get_bool(L"topbar", L"show_media", true);
    bar_show_weather_ = config_.get_bool(L"topbar", L"show_weather", true);
    bar_show_stats_ = config_.get_bool(L"topbar", L"show_stats", true);
    bar_show_volume_ = config_.get_bool(L"topbar", L"show_volume", true);
    bar_show_battery_ = config_.get_bool(L"topbar", L"show_battery", true);
}

void App::compute_default_position(size_t index, const WidgetSize& logical_size, int& out_x, int& out_y) const {
    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);

    const UINT dpi = GetDpiForSystem();
    const float scale = static_cast<float>(dpi ? dpi : 96) / 96.0f;
    const int margin = static_cast<int>(28.0f * scale);
    const int gap = static_cast<int>(16.0f * scale);
    const int w = static_cast<int>(logical_size.width * scale);

    // Stack neatly along the top-right corner of the primary monitor work area.
    out_x = work.right - w - margin;
    int y = work.top + margin;
    for (size_t i = 0; i < index && i < hosts_.size(); ++i) {
        y += static_cast<int>(hosts_[i]->widget()->logical_size().height * scale) + gap;
    }
    out_y = y;
}

bool App::initialize(HINSTANCE hinstance) {
    hinstance_ = hinstance;

    config_.initialize(L"DeskWidgets");
    load_settings();

    if (!graphics_.initialize()) {
        return false;
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = App::msg_wnd_proc;
    wc.hInstance = hinstance_;
    wc.lpszClassName = kMsgClassName;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }

    taskbar_created_msg_ = RegisterWindowMessageW(L"TaskbarCreated");

    // Hidden tool window (rather than HWND_MESSAGE) so we also receive TaskbarCreated broadcasts.
    msg_hwnd_ = CreateWindowExW(
        WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        kMsgClassName,
        L"winBarHost",
        WS_POPUP,
        0, 0, 0, 0,
        nullptr,
        nullptr,
        hinstance_,
        this);
    if (!msg_hwnd_) {
        return false;
    }

    if (!WidgetHost::register_window_class(hinstance_)) {
        return false;
    }
    if (!TopBar::register_window_classes(hinstance_)) {
        return false;
    }

    tray_.create(msg_hwnd_);
    register_builtin_widgets(registry_);

    if (top_bar_mode_) {
        if (!top_bar_.create(hinstance_)) {
            return false;
        }
        install_desktop_hooks();
    } else {
        create_floating_widgets();
        install_desktop_hooks();
        sync_desktop_layer();
    }

    return true;
}

void App::create_floating_widgets() {
    destroy_floating_widgets();
    auto widgets = registry_.create_all();
    hosts_.reserve(widgets.size());

    for (size_t i = 0; i < widgets.size(); ++i) {
        const WidgetSize sz = widgets[i]->logical_size();
        int dx = 0;
        int dy = 0;
        compute_default_position(i, sz, dx, dy);

        auto host = std::make_unique<WidgetHost>(*this, std::move(widgets[i]));
        if (host->create(hinstance_, dx, dy)) {
            hosts_.push_back(std::move(host));
        }
    }
}

void App::destroy_floating_widgets() {
    hosts_.clear();
}

int App::run() {
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return static_cast<int>(msg.wParam);
}

void App::quit() {
    PostQuitMessage(0);
}

int App::run_self_test() {
    if (!graphics_.initialize()) {
        write_stdout_utf8("FAIL: Direct2D/DirectWrite initialization failed\n");
        return 1;
    }

    config_.initialize(L"DeskWidgets");
    load_settings();
    register_builtin_widgets(registry_);

    auto widgets = registry_.create_all();
    write_stdout_utf8("winBar self-test starting...\n");
    write_stdout_utf8("Registered widgets: " + std::to_string(widgets.size()) + "\n");

    int failures = 0;
    for (auto& w : widgets) {
        const std::wstring name = w->display_name();
        const std::wstring id = w->id();
        auto host = std::make_unique<WidgetHost>(*this, std::move(w));
        UINT px_w = 0, px_h = 0;
        const bool ok = host->render_offscreen_test(96.0f, px_w, px_h);
        if (!ok) {
            ++failures;
            write_stdout_utf8("  [FAIL] " + wide_to_utf8(name) + " (" + wide_to_utf8(id) + ")\n");
        } else {
            write_stdout_utf8(
                "  [OK]   " + wide_to_utf8(name) + " (" + wide_to_utf8(id) + ") -> " +
                std::to_string(px_w) + "x" + std::to_string(px_h) + " px @ 96 DPI\n");
        }
    }

    if (failures > 0) {
        write_stdout_utf8("Self-test failed.\n");
        return 1;
    }
    write_stdout_utf8("Self-test passed cleanly.\n");
    return 0;
}

bool App::should_pause_updates() const {
    if (!pause_on_fullscreen_) return false;
    QUERY_USER_NOTIFICATION_STATE state = QUNS_ACCEPTS_NOTIFICATIONS;
    if (SUCCEEDED(SHQueryUserNotificationState(&state))) {
        return state == QUNS_RUNNING_D3D_FULL_SCREEN || state == QUNS_PRESENTATION_MODE;
    }
    return false;
}

void App::set_accent(AccentPreset accent) {
    accent_ = accent;
    config_.set_int(L"general", L"accent", static_cast<int>(accent_));
    for (auto& h : hosts_) h->apply_style_and_redraw();
    top_bar_.apply_style_and_redraw();
}

void App::set_opacity(float opacity) {
    opacity_ = std::clamp(opacity, 0.25f, 1.0f);
    config_.set_int(L"general", L"opacity_pct", static_cast<int>(opacity_ * 100.0f + 0.5f));
    for (auto& h : hosts_) h->request_redraw();
    top_bar_.apply_style_and_redraw();
}

void App::set_locked(bool locked) {
    locked_ = locked;
    config_.set_bool(L"general", L"locked", locked_);
}

void App::set_click_through(bool enabled) {
    click_through_ = enabled;
    config_.set_bool(L"general", L"click_through", click_through_);
    for (auto& h : hosts_) h->apply_click_through();
}

void App::set_always_on_top(bool on_top) {
    always_on_top_ = on_top;
    config_.set_bool(L"general", L"always_on_top", always_on_top_);
    for (auto& h : hosts_) h->apply_layer_mode();
}

void App::set_snap_to_grid(bool snap) {
    snap_to_grid_ = snap;
    config_.set_bool(L"general", L"snap_to_grid", snap_to_grid_);
}

void App::set_auto_align(bool align) {
    auto_align_ = align;
    config_.set_bool(L"general", L"auto_align", auto_align_);
}

void App::set_top_bar_mode(bool enabled) {
    if (top_bar_mode_ == enabled) return;
    top_bar_mode_ = enabled;
    config_.set_bool(L"general", L"top_bar_mode", top_bar_mode_);

    if (top_bar_mode_) {
        destroy_floating_widgets();
        top_bar_.create(hinstance_);
        install_desktop_hooks();
    } else {
        top_bar_.destroy();
        create_floating_widgets();
        install_desktop_hooks();
        desktop_raised_ = false;
        sync_desktop_layer();
    }
}

void App::set_reserve_top_space(bool reserve) {
    reserve_top_space_ = reserve;
    config_.set_bool(L"general", L"reserve_top_space", reserve_top_space_);
    top_bar_.apply_reserve_space();
}

void App::apply_sibling_alignment(const WidgetHost* moving, int& x, int& y, int w, int h) const {
    if (!auto_align_ || !moving) return;

    constexpr int kSnapDist = 11;
    constexpr int kGap = 12;

    int best_dx = kSnapDist + 1;
    int best_dy = kSnapDist + 1;
    int target_x = x;
    int target_y = y;

    auto try_snap_x = [&](int candidate_x) {
        const int d = std::abs(candidate_x - x);
        if (d < best_dx) {
            best_dx = d;
            target_x = candidate_x;
        }
    };
    auto try_snap_y = [&](int candidate_y) {
        const int d = std::abs(candidate_y - y);
        if (d < best_dy) {
            best_dy = d;
            target_y = candidate_y;
        }
    };

    for (const auto& host : hosts_) {
        if (host.get() == moving || !host->is_visible() || !host->hwnd()) continue;
        RECT r{};
        if (!GetWindowRect(host->hwnd(), &r)) continue;
        const int ox = r.left;
        const int oy = r.top;
        const int ow = r.right - r.left;
        const int oh = r.bottom - r.top;

        // Horizontal alignment (edges, center, or neat inline gap side-by-side).
        try_snap_x(ox);                  // left to left
        try_snap_x(ox + ow - w);         // right to right
        try_snap_x(ox + (ow - w) / 2);   // center to center
        try_snap_x(ox + ow + kGap);      // immediately right of sibling
        try_snap_x(ox - w - kGap);       // immediately left of sibling

        // Vertical alignment (edges, center, or neat inline vertical stack).
        try_snap_y(oy);                  // top to top
        try_snap_y(oy + oh - h);         // bottom to bottom
        try_snap_y(oy + (oh - h) / 2);   // center to center
        try_snap_y(oy + oh + kGap);      // immediately below sibling
        try_snap_y(oy - h - kGap);       // immediately above sibling
    }

    if (best_dx <= kSnapDist) x = target_x;
    if (best_dy <= kSnapDist) y = target_y;
}

void App::set_pause_on_fullscreen(bool pause) {
    pause_on_fullscreen_ = pause;
    config_.set_bool(L"general", L"pause_on_fullscreen", pause_on_fullscreen_);
}

void App::set_bar_show_media(bool show) {
    bar_show_media_ = show;
    config_.set_bool(L"topbar", L"show_media", bar_show_media_);
    top_bar_.apply_style_and_redraw();
}

void App::set_bar_show_weather(bool show) {
    bar_show_weather_ = show;
    config_.set_bool(L"topbar", L"show_weather", bar_show_weather_);
    top_bar_.apply_style_and_redraw();
}

void App::set_bar_show_stats(bool show) {
    bar_show_stats_ = show;
    config_.set_bool(L"topbar", L"show_stats", bar_show_stats_);
    top_bar_.apply_style_and_redraw();
}

void App::set_bar_show_volume(bool show) {
    bar_show_volume_ = show;
    config_.set_bool(L"topbar", L"show_volume", bar_show_volume_);
    top_bar_.apply_style_and_redraw();
}

void App::set_bar_show_battery(bool show) {
    bar_show_battery_ = show;
    config_.set_bool(L"topbar", L"show_battery", bar_show_battery_);
    top_bar_.apply_style_and_redraw();
}

bool App::start_with_windows() const {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKeyPath, 0, KEY_READ, &key) != ERROR_SUCCESS) {
        return false;
    }
    DWORD type = 0;
    DWORD size = 0;
    const LONG rc = RegQueryValueExW(key, kRunValueName, nullptr, &type, nullptr, &size);
    RegCloseKey(key);
    return rc == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ);
}

void App::set_start_with_windows(bool enable) {
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRunKeyPath, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS) {
        return;
    }
    if (enable) {
        std::array<wchar_t, MAX_PATH> exe_path{};
        const DWORD len = GetModuleFileNameW(nullptr, exe_path.data(), static_cast<DWORD>(exe_path.size()));
        if (len > 0) {
            const std::wstring cmd = L"\"" + std::wstring(exe_path.data(), len) + L"\"";
            RegSetValueExW(
                key,
                kRunValueName,
                0,
                REG_SZ,
                reinterpret_cast<const BYTE*>(cmd.c_str()),
                static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t)));
        }
    } else {
        RegDeleteValueW(key, kRunValueName);
    }
    RegCloseKey(key);
}

void App::show_all_widgets() {
    for (auto& h : hosts_) {
        h->set_visible(true);
    }
}

void App::reset_positions() {
    for (size_t i = 0; i < hosts_.size(); ++i) {
        int x = 0, y = 0;
        compute_default_position(i, hosts_[i]->widget()->logical_size(), x, y);
        hosts_[i]->set_position(x, y, true);
        hosts_[i]->set_visible(true, true);
    }
}

void CALLBACK App::win_event_proc(
    HWINEVENTHOOK /*hook*/,
    DWORD /*event*/,
    HWND /*hwnd*/,
    LONG /*id_object*/,
    LONG /*id_child*/,
    DWORD /*event_thread*/,
    DWORD /*event_time*/) {
    if (g_active_app) {
        g_active_app->sync_desktop_layer();
        g_active_app->schedule_layer_sync();
    }
}

void App::install_desktop_hooks() {
    g_active_app = this;
    if (!fg_hook_) {
        fg_hook_ = SetWinEventHook(
            EVENT_SYSTEM_FOREGROUND,
            EVENT_SYSTEM_FOREGROUND,
            nullptr,
            App::win_event_proc,
            0, 0,
            WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    }
    if (!min_hook_) {
        min_hook_ = SetWinEventHook(
            EVENT_SYSTEM_MINIMIZESTART,
            EVENT_SYSTEM_MINIMIZESTART,
            nullptr,
            App::win_event_proc,
            0, 0,
            WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    }
    if (!restore_hook_) {
        restore_hook_ = SetWinEventHook(
            EVENT_SYSTEM_MINIMIZEEND,
            EVENT_SYSTEM_MINIMIZEEND,
            nullptr,
            App::win_event_proc,
            0, 0,
            WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    }
}

void App::remove_desktop_hooks() {
    if (msg_hwnd_) {
        KillTimer(msg_hwnd_, kLayerSyncTimerId);
    }
    if (fg_hook_) {
        UnhookWinEvent(fg_hook_);
        fg_hook_ = nullptr;
    }
    if (min_hook_) {
        UnhookWinEvent(min_hook_);
        min_hook_ = nullptr;
    }
    if (restore_hook_) {
        UnhookWinEvent(restore_hook_);
        restore_hook_ = nullptr;
    }
    if (g_active_app == this) {
        g_active_app = nullptr;
    }
}

void App::schedule_layer_sync() {
    if (msg_hwnd_) {
        // Re-check shortly after animations finish (covers Win+D and 4-finger Show Desktop).
        SetTimer(msg_hwnd_, kLayerSyncTimerId, 90, nullptr);
    }
}

void App::sync_desktop_layer() {
    if (top_bar_mode_) {
        top_bar_.ensure_on_top();
        return;
    }
    if (always_on_top_) return;

    const HWND fg = GetForegroundWindow();
    const bool desktop_on_top = is_desktop_above_normal_apps();
    bool new_raised = false;

    if (desktop_on_top) {
        // Only raise above the desktop shell when NO normal app sits above the desktop.
        // That way clicking the wallpaper beside an open app NEVER pulls widgets over the app.
        if (is_desktop_window(fg) || fg == nullptr || is_transient_shell_window(fg)) {
            new_raised = true;
        } else {
            new_raised = false;
        }
    } else {
        new_raised = false;
    }

    if (new_raised != desktop_raised_) {
        desktop_raised_ = new_raised;
        for (auto& h : hosts_) {
            h->apply_layer_mode();
        }
    }
}

LRESULT CALLBACK App::msg_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    App* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lparam);
        self = reinterpret_cast<App*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<App*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (self) {
        if (msg == TrayIcon::kTrayCallbackMsg) {
            self->tray_.handle_callback(lparam);
            return 0;
        }
        if (msg == WM_TIMER && wparam == kLayerSyncTimerId) {
            KillTimer(hwnd, kLayerSyncTimerId);
            self->sync_desktop_layer();
            return 0;
        }
        if (self->taskbar_created_msg_ != 0 && msg == self->taskbar_created_msg_) {
            // Explorer restarted: recreate tray icon and restore top bar or widget layer.
            self->tray_.destroy();
            self->tray_.create(hwnd);
            if (self->top_bar_mode_) {
                self->top_bar_.handle_explorer_restart();
            } else {
                self->desktop_raised_ = false;
                self->sync_desktop_layer();
                for (auto& h : self->hosts_) {
                    h->apply_layer_mode();
                }
            }
            return 0;
        }
    }

    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

} // namespace dw
