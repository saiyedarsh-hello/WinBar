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
#include <d2d1.h>
#include <dwrite.h>
#include <dwmapi.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <tlhelp32.h>
#include <windowsx.h>
#include <wrl/client.h>

#include "setup_resource.h"

#include <algorithm>
#include <cmath>
#include <string>

using Microsoft::WRL::ComPtr;

namespace {

constexpr wchar_t kAppName[]       = L"winBar";
constexpr wchar_t kAppVersion[]    = L"1.0.0";
constexpr wchar_t kUninstallKey[]  = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\winBar";
constexpr wchar_t kRunKey[]        = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kSetupClass[]    = L"winBar.SetupWindow";

const D2D1_COLOR_F kBg        = D2D1::ColorF(0.032f, 0.035f, 0.048f, 1.0f);
const D2D1_COLOR_F kCard      = D2D1::ColorF(0.072f, 0.078f, 0.102f, 1.0f);
const D2D1_COLOR_F kCardEdge  = D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.10f);
const D2D1_COLOR_F kAccent    = D2D1::ColorF(0.28f, 0.62f, 1.00f, 1.0f);
const D2D1_COLOR_F kAccentHov = D2D1::ColorF(0.38f, 0.69f, 1.00f, 1.0f);
const D2D1_COLOR_F kGreen     = D2D1::ColorF(0.22f, 0.90f, 0.54f, 1.0f);
const D2D1_COLOR_F kRed       = D2D1::ColorF(1.00f, 0.36f, 0.30f, 1.0f);
const D2D1_COLOR_F kTextPri   = D2D1::ColorF(0.96f, 0.97f, 0.99f, 1.0f);
const D2D1_COLOR_F kTextMut   = D2D1::ColorF(0.66f, 0.69f, 0.77f, 0.95f);

std::wstring get_known_folder(REFKNOWNFOLDERID id) {
    PWSTR p = nullptr;
    std::wstring res;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p)) && p) {
        res = p;
        CoTaskMemFree(p);
    }
    return res;
}

std::wstring install_dir_path() {
    const std::wstring local = get_known_folder(FOLDERID_LocalAppData);
    return local.empty() ? L"" : (local + L"\\Programs\\winBar");
}

std::wstring start_menu_lnk_path() {
    const std::wstring progs = get_known_folder(FOLDERID_Programs);
    return progs.empty() ? L"" : (progs + L"\\winBar.lnk");
}

std::wstring desktop_lnk_path() {
    const std::wstring desk = get_known_folder(FOLDERID_Desktop);
    return desk.empty() ? L"" : (desk + L"\\winBar.lnk");
}

void ensure_dirs(const std::wstring& path) {
    SHCreateDirectoryExW(nullptr, path.c_str(), nullptr);
}

void stop_running_app() {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    const DWORD self_pid = GetCurrentProcessId();
    if (Process32FirstW(snap, &pe)) {
        do {
            if (pe.th32ProcessID != self_pid &&
                (_wcsicmp(pe.szExeFile, L"winBar.exe") == 0 || _wcsicmp(pe.szExeFile, L"DeskWidgets.exe") == 0)) {
                HANDLE h = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pe.th32ProcessID);
                if (h) {
                    TerminateProcess(h, 0);
                    WaitForSingleObject(h, 2500);
                    CloseHandle(h);
                }
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    Sleep(250);
}

bool create_shortcut(const std::wstring& lnk_path, const std::wstring& target_exe, const std::wstring& work_dir, const std::wstring& desc) {
    if (lnk_path.empty()) return false;
    ComPtr<IShellLinkW> link;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link)))) return false;
    link->SetPath(target_exe.c_str());
    link->SetWorkingDirectory(work_dir.c_str());
    link->SetDescription(desc.c_str());
    link->SetIconLocation(target_exe.c_str(), 0);

    ComPtr<IPersistFile> pf;
    if (FAILED(link.As(&pf))) return false;
    return SUCCEEDED(pf->Save(lnk_path.c_str(), TRUE));
}

