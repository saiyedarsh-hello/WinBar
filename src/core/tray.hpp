#pragma once

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include <shellapi.h>

namespace dw {

class App;

class TrayIcon {
public:
    static constexpr UINT kTrayCallbackMsg = WM_APP + 1;

    explicit TrayIcon(App& app);
    ~TrayIcon();

    bool create(HWND message_hwnd);
    void destroy();
    void handle_callback(LPARAM lparam);

private:
    void show_menu();
    HICON create_app_icon() const;

    App& app_;
    HWND hwnd_ = nullptr;
    HICON icon_ = nullptr;
    bool added_ = false;
    NOTIFYICONDATAW nid_{};
};

} // namespace dw
