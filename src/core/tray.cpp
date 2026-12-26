#include "core/tray.hpp"
#include "core/app.hpp"
#include "core/popup_menu.hpp"
#include "resource.h"

#include <cmath>
#include <cstring>
#include <vector>

namespace dw {

namespace {

enum TrayCmd : UINT {
    TRAY_RESERVE_SPACE  = 1201,
    TRAY_PAUSE_FS       = 1202,
    TRAY_AUTOSTART      = 1203,
    TRAY_SHOW_MEDIA     = 1204,
    TRAY_SHOW_WEATHER   = 1205,
    TRAY_SHOW_STATS     = 1206,
    TRAY_SHOW_VOLUME    = 1207,
    TRAY_SHOW_BATTERY   = 1208,
    TRAY_OPACITY_75     = 1211,
    TRAY_OPACITY_90     = 1212,
    TRAY_OPACITY_100    = 1213,
    TRAY_ACCENT_BASE    = 1220, // 1220..1224
    TRAY_OPEN_CONFIG    = 1230,
    TRAY_EXIT           = 1299,
};

} // namespace

TrayIcon::TrayIcon(App& app) : app_(app) {}

TrayIcon::~TrayIcon() {
    destroy();
}

// Loads the embedded high-res DeskWidgets app icon sized crisply for the system tray.
HICON TrayIcon::create_app_icon() const {
    const int cx = GetSystemMetrics(SM_CXSMICON);
    const int cy = GetSystemMetrics(SM_CYSMICON);
    HICON loaded = static_cast<HICON>(LoadImageW(
        GetModuleHandleW(nullptr),
        MAKEINTRESOURCEW(IDI_DESKWIDGETS),
        IMAGE_ICON,
        cx > 0 ? cx : 16,
        cy > 0 ? cy : 16,
        LR_DEFAULTCOLOR));
    return loaded;
}

bool TrayIcon::create(HWND message_hwnd) {
    hwnd_ = message_hwnd;
    icon_ = create_app_icon();

    nid_ = {};
    nid_.cbSize = sizeof(nid_);
    nid_.hWnd = hwnd_;
    nid_.uID = 1;
    nid_.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid_.uCallbackMessage = kTrayCallbackMsg;
    nid_.hIcon = icon_ ? icon_ : LoadIconW(nullptr, IDI_APPLICATION);
    wcscpy_s(nid_.szTip, L"winBar");

    added_ = Shell_NotifyIconW(NIM_ADD, &nid_) != FALSE;
    return added_;
}

void TrayIcon::destroy() {
    if (added_) {
        Shell_NotifyIconW(NIM_DELETE, &nid_);
        added_ = false;
    }
    if (icon_) {
        DestroyIcon(icon_);
        icon_ = nullptr;
    }
}

void TrayIcon::handle_callback(LPARAM lparam) {
    switch (LOWORD(lparam)) {
        case WM_RBUTTONUP:
        case WM_CONTEXTMENU:
            show_menu();
            break;
        default:
            break;
    }
}

void TrayIcon::show_menu() {
    std::vector<ObsidianMenuItem> widgets_sub = {
        ObsidianMenuItem::make_action(TRAY_SHOW_MEDIA,   L"Music (Now Playing)",      app_.bar_show_media()),
        ObsidianMenuItem::make_action(TRAY_SHOW_WEATHER, L"Weather",                  app_.bar_show_weather()),
        ObsidianMenuItem::make_action(TRAY_SHOW_STATS,   L"System Stats (CPU / RAM)", app_.bar_show_stats()),
        ObsidianMenuItem::make_action(TRAY_SHOW_VOLUME,  L"Volume & Mixer",           app_.bar_show_volume()),
        ObsidianMenuItem::make_action(TRAY_SHOW_BATTERY, L"Battery",                  app_.bar_show_battery()),
    };

    std::vector<ObsidianMenuItem> accent_sub;
    for (int i = 0; i < 5; ++i) {
        const auto preset = static_cast<AccentPreset>(i);
        const AccentPalette pal = get_accent_palette(preset);
        accent_sub.push_back(ObsidianMenuItem::make_swatch(TRAY_ACCENT_BASE + i, pal.name, pal.primary, preset == app_.accent()));
    }

    const int op_pct = static_cast<int>(std::lround(app_.opacity() * 100.0f));
    std::vector<ObsidianMenuItem> opacity_sub = {
        ObsidianMenuItem::make_action(TRAY_OPACITY_75,  L"75%",  op_pct <= 80),
        ObsidianMenuItem::make_action(TRAY_OPACITY_90,  L"90%",  op_pct > 80 && op_pct <= 95),
        ObsidianMenuItem::make_action(TRAY_OPACITY_100, L"100%", op_pct > 95),
    };

    std::vector<ObsidianMenuItem> items = {
        ObsidianMenuItem::make_submenu(L"Bar Widgets", std::move(widgets_sub)),
        ObsidianMenuItem::make_separator(),
        ObsidianMenuItem::make_action(TRAY_RESERVE_SPACE, L"Reserve Top Space",  app_.reserve_top_space()),
        ObsidianMenuItem::make_action(TRAY_PAUSE_FS,      L"Hide on Fullscreen", app_.pause_on_fullscreen()),
        ObsidianMenuItem::make_separator(),
        ObsidianMenuItem::make_submenu(L"Accent Color", std::move(accent_sub)),
        ObsidianMenuItem::make_submenu(L"Opacity",      std::move(opacity_sub)),
        ObsidianMenuItem::make_separator(),
        ObsidianMenuItem::make_action(TRAY_AUTOSTART,   L"Start with Windows", app_.start_with_windows()),
        ObsidianMenuItem::make_separator(),
        ObsidianMenuItem::make_action(TRAY_OPEN_CONFIG, L"Open Config File"),
        ObsidianMenuItem::make_action(TRAY_EXIT,        L"Exit", false, true),
    };

    POINT pt{};
    GetCursorPos(&pt);
    const AccentPalette pal = get_accent_palette(app_.accent());
    const UINT cmd = show_obsidian_menu(hwnd_, app_.graphics(), items, pt, pal.primary, true);

    if (cmd == 0) return;

    if (cmd >= TRAY_ACCENT_BASE && cmd < TRAY_ACCENT_BASE + 5) {
        app_.set_accent(static_cast<AccentPreset>(cmd - TRAY_ACCENT_BASE));
        return;
    }

    switch (cmd) {
        case TRAY_RESERVE_SPACE: app_.set_reserve_top_space(!app_.reserve_top_space()); break;
        case TRAY_PAUSE_FS:      app_.set_pause_on_fullscreen(!app_.pause_on_fullscreen()); break;
        case TRAY_AUTOSTART:     app_.set_start_with_windows(!app_.start_with_windows()); break;
        case TRAY_SHOW_MEDIA:    app_.set_bar_show_media(!app_.bar_show_media()); break;
        case TRAY_SHOW_WEATHER:  app_.set_bar_show_weather(!app_.bar_show_weather()); break;
        case TRAY_SHOW_STATS:    app_.set_bar_show_stats(!app_.bar_show_stats()); break;
        case TRAY_SHOW_VOLUME:   app_.set_bar_show_volume(!app_.bar_show_volume()); break;
        case TRAY_SHOW_BATTERY:  app_.set_bar_show_battery(!app_.bar_show_battery()); break;
        case TRAY_OPACITY_75:    app_.set_opacity(0.75f); break;
        case TRAY_OPACITY_90:    app_.set_opacity(0.90f); break;
        case TRAY_OPACITY_100:   app_.set_opacity(1.00f); break;
        case TRAY_OPEN_CONFIG:
            ShellExecuteW(nullptr, L"open", app_.config().path().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            break;
        case TRAY_EXIT:          app_.quit(); break;
        default: break;
    }
}

} // namespace dw