bool extract_embedded_exe(const std::wstring& dest_path, DWORD& out_bytes) {
    out_bytes = 0;
    HMODULE mod = GetModuleHandleW(nullptr);
    HRSRC res = FindResourceW(mod, MAKEINTRESOURCEW(IDR_APP_EXE), RT_RCDATA);
    if (!res) return false;
    const DWORD sz = SizeofResource(mod, res);
    HGLOBAL hdata = LoadResource(mod, res);
    if (!hdata || sz == 0) return false;
    const void* ptr = LockResource(hdata);
    if (!ptr) return false;

    HANDLE hf = CreateFileW(dest_path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hf == INVALID_HANDLE_VALUE) return false;

    DWORD written = 0;
    const BOOL ok = WriteFile(hf, ptr, sz, &written, nullptr);
    CloseHandle(hf);
    if (!ok || written != sz) return false;
    out_bytes = sz;
    return true;
}

void set_autostart(const std::wstring& exe_path, bool enable) {
    HKEY hkey = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRunKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &hkey, nullptr) != ERROR_SUCCESS) {
        return;
    }
    if (enable) {
        const std::wstring cmd = L"\"" + exe_path + L"\"";
        RegSetValueExW(hkey, kAppName, 0, REG_SZ, reinterpret_cast<const BYTE*>(cmd.c_str()), static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t)));
    } else {
        RegDeleteValueW(hkey, kAppName);
    }
    RegCloseKey(hkey);
}

void write_uninstall_entry(const std::wstring& dir, const std::wstring& exe_path, const std::wstring& uninst_path, DWORD app_bytes) {
    HKEY hkey = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kUninstallKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &hkey, nullptr) != ERROR_SUCCESS) {
        return;
    }
    auto set_str = [&](const wchar_t* name, const std::wstring& val) {
        RegSetValueExW(hkey, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(val.c_str()), static_cast<DWORD>((val.size() + 1) * sizeof(wchar_t)));
    };
    const std::wstring uninst_cmd = L"\"" + uninst_path + L"\" --uninstall";
    const DWORD size_kb = std::max<DWORD>(1, app_bytes / 1024);
    const DWORD one = 1;

    set_str(L"DisplayName", kAppName);
    set_str(L"DisplayVersion", kAppVersion);
    set_str(L"Publisher", L"winBar");
    set_str(L"InstallLocation", dir);
    set_str(L"DisplayIcon", exe_path + L",0");
    set_str(L"UninstallString", uninst_cmd);
    RegSetValueExW(hkey, L"EstimatedSize", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&size_kb), sizeof(size_kb));
    RegSetValueExW(hkey, L"NoModify", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&one), sizeof(one));
    RegSetValueExW(hkey, L"NoRepair", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&one), sizeof(one));
    RegCloseKey(hkey);
}

bool perform_install(bool desktop_shortcut, bool autostart, bool launch_after, std::wstring& out_error) {
    const std::wstring dir = install_dir_path();
    if (dir.empty()) {
        out_error = L"Could not locate %LOCALAPPDATA%.";
        return false;
    }
    stop_running_app();
    ensure_dirs(dir);

    const std::wstring exe_path = dir + L"\\winBar.exe";
    DWORD app_bytes = 0;
    if (!extract_embedded_exe(exe_path, app_bytes)) {
        out_error = L"Failed to write winBar.exe. Close any running instance and retry.";
        return false;
    }

    // Copy this installer as Uninstall.exe for Windows Settings > Installed Apps.
    wchar_t self_path[MAX_PATH]{};
    GetModuleFileNameW(nullptr, self_path, MAX_PATH);
    const std::wstring uninst_path = dir + L"\\Uninstall.exe";
    if (_wcsicmp(self_path, uninst_path.c_str()) != 0) {
        CopyFileW(self_path, uninst_path.c_str(), FALSE);
    }

    create_shortcut(start_menu_lnk_path(), exe_path, dir, L"Minimal native desktop top bar");
    if (desktop_shortcut) {
        create_shortcut(desktop_lnk_path(), exe_path, dir, L"Minimal native desktop top bar");
    } else {
        DeleteFileW(desktop_lnk_path().c_str());
    }

    set_autostart(exe_path, autostart);
    write_uninstall_entry(dir, exe_path, uninst_path, app_bytes);

    if (launch_after) {
        ShellExecuteW(nullptr, L"open", exe_path.c_str(), nullptr, dir.c_str(), SW_SHOWNORMAL);
    }
    return true;
}

void perform_uninstall(bool silent) {
    if (!silent) {
        const int r = MessageBoxW(
            nullptr,
            L"Remove winBar from this PC?\n(Your saved settings and tasks will be kept.)",
            L"Uninstall winBar",
            MB_YESNO | MB_ICONQUESTION);
        if (r != IDYES) return;
    }

    stop_running_app();
    set_autostart(L"", false);
    DeleteFileW(start_menu_lnk_path().c_str());
    DeleteFileW(desktop_lnk_path().c_str());
    RegDeleteKeyW(HKEY_CURRENT_USER, kUninstallKey);

    const std::wstring dir = install_dir_path();
    if (!dir.empty()) {
        const std::wstring exe_path = dir + L"\\winBar.exe";
        DeleteFileW(exe_path.c_str());

        // Defer removal of Uninstall.exe & folder until this process exits.
        const std::wstring cmd = L"/c ping 127.0.0.1 -n 2 >nul & rmdir /s /q \"" + dir + L"\"";
        ShellExecuteW(nullptr, L"open", L"cmd.exe", cmd.c_str(), nullptr, SW_HIDE);
    }

    if (!silent) {
        MessageBoxW(nullptr, L"winBar has been uninstalled.", L"Uninstall winBar", MB_OK | MB_ICONINFORMATION);
    }
}

bool pt_in(float x, float y, const D2D1_RECT_F& r) {
    return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}

class SetupWindow {
public:
    bool create() {
        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory), reinterpret_cast<void**>(d2d_.GetAddressOf())))) return false;
        if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), &dwrite_))) return false;

        dwrite_->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 19.0f, L"en-us", &title_fmt_);
        dwrite_->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_REGULAR, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 12.2f, L"en-us", &body_fmt_);
        dwrite_->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 12.5f, L"en-us", &btn_fmt_);
        dwrite_->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_REGULAR, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 10.8f, L"en-us", &small_fmt_);
        if (btn_fmt_) {
            btn_fmt_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            btn_fmt_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        }
        if (body_fmt_) body_fmt_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        if (small_fmt_) small_fmt_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);

        HICON big_ico = static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_SETUP_ICON), IMAGE_ICON, 48, 48, LR_DEFAULTCOLOR));
        HICON sm_ico  = static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_SETUP_ICON), IMAGE_ICON, 16, 16, LR_DEFAULTCOLOR));
        icon_ = big_ico;

        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = &SetupWindow::wnd_proc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hIcon = big_ico;
        wc.hIconSm = sm_ico;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kSetupClass;
        RegisterClassExW(&wc);

        const UINT dpi = GetDpiForSystem();
        scale_ = static_cast<float>(dpi > 0 ? dpi : 96) / 96.0f;
        const int cw = static_cast<int>(std::lround(log_w_ * scale_));
        const int ch = static_cast<int>(std::lround(log_h_ * scale_));

        RECT wr{ 0, 0, cw, ch };
        const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
        AdjustWindowRectExForDpi(&wr, style, FALSE, 0, dpi > 0 ? dpi : 96);
        const int ww = wr.right - wr.left;
        const int wh = wr.bottom - wr.top;
        const int sx = (GetSystemMetrics(SM_CXSCREEN) - ww) / 2;
        const int sy = (GetSystemMetrics(SM_CYSCREEN) - wh) / 2;

        hwnd_ = CreateWindowExW(0, kSetupClass, L"winBar Setup", style, sx, sy, ww, wh, nullptr, nullptr, GetModuleHandleW(nullptr), this);
        if (!hwnd_) return false;

        // Dark Windows 11 title bar matching the obsidian card.
        const BOOL dark = TRUE;
        DwmSetWindowAttribute(hwnd_, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));

        install_path_ = install_dir_path();
        layout_rects();
        ShowWindow(hwnd_, SW_SHOW);
        UpdateWindow(hwnd_);
        return true;
    }

    int run() {
        MSG msg{};
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (icon_) DestroyIcon(icon_);
        return 0;
    }

private:
    void layout_rects() {
        chk_desktop_   = D2D1::RectF(34.0f, 126.0f, log_w_ - 34.0f, 156.0f);
        chk_autostart_ = D2D1::RectF(34.0f, 160.0f, log_w_ - 34.0f, 190.0f);
        chk_launch_    = D2D1::RectF(34.0f, 194.0f, log_w_ - 34.0f, 224.0f);

        btn_cancel_  = D2D1::RectF(log_w_ - 270.0f, log_h_ - 62.0f, log_w_ - 178.0f, log_h_ - 24.0f);
        btn_primary_ = D2D1::RectF(log_w_ - 166.0f, log_h_ - 62.0f, log_w_ - 26.0f,  log_h_ - 24.0f);
    }

    void ensure_rt() {
        if (rt_) return;
        RECT rc{};
        GetClientRect(hwnd_, &rc);
        D2D1_RENDER_TARGET_PROPERTIES rtp = D2D1::RenderTargetProperties();
        rtp.dpiX = 96.0f * scale_;
        rtp.dpiY = 96.0f * scale_;
        const D2D1_HWND_RENDER_TARGET_PROPERTIES hp = D2D1::HwndRenderTargetProperties(
            hwnd_, D2D1::SizeU(static_cast<UINT>(rc.right - rc.left), static_cast<UINT>(rc.bottom - rc.top)));
        d2d_->CreateHwndRenderTarget(rtp, hp, &rt_);
        if (rt_) {
            rt_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
            rt_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        }
    }

    void draw_checkbox(ID2D1RenderTarget* rt, const D2D1_RECT_F& r, const wchar_t* label, bool checked, int id) {
        ComPtr<ID2D1SolidColorBrush> fill_b, edge_b, txt_b, white_b;
        rt->CreateSolidColorBrush(checked ? kAccent : D2D1::ColorF(1, 1, 1, 0.06f), &fill_b);
        rt->CreateSolidColorBrush(checked ? kAccent : D2D1::ColorF(1, 1, 1, hover_id_ == id ? 0.36f : 0.20f), &edge_b);
        rt->CreateSolidColorBrush(kTextPri, &txt_b);
        rt->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &white_b);

        if (hover_id_ == id) {
            ComPtr<ID2D1SolidColorBrush> hb;
            rt->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 0.055f), &hb);
            rt->FillRoundedRectangle(D2D1::RoundedRect(r, 7.0f, 7.0f), hb.Get());
        }

        const float cy = (r.top + r.bottom) * 0.5f;
        const D2D1_ROUNDED_RECT cb = D2D1::RoundedRect(D2D1::RectF(r.left + 8.0f, cy - 8.5f, r.left + 25.0f, cy + 8.5f), 4.5f, 4.5f);
        rt->FillRoundedRectangle(cb, fill_b.Get());
        rt->DrawRoundedRectangle(cb, edge_b.Get(), 1.2f);
        if (checked) {
            rt->DrawLine(D2D1::Point2F(r.left + 12.2f, cy + 0.3f), D2D1::Point2F(r.left + 15.2f, cy + 3.4f), white_b.Get(), 1.9f);
            rt->DrawLine(D2D1::Point2F(r.left + 15.2f, cy + 3.4f), D2D1::Point2F(r.left + 21.0f, cy - 3.3f), white_b.Get(), 1.9f);
        }
        rt->DrawText(label, static_cast<UINT32>(wcslen(label)), body_fmt_.Get(), D2D1::RectF(r.left + 35.0f, r.top, r.right - 6.0f, r.bottom), txt_b.Get());
    }

    void draw_app_badge(ID2D1RenderTarget* rt, float x, float y, float s) {
        ComPtr<ID2D1SolidColorBrush> sq_b, rim_b, bar_b;
        rt->CreateSolidColorBrush(D2D1::ColorF(0.055f, 0.058f, 0.072f, 1.0f), &sq_b);
        rt->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.16f), &rim_b);
        rt->CreateSolidColorBrush(D2D1::ColorF(0.96f, 0.97f, 1.0f, 1.0f), &bar_b);

        const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(D2D1::RectF(x, y, x + s, y + s), s * 0.24f, s * 0.24f);
        rt->FillRoundedRectangle(rr, sq_b.Get());
        rt->DrawRoundedRectangle(rr, rim_b.Get(), 1.1f);
        // Single minimal white horizontal bar near top = winBar
        const float bw = s * 0.62f;
        const float bh = s * 0.135f;
        const float bx = x + (s - bw) * 0.5f;
        const float by = y + s * 0.24f;
        rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(bx, by, bx + bw, by + bh), bh * 0.5f, bh * 0.5f), bar_b.Get());
    }

    void paint() {
        ensure_rt();
        if (!rt_) return;
        rt_->BeginDraw();
        rt_->Clear(kBg);

        ComPtr<ID2D1SolidColorBrush> card_b, edge_b, pri_b, mut_b, acc_b, acc_h_b, white_b, ok_b, err_b, ghost_b;
        rt_->CreateSolidColorBrush(kCard, &card_b);
        rt_->CreateSolidColorBrush(kCardEdge, &edge_b);
        rt_->CreateSolidColorBrush(kTextPri, &pri_b);
        rt_->CreateSolidColorBrush(kTextMut, &mut_b);
        rt_->CreateSolidColorBrush(kAccent, &acc_b);
        rt_->CreateSolidColorBrush(kAccentHov, &acc_h_b);
        rt_->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &white_b);
        rt_->CreateSolidColorBrush(kGreen, &ok_b);
        rt_->CreateSolidColorBrush(kRed, &err_b);
        rt_->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, hover_id_ == 11 ? 0.12f : 0.06f), &ghost_b);

        // Header badge + title
        draw_app_badge(rt_.Get(), 26.0f, 24.0f, 48.0f);
        rt_->DrawText(L"winBar", 6, title_fmt_.Get(), D2D1::RectF(88.0f, 24.0f, log_w_ - 26.0f, 52.0f), pri_b.Get());
        const wchar_t* sub = installed_
            ? L"Installed cleanly on this desktop."
            : L"Native top bar for Windows 10 & 11 • v1.0.0";
        rt_->DrawText(sub, static_cast<UINT32>(wcslen(sub)), body_fmt_.Get(), D2D1::RectF(88.0f, 50.0f, log_w_ - 26.0f, 72.0f), installed_ ? ok_b.Get() : mut_b.Get());

        // Options card
        const D2D1_ROUNDED_RECT card_rr = D2D1::RoundedRect(D2D1::RectF(24.0f, 94.0f, log_w_ - 24.0f, 242.0f), 14.0f, 14.0f);
        rt_->FillRoundedRectangle(card_rr, card_b.Get());
        rt_->DrawRoundedRectangle(card_rr, edge_b.Get(), 1.0f);

        const wchar_t* hdr = installed_ ? L"INSTALLED TO" : L"INSTALL OPTIONS";
        rt_->DrawText(hdr, static_cast<UINT32>(wcslen(hdr)), small_fmt_.Get(), D2D1::RectF(38.0f, 102.0f, log_w_ - 38.0f, 122.0f), mut_b.Get());

        if (!installed_) {
            draw_checkbox(rt_.Get(), chk_desktop_,   L"Create a Desktop shortcut",         opt_desktop_,   1);
            draw_checkbox(rt_.Get(), chk_autostart_, L"Start automatically with Windows",  opt_autostart_, 2);
            draw_checkbox(rt_.Get(), chk_launch_,    L"Launch winBar after install",  opt_launch_,    3);
        } else {
            rt_->DrawText(install_path_.c_str(), static_cast<UINT32>(install_path_.size()), body_fmt_.Get(),
                D2D1::RectF(38.0f, 130.0f, log_w_ - 38.0f, 162.0f), pri_b.Get());
            const wchar_t* note = L"Start Menu shortcut added. Uninstall anytime from Windows Settings > Installed Apps.";
            rt_->DrawText(note, static_cast<UINT32>(wcslen(note)), small_fmt_.Get(),
                D2D1::RectF(38.0f, 168.0f, log_w_ - 38.0f, 214.0f), mut_b.Get());
        }

        // Status / install path line above buttons
        if (!error_msg_.empty()) {
            rt_->DrawText(error_msg_.c_str(), static_cast<UINT32>(error_msg_.size()), small_fmt_.Get(),
                D2D1::RectF(26.0f, 250.0f, log_w_ - 26.0f, 272.0f), err_b.Get());
        } else if (!installed_) {
            const std::wstring dest_txt = L"No admin required  •  " + install_path_;
            rt_->DrawText(dest_txt.c_str(), static_cast<UINT32>(dest_txt.size()), small_fmt_.Get(),
                D2D1::RectF(26.0f, 250.0f, log_w_ - 26.0f, 272.0f), mut_b.Get());
        }

        // Footer buttons
        if (!installed_) {
            rt_->FillRoundedRectangle(D2D1::RoundedRect(btn_cancel_, 10.0f, 10.0f), ghost_b.Get());
            rt_->DrawRoundedRectangle(D2D1::RoundedRect(btn_cancel_, 10.0f, 10.0f), edge_b.Get(), 1.0f);
            rt_->DrawText(L"Cancel", 6, btn_fmt_.Get(), btn_cancel_, pri_b.Get());
        }
        const wchar_t* plabel = installed_ ? L"Done" : L"Install";
        rt_->FillRoundedRectangle(D2D1::RoundedRect(btn_primary_, 10.0f, 10.0f), hover_id_ == 10 ? acc_h_b.Get() : acc_b.Get());
        rt_->DrawText(plabel, static_cast<UINT32>(wcslen(plabel)), btn_fmt_.Get(), btn_primary_, white_b.Get());

        if (rt_->EndDraw() == D2DERR_RECREATE_TARGET) {
            rt_.Reset();
        }
    }

    int hit_test(float x, float y) const {
        if (!installed_) {
            if (pt_in(x, y, chk_desktop_)) return 1;
            if (pt_in(x, y, chk_autostart_)) return 2;
            if (pt_in(x, y, chk_launch_)) return 3;
            if (pt_in(x, y, btn_cancel_)) return 11;
        }
        if (pt_in(x, y, btn_primary_)) return 10;
        return 0;
    }

    LRESULT handle_msg(UINT msg, WPARAM wparam, LPARAM lparam) {
        switch (msg) {
            case WM_PAINT: {
                PAINTSTRUCT ps{};
                BeginPaint(hwnd_, &ps);
                paint();
                EndPaint(hwnd_, &ps);
                return 0;
            }
            case WM_MOUSEMOVE: {
                const float x = static_cast<float>(GET_X_LPARAM(lparam)) / scale_;
                const float y = static_cast<float>(GET_Y_LPARAM(lparam)) / scale_;
                const int h = hit_test(x, y);
                if (h != hover_id_) {
                    hover_id_ = h;
                    InvalidateRect(hwnd_, nullptr, FALSE);
                }
                return 0;
            }
            case WM_SETCURSOR:
                if (LOWORD(lparam) == HTCLIENT) {
                    SetCursor(LoadCursorW(nullptr, hover_id_ != 0 ? IDC_HAND : IDC_ARROW));
                    return TRUE;
                }
                break;
            case WM_LBUTTONUP: {
                const float x = static_cast<float>(GET_X_LPARAM(lparam)) / scale_;
                const float y = static_cast<float>(GET_Y_LPARAM(lparam)) / scale_;
                const int h = hit_test(x, y);
                if (h == 1) opt_desktop_ = !opt_desktop_;
                else if (h == 2) opt_autostart_ = !opt_autostart_;
                else if (h == 3) opt_launch_ = !opt_launch_;
                else if (h == 11) PostQuitMessage(0);
                else if (h == 10) {
                    if (installed_) {
                        PostQuitMessage(0);
                    } else {
                        error_msg_.clear();
                        if (perform_install(opt_desktop_, opt_autostart_, opt_launch_, error_msg_)) {
                            installed_ = true;
                        }
                    }
                }
                InvalidateRect(hwnd_, nullptr, FALSE);
                return 0;
            }
            case WM_DESTROY:
                PostQuitMessage(0);
                return 0;
            default:
                break;
        }
        return DefWindowProcW(hwnd_, msg, wparam, lparam);
    }

    static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
        SetupWindow* self = nullptr;
        if (msg == WM_NCCREATE) {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lparam);
            self = reinterpret_cast<SetupWindow*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
            self->hwnd_ = hwnd;
        } else {
            self = reinterpret_cast<SetupWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        }
        return self ? self->handle_msg(msg, wparam, lparam) : DefWindowProcW(hwnd, msg, wparam, lparam);
    }

    HWND hwnd_ = nullptr;
    HICON icon_ = nullptr;
    float scale_ = 1.0f;
    float log_w_ = 460.0f;
    float log_h_ = 344.0f;
    bool opt_desktop_ = true;
    bool opt_autostart_ = true;
    bool opt_launch_ = true;
    bool installed_ = false;
    int hover_id_ = 0;
    std::wstring install_path_;
    std::wstring error_msg_;
    D2D1_RECT_F chk_desktop_{};
    D2D1_RECT_F chk_autostart_{};
    D2D1_RECT_F chk_launch_{};
    D2D1_RECT_F btn_cancel_{};
    D2D1_RECT_F btn_primary_{};
    ComPtr<ID2D1Factory> d2d_;
    ComPtr<IDWriteFactory> dwrite_;
    ComPtr<ID2D1HwndRenderTarget> rt_;
    ComPtr<IDWriteTextFormat> title_fmt_;
    ComPtr<IDWriteTextFormat> body_fmt_;
    ComPtr<IDWriteTextFormat> btn_fmt_;
    ComPtr<IDWriteTextFormat> small_fmt_;
};

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR cmdline, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    const std::wstring args = cmdline ? cmdline : L"";
    const bool silent = args.find(L"--silent") != std::wstring::npos;
    if (args.find(L"--uninstall") != std::wstring::npos) {
        perform_uninstall(silent);
        CoUninitialize();
        return 0;
    }

    if (silent) {
        std::wstring err;
        const bool ok = perform_install(true, true, false, err);
        CoUninitialize();
        return ok ? 0 : 1;
    }

    SetupWindow win;
    int rc = 1;
    if (win.create()) {
        rc = win.run();
    }
    CoUninitialize();
    return rc;
}
