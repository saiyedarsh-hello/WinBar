#include "core/top_bar.hpp"
#include "core/app.hpp"
#include "core/popup_menu.hpp"
#include "widgets/clock_widget.hpp"
#include "widgets/sysstats_widget.hpp"
#include "widgets/media_widget.hpp"
#include "widgets/calendar_widget.hpp"

#include <dwmapi.h>
#include <shellapi.h>
#include <mmsystem.h>
#include <wincodec.h>
#include <windowsx.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <string>
#include <utility>

namespace dw {

namespace {

constexpr wchar_t kTopBarClass[] = L"DeskWidgets.TopBar";
constexpr wchar_t kPopoverClass[] = L"DeskWidgets.NotchDrawer";

constexpr UINT_PTR kBarTimerId = 10;
constexpr UINT_PTR kNotchTimerId = 11;
constexpr UINT_PTR kBarAnimTimerId = 12;
constexpr UINT kMediaChangedMsg = WM_APP + 25;
constexpr UINT kWeatherUpdatedMsg = WM_APP + 26;

constexpr float kMaxNotchLogicalW = 516.0f;
constexpr float kMaxNotchLogicalH = 312.0f;
constexpr float kEarRadius = 13.0f;
constexpr float kBotRadius = 26.0f;
constexpr float kPi = 3.14159265359f;

const D2D1_COLOR_F kIosRed = D2D1::ColorF(1.00f, 0.27f, 0.23f, 1.0f);

// Shared monolithic pitch-black OLED color used identically by BOTH the bar and notch drawer.
const D2D1_COLOR_F kUnifiedBarColor = D2D1::ColorF(0.020f, 0.021f, 0.027f, 1.0f);
const D2D1_COLOR_F kUnifiedEdgeColor = D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.085f);

enum BarMenuCmd : UINT {
    BM_RESERVE_SPACE   = 4002,
    BM_PAUSE_FS        = 4003,
    BM_AUTOSTART       = 4004,
    BM_SHOW_MEDIA      = 4005,
    BM_SHOW_WEATHER    = 4006,
    BM_SHOW_STATS      = 4007,
    BM_SHOW_VOLUME     = 4008,
    BM_SHOW_BATTERY    = 4009,
    BM_OPACITY_75      = 4010,
    BM_OPACITY_90      = 4011,
    BM_OPACITY_100     = 4012,
    BM_ACCENT_BASE     = 4020, // 4020..4024
    BM_OPEN_CONFIG     = 4030,
    BM_EXIT            = 4099,
};

bool is_shell_or_desktop_hwnd(HWND hwnd) {
    if (!hwnd) return true;
    std::array<wchar_t, 128> cls{};
    const int len = GetClassNameW(hwnd, cls.data(), static_cast<int>(cls.size()));
    if (len <= 0) return false;
    const std::wstring name(cls.data(), static_cast<size_t>(len));
    return name == L"Progman" ||
           name == L"WorkerW" ||
           name == L"SHELLDLL_DefView" ||
           name == L"Shell_TrayWnd" ||
           name == L"Shell_SecondaryTrayWnd" ||
           name == L"NotifyIconOverflowWindow" ||
           name == L"TopLevelWindowForOverflowXamlIsland" ||
           name == L"#32768";
}

std::wstring get_window_process_name_lower(HWND hwnd) {
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == 0) return {};
    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!proc) return {};
    std::array<wchar_t, MAX_PATH> path{};
    DWORD len = static_cast<DWORD>(path.size());
    std::wstring name;
    if (QueryFullProcessImageNameW(proc, 0, path.data(), &len) && len > 0) {
        std::wstring full(path.data(), len);
        const size_t slash = full.find_last_of(L"\\/");
        name = (slash != std::wstring::npos) ? full.substr(slash + 1) : full;
        CharLowerW(name.data());
    }
    CloseHandle(proc);
    return name;
}

bool is_snipping_or_system_overlay(HWND hwnd, HWND bar_hwnd, HWND pop_hwnd) {
    if (!hwnd || hwnd == bar_hwnd || hwnd == pop_hwnd) return false;
    if (!IsWindowVisible(hwnd) || IsIconic(hwnd)) return false;

    std::array<wchar_t, 128> cls{};
    const int len = GetClassNameW(hwnd, cls.data(), static_cast<int>(cls.size()));
    const std::wstring class_name = (len > 0) ? std::wstring(cls.data(), static_cast<size_t>(len)) : std::wstring{};

    if (class_name == L"Microsoft-Windows-SnipperToolbar" ||
        class_name == L"Microsoft-Windows-SnipperEditor" ||
        class_name == L"ScreenClippingHost" ||
        class_name == L"XamlExplorerHostIslandWindow" ||
        class_name == L"MultitaskingViewFrame") {
        return true;
    }

    const std::wstring exe = get_window_process_name_lower(hwnd);
    if (exe == L"snippingtool.exe" ||
        exe == L"screenclippinghost.exe" ||
        exe == L"shellexperiencehost.exe" ||
        exe == L"startmenuexperiencehost.exe" ||
        exe == L"searchhost.exe" ||
        exe == L"textinputhost.exe") {
        return true;
    }

    return false;
}

// Detects ANY real fullscreen app on the bar's monitor (D3D games, F11, YouTube/Netflix/VLC fullscreen,
// borderless fullscreen) while NEVER triggering on Win+D / desktop shell or Snipping Tool.
bool is_any_app_fullscreen_on_monitor(HWND bar_hwnd, HWND pop_hwnd) {
    const HWND fg = GetForegroundWindow();
    if (!fg || fg == bar_hwnd || fg == pop_hwnd || is_shell_or_desktop_hwnd(fg)) return false;
    if (is_snipping_or_system_overlay(fg, bar_hwnd, pop_hwnd)) return false;

    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    if (pid == GetCurrentProcessId()) return false;

    // First check Windows' official D3D fullscreen / presentation state.
    QUERY_USER_NOTIFICATION_STATE state = QUNS_ACCEPTS_NOTIFICATIONS;
    if (SUCCEEDED(SHQueryUserNotificationState(&state))) {
        if (state == QUNS_RUNNING_D3D_FULL_SCREEN || state == QUNS_PRESENTATION_MODE) {
            return true;
        }
    }

    if (!IsWindowVisible(fg) || IsIconic(fg)) return false;

    // Must be on the same monitor as our top bar.
    HMONITOR bar_mon = MonitorFromWindow(bar_hwnd, MONITOR_DEFAULTTOPRIMARY);
    HMONITOR fg_mon = MonitorFromWindow(fg, MONITOR_DEFAULTTONEAREST);
    if (fg_mon != bar_mon) return false;

    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(bar_mon, &mi)) return false;

    RECT r{};
    if (FAILED(DwmGetWindowAttribute(fg, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof(r)))) {
        if (!GetWindowRect(fg, &r)) return false;
    }

    // A normal maximized window stops at rcWork.top (below the bar).
    // A true fullscreen app (F11, video player, borderless game) covers the FULL rcMonitor rect.
    const bool covers_full_monitor =
        r.left <= mi.rcMonitor.left + 1 &&
        r.top <= mi.rcMonitor.top + 1 &&
        r.right >= mi.rcMonitor.right - 1 &&
        r.bottom >= mi.rcMonitor.bottom - 1;
    return covers_full_monitor;
}

bool is_real_fullscreen_game_or_video() {
    const HWND fg = GetForegroundWindow();
    if (!fg || is_shell_or_desktop_hwnd(fg)) return false;

    QUERY_USER_NOTIFICATION_STATE state = QUNS_ACCEPTS_NOTIFICATIONS;
    if (SUCCEEDED(SHQueryUserNotificationState(&state))) {
        return state == QUNS_RUNNING_D3D_FULL_SCREEN || state == QUNS_PRESENTATION_MODE;
    }
    return false;
}

bool pt_in_rect(float x, float y, const D2D1_RECT_F& r) {
    return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}

float ease_out_expo(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return (t >= 0.999f) ? 1.0f : (1.0f - std::pow(2.0f, -9.0f * t));
}

float ease_in_cubic(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return t * t * t;
}

std::wstring format_bar_date() {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    std::array<wchar_t, 32> date_buf{};
    GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, 0, &st, L"ddd d MMM", date_buf.data(), static_cast<int>(date_buf.size()), nullptr);
    return date_buf.data();
}

std::wstring format_bar_time(bool use_24h) {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    int h = st.wHour;
    const bool pm = h >= 12;
    if (!use_24h) {
        h %= 12;
        if (h == 0) h = 12;
    }

    std::array<wchar_t, 24> out{};
    if (use_24h) {
        swprintf_s(out.data(), out.size(), L"%02d:%02d", h, st.wMinute);
    } else {
        const wchar_t* ap = pm ? L"PM" : L"AM";
        swprintf_s(out.data(), out.size(), L"%d:%02d %s", h, st.wMinute, ap);
    }
    return out.data();
}

std::wstring format_sec_mmss(double seconds) {
    if (seconds < 0.0) seconds = 0.0;
    const uint64_t total = static_cast<uint64_t>(seconds);
    const uint64_t m = total / 60;
    const uint64_t s = total % 60;
    std::array<wchar_t, 24> buf{};
    swprintf_s(buf.data(), buf.size(), L"%llu:%02llu", static_cast<unsigned long long>(m), static_cast<unsigned long long>(s));
    return buf.data();
}

std::wstring format_rate(double bps) {
    std::array<wchar_t, 32> buf{};
    if (bps >= 1024.0 * 1024.0 * 1024.0) {
        swprintf_s(buf.data(), buf.size(), L"%.1f GB/s", bps / (1024.0 * 1024.0 * 1024.0));
    } else if (bps >= 1024.0 * 1024.0) {
        swprintf_s(buf.data(), buf.size(), L"%.1f MB/s", bps / (1024.0 * 1024.0));
    } else if (bps >= 1024.0) {
        swprintf_s(buf.data(), buf.size(), L"%.0f KB/s", bps / 1024.0);
    } else {
        swprintf_s(buf.data(), buf.size(), L"%.0f B/s", std::max(0.0, bps));
    }
    return buf.data();
}

D2D1_COLOR_F extract_ambient(IWICImagingFactory* wic, IWICBitmapSource* source) {
    D2D1_COLOR_F fallback = D2D1::ColorF(1.00f, 0.31f, 0.10f, 1.0f);
    if (!wic || !source) return fallback;
    ComPtr<IWICBitmapScaler> scaler;
    if (FAILED(wic->CreateBitmapScaler(&scaler))) return fallback;
    if (FAILED(scaler->Initialize(source, 16, 16, WICBitmapInterpolationModeLinear))) return fallback;
    std::array<uint8_t, 16 * 16 * 4> px{};
    if (FAILED(scaler->CopyPixels(nullptr, 16 * 4, static_cast<UINT>(px.size()), px.data()))) return fallback;

    double sr = 0, sg = 0, sb = 0, sw = 0;
    for (size_t i = 0; i < 256; ++i) {
        const float b = px[i * 4 + 0] / 255.0f;
        const float g = px[i * 4 + 1] / 255.0f;
        const float r = px[i * 4 + 2] / 255.0f;
        const float mx = std::max({ r, g, b });
        const float mn = std::min({ r, g, b });
        const float sat = mx > 0.01f ? (mx - mn) / mx : 0.0f;
        const double w = 0.08 + sat * sat * 2.2;
        sr += r * w;
        sg += g * w;
        sb += b * w;
        sw += w;
    }
    if (sw <= 0.001) return fallback;
    float ar = static_cast<float>(sr / sw);
    float ag = static_cast<float>(sg / sw);
    float ab = static_cast<float>(sb / sw);
    const float peak = std::max({ ar, ag, ab });
    if (peak > 0.02f && peak < 0.72f) {
        const float lift = 0.72f / peak;
        ar = std::min(1.0f, ar * lift);
        ag = std::min(1.0f, ag * lift);
        ab = std::min(1.0f, ab * lift);
    }
    return D2D1::ColorF(ar, ag, ab, 1.0f);
}

// Crisp SF-Symbols-inspired monochrome vector calendar icon (fits the sleek macOS obsidian bar).
void draw_minimal_calendar_icon(ID2D1RenderTarget* rt, D2D1_POINT_2F c, ID2D1Brush* stroke, ID2D1Brush* accent_fill) {
    const float hw = 6.5f;
    const float hh = 5.8f;
    const D2D1_ROUNDED_RECT frame = D2D1::RoundedRect(
        D2D1::RectF(c.x - hw, c.y - hh + 0.8f, c.x + hw, c.y + hh + 0.8f), 2.8f, 2.8f);
    rt->DrawRoundedRectangle(frame, stroke, 1.35f);
    // Two tiny top binding ticks.
    rt->DrawLine(D2D1::Point2F(c.x - 3.0f, c.y - hh - 0.8f), D2D1::Point2F(c.x - 3.0f, c.y - hh + 1.8f), stroke, 1.35f);
    rt->DrawLine(D2D1::Point2F(c.x + 3.0f, c.y - hh - 0.8f), D2D1::Point2F(c.x + 3.0f, c.y - hh + 1.8f), stroke, 1.35f);
    // Subtle header rule.
    rt->DrawLine(D2D1::Point2F(c.x - hw + 0.8f, c.y - 1.6f), D2D1::Point2F(c.x + hw - 0.8f, c.y - 1.6f), stroke, 1.1f);
    // Clean minimal date grid dots inside.
    rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(c.x - 2.7f, c.y + 1.6f), 1.0f, 1.0f), stroke);
    rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(c.x + 0.0f, c.y + 1.6f), 1.0f, 1.0f), stroke);
    rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(c.x + 2.7f, c.y + 1.6f), 1.0f, 1.0f), accent_fill);
    rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(c.x - 2.7f, c.y + 4.0f), 1.0f, 1.0f), stroke);
    rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(c.x + 0.0f, c.y + 4.0f), 1.0f, 1.0f), stroke);
}

void draw_chevron_left(ID2D1RenderTarget* rt, D2D1_POINT_2F c, ID2D1Brush* brush) {
    rt->DrawLine(D2D1::Point2F(c.x + 1.8f, c.y - 3.6f), D2D1::Point2F(c.x - 1.8f, c.y), brush, 1.5f);
    rt->DrawLine(D2D1::Point2F(c.x - 1.8f, c.y), D2D1::Point2F(c.x + 1.8f, c.y + 3.6f), brush, 1.5f);
}

void draw_chevron_right(ID2D1RenderTarget* rt, D2D1_POINT_2F c, ID2D1Brush* brush) {
    rt->DrawLine(D2D1::Point2F(c.x - 1.8f, c.y - 3.6f), D2D1::Point2F(c.x + 1.8f, c.y), brush, 1.5f);
    rt->DrawLine(D2D1::Point2F(c.x + 1.8f, c.y), D2D1::Point2F(c.x - 1.8f, c.y + 3.6f), brush, 1.5f);
}

// Clean vector speaker icon with dynamic wave arcs or mute slash.
void draw_speaker_icon(ID2D1RenderTarget* rt, ID2D1Factory* factory, D2D1_POINT_2F c, float vol, bool muted, float alpha, bool small_size = true) {
    const float s = small_size ? 1.0f : 1.25f;
    ComPtr<ID2D1SolidColorBrush> pri, mut;
    rt->CreateSolidColorBrush(D2D1::ColorF(0.97f, 0.97f, 0.99f, (muted ? 0.55f : 0.96f) * alpha), &pri);
    rt->CreateSolidColorBrush(D2D1::ColorF(1.00f, 0.34f, 0.28f, alpha), &mut);
    if (!pri || !factory) return;

    ComPtr<ID2D1PathGeometry> cone;
    if (SUCCEEDED(factory->CreatePathGeometry(&cone))) {
        ComPtr<ID2D1GeometrySink> sink;
        if (SUCCEEDED(cone->Open(&sink))) {
            sink->BeginFigure(D2D1::Point2F(c.x - 5.8f * s, c.y - 2.1f * s), D2D1_FIGURE_BEGIN_FILLED);
            sink->AddLine(D2D1::Point2F(c.x - 3.3f * s, c.y - 2.1f * s));
            sink->AddLine(D2D1::Point2F(c.x - 0.5f * s, c.y - 4.8f * s));
            sink->AddLine(D2D1::Point2F(c.x - 0.5f * s, c.y + 4.8f * s));
            sink->AddLine(D2D1::Point2F(c.x - 3.3f * s, c.y + 2.1f * s));
            sink->AddLine(D2D1::Point2F(c.x - 5.8f * s, c.y + 2.1f * s));
            sink->EndFigure(D2D1_FIGURE_END_CLOSED);
            sink->Close();
            rt->FillGeometry(cone.Get(), pri.Get());
        }
    }

    if (muted || vol <= 0.005f) {
        if (mut) {
            rt->DrawLine(D2D1::Point2F(c.x + 1.8f * s, c.y - 2.4f * s), D2D1::Point2F(c.x + 5.8f * s, c.y + 2.4f * s), mut.Get(), 1.4f);
            rt->DrawLine(D2D1::Point2F(c.x + 5.8f * s, c.y - 2.4f * s), D2D1::Point2F(c.x + 1.8f * s, c.y + 2.4f * s), mut.Get(), 1.4f);
        }
        return;
    }

    auto draw_wave = [&](float r) {
        ComPtr<ID2D1PathGeometry> wg;
        if (FAILED(factory->CreatePathGeometry(&wg))) return;
        ComPtr<ID2D1GeometrySink> ws;
        if (FAILED(wg->Open(&ws))) return;
        const float dx = r * 0.60f;
        const float dy = r * 0.80f;
        ws->BeginFigure(D2D1::Point2F(c.x + dx - 0.8f * s, c.y - dy), D2D1_FIGURE_BEGIN_HOLLOW);
        ws->AddArc(D2D1::ArcSegment(
            D2D1::Point2F(c.x + dx - 0.8f * s, c.y + dy),
            D2D1::SizeF(r, r), 0.0f, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
        ws->EndFigure(D2D1_FIGURE_END_OPEN);
        ws->Close();
        rt->DrawGeometry(wg.Get(), pri.Get(), 1.25f);
    };
    draw_wave(3.0f * s);
    if (vol >= 0.45f) draw_wave(5.4f * s);
}

// Clean horizontal macOS/iOS battery icon with live charge fill & bolt when plugged in.
void draw_battery_glyph(ID2D1RenderTarget* rt, ID2D1Factory* factory, D2D1_POINT_2F c, int pct, bool charging, float alpha) {
    const float hw = 9.5f;
    const float hh = 5.0f;
    const float frac = std::clamp(static_cast<float>(pct) / 100.0f, 0.0f, 1.0f);

    D2D1_COLOR_F fill_col = D2D1::ColorF(0.20f, 0.88f, 0.48f, alpha); // green
    if (!charging && pct <= 15) fill_col = D2D1::ColorF(1.00f, 0.27f, 0.23f, alpha); // red
    else if (!charging && pct <= 30) fill_col = D2D1::ColorF(1.00f, 0.78f, 0.16f, alpha); // yellow

    ComPtr<ID2D1SolidColorBrush> frame_b, fill_b, bolt_b;
    rt->CreateSolidColorBrush(D2D1::ColorF(0.95f, 0.96f, 0.98f, 0.52f * alpha), &frame_b);
    rt->CreateSolidColorBrush(fill_col, &fill_b);
    rt->CreateSolidColorBrush(D2D1::ColorF(0.04f, 0.04f, 0.05f, alpha), &bolt_b);

    if (frame_b) {
        rt->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(c.x - hw, c.y - hh, c.x + hw - 1.5f, c.y + hh), 2.5f, 2.5f), frame_b.Get(), 1.15f);
        rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(c.x + hw - 0.5f, c.y - 2.1f, c.x + hw + 1.3f, c.y + 2.1f), 0.9f, 0.9f), frame_b.Get());
    }
    const float inner_max_w = (hw * 2.0f - 5.1f);
    if (fill_b && inner_max_w * frac >= 1.2f) {
        rt->FillRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(c.x - hw + 1.8f, c.y - hh + 1.8f, c.x - hw + 1.8f + inner_max_w * frac, c.y + hh - 1.8f), 1.3f, 1.3f),
            fill_b.Get());
    }
    if (charging && factory && bolt_b) {
        ComPtr<ID2D1PathGeometry> bg;
        if (SUCCEEDED(factory->CreatePathGeometry(&bg))) {
            ComPtr<ID2D1GeometrySink> bs;
            if (SUCCEEDED(bg->Open(&bs))) {
                const float bx = c.x - 0.7f;
                bs->BeginFigure(D2D1::Point2F(bx + 0.8f, c.y - 3.6f), D2D1_FIGURE_BEGIN_FILLED);
                bs->AddLine(D2D1::Point2F(bx - 2.4f, c.y + 0.4f));
                bs->AddLine(D2D1::Point2F(bx - 0.1f, c.y + 0.4f));
                bs->AddLine(D2D1::Point2F(bx - 0.9f, c.y + 3.6f));
                bs->AddLine(D2D1::Point2F(bx + 2.4f, c.y - 0.5f));
                bs->AddLine(D2D1::Point2F(bx + 0.1f, c.y - 0.5f));
                bs->EndFigure(D2D1_FIGURE_END_CLOSED);
                bs->Close();
                rt->FillGeometry(bg.Get(), bolt_b.Get());
            }
        }
    }
}

// Clean vector weather icon supporting clear sun/moon, clouds, rain, snow, and thunder.
void draw_weather_icon(ID2D1RenderTarget* rt, ID2D1Factory* factory, D2D1_POINT_2F c, float s, int wmo, bool is_day, float alpha) {
    ComPtr<ID2D1SolidColorBrush> sun_b, cloud_b, rain_b, moon_b, bolt_b;
    rt->CreateSolidColorBrush(D2D1::ColorF(1.00f, 0.80f, 0.22f, alpha), &sun_b);
    rt->CreateSolidColorBrush(D2D1::ColorF(0.90f, 0.92f, 0.96f, 0.95f * alpha), &cloud_b);
    rt->CreateSolidColorBrush(D2D1::ColorF(0.36f, 0.72f, 1.00f, alpha), &rain_b);
    rt->CreateSolidColorBrush(D2D1::ColorF(0.93f, 0.93f, 0.84f, alpha), &moon_b);
    rt->CreateSolidColorBrush(D2D1::ColorF(1.00f, 0.84f, 0.16f, alpha), &bolt_b);

    auto draw_cloud = [&](D2D1_POINT_2F cc, float sc) {
        if (!cloud_b) return;
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cc.x - 2.8f * sc, cc.y + 0.5f * sc), 3.0f * sc, 2.5f * sc), cloud_b.Get());
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cc.x + 0.3f * sc, cc.y - 1.2f * sc), 3.4f * sc, 3.0f * sc), cloud_b.Get());
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cc.x + 3.4f * sc, cc.y + 0.6f * sc), 2.6f * sc, 2.3f * sc), cloud_b.Get());
        rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cc.x - 5.2f * sc, cc.y + 0.4f * sc, cc.x + 5.6f * sc, cc.y + 3.0f * sc), 1.3f * sc, 1.3f * sc), cloud_b.Get());
    };

    const bool clear = (wmo == 0 || wmo == 1);
    const bool partly = (wmo == 2);
    const bool rain = (wmo >= 51 && wmo <= 67) || (wmo >= 80 && wmo <= 82);
    const bool snow = (wmo >= 71 && wmo <= 77) || wmo == 85 || wmo == 86;
    const bool storm = (wmo >= 95);

    if (clear) {
        if (is_day && sun_b) {
            rt->FillEllipse(D2D1::Ellipse(c, 3.8f * s, 3.8f * s), sun_b.Get());
            for (int i = 0; i < 8; ++i) {
                const float a = static_cast<float>(i) * (kPi / 4.0f);
                rt->DrawLine(
                    D2D1::Point2F(c.x + 5.2f * s * std::cos(a), c.y + 5.2f * s * std::sin(a)),
                    D2D1::Point2F(c.x + 6.9f * s * std::cos(a), c.y + 6.9f * s * std::sin(a)),
                    sun_b.Get(), 1.2f * std::min(1.4f, s));
            }
        } else if (factory && moon_b) {
            ComPtr<ID2D1EllipseGeometry> o, cut;
            ComPtr<ID2D1PathGeometry> cr;
            if (SUCCEEDED(factory->CreateEllipseGeometry(D2D1::Ellipse(c, 5.2f * s, 5.2f * s), &o)) &&
                SUCCEEDED(factory->CreateEllipseGeometry(D2D1::Ellipse(D2D1::Point2F(c.x + 2.3f * s, c.y - 1.8f * s), 4.4f * s, 4.4f * s), &cut)) &&
                SUCCEEDED(factory->CreatePathGeometry(&cr))) {
                ComPtr<ID2D1GeometrySink> sk;
                if (SUCCEEDED(cr->Open(&sk))) {
                    o->CombineWithGeometry(cut.Get(), D2D1_COMBINE_MODE_EXCLUDE, nullptr, sk.Get());
                    sk->Close();
                    rt->FillGeometry(cr.Get(), moon_b.Get());
                }
            }
        }
        return;
    }

    if (partly) {
        if (is_day && sun_b) {
            rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(c.x + 2.6f * s, c.y - 2.4f * s), 3.0f * s, 3.0f * s), sun_b.Get());
        } else if (moon_b) {
            rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(c.x + 2.8f * s, c.y - 2.5f * s), 2.5f * s, 2.5f * s), moon_b.Get());
        }
        draw_cloud(D2D1::Point2F(c.x - 0.8f * s, c.y + 1.4f * s), s * 0.90f);
        return;
    }

    if (rain || snow || storm) {
        draw_cloud(D2D1::Point2F(c.x, c.y - 1.2f * s), s * 0.92f);
        if (rain && rain_b) {
            for (int i = -1; i <= 1; ++i) {
                const float rx = c.x + static_cast<float>(i) * 3.1f * s;
                rt->DrawLine(D2D1::Point2F(rx, c.y + 2.8f * s), D2D1::Point2F(rx - 1.1f * s, c.y + 5.6f * s), rain_b.Get(), 1.2f * std::min(1.4f, s));
            }
        } else if (snow && cloud_b) {
            for (int i = -1; i <= 1; ++i) {
                rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(c.x + i * 3.2f * s, c.y + 4.3f * s), 1.1f * s, 1.1f * s), cloud_b.Get());
            }
        } else if (storm && bolt_b && factory) {
            ComPtr<ID2D1PathGeometry> b;
            if (SUCCEEDED(factory->CreatePathGeometry(&b))) {
                ComPtr<ID2D1GeometrySink> sk;
                if (SUCCEEDED(b->Open(&sk))) {
                    sk->BeginFigure(D2D1::Point2F(c.x + 0.5f * s, c.y + 1.5f * s), D2D1_FIGURE_BEGIN_FILLED);
                    sk->AddLine(D2D1::Point2F(c.x - 2.2f * s, c.y + 4.5f * s));
                    sk->AddLine(D2D1::Point2F(c.x - 0.1f * s, c.y + 4.5f * s));
                    sk->AddLine(D2D1::Point2F(c.x - 0.9f * s, c.y + 7.2f * s));
                    sk->AddLine(D2D1::Point2F(c.x + 2.2f * s, c.y + 3.8f * s));
                    sk->AddLine(D2D1::Point2F(c.x + 0.1f * s, c.y + 3.8f * s));
                    sk->EndFigure(D2D1_FIGURE_END_CLOSED);
                    sk->Close();
                    rt->FillGeometry(b.Get(), bolt_b.Get());
                }
            }
        }
        return;
    }

    // Overcast / fog / general cloudy.
    draw_cloud(D2D1::Point2F(c.x, c.y + 0.6f * s), s * 0.98f);
}

std::wstring format_battery_remaining(DWORD seconds, bool charging, int pct) {
    if (charging) {
        return (pct >= 99) ? L"Fully charged" : L"Charging · Plugged in";
    }
    if (seconds == static_cast<DWORD>(-1) || seconds == 0) {
        return L"Calculating time remaining…";
    }
    const DWORD hrs = seconds / 3600;
    const DWORD mins = (seconds % 3600) / 60;
    std::array<wchar_t, 64> buf{};
    if (hrs > 0) {
        swprintf_s(buf.data(), buf.size(), L"%lu h %lu min remaining", static_cast<unsigned long>(hrs), static_cast<unsigned long>(mins));
    } else {
        swprintf_s(buf.data(), buf.size(), L"%lu min remaining", static_cast<unsigned long>(mins));
    }
    return buf.data();
}

// ── Crisp 16x16 pixel-art Earth & Moon sprites (nearest-neighbor sharp pixels) ──
ComPtr<ID2D1Bitmap> build_pixel_sprite(ID2D1RenderTarget* rt, const char* const rows[16], const std::pair<char, uint32_t>* palette, size_t pal_count) {
    constexpr int S = 16;
    std::vector<uint8_t> px(S * S * 4, 0);

    for (int y = 0; y < S; ++y) {
        const char* row = rows[y];
        for (int x = 0; x < S; ++x) {
            const char ch = row[x];
            if (ch == '.') continue;
            uint32_t argb = 0;
            for (size_t i = 0; i < pal_count; ++i) {
                if (palette[i].first == ch) {
                    argb = palette[i].second;
                    break;
                }
            }
            const uint8_t a = static_cast<uint8_t>((argb >> 24) & 0xFF);
            const uint8_t r = static_cast<uint8_t>((argb >> 16) & 0xFF);
            const uint8_t g = static_cast<uint8_t>((argb >> 8) & 0xFF);
            const uint8_t b = static_cast<uint8_t>(argb & 0xFF);
            const size_t idx = static_cast<size_t>((y * S + x) * 4);
            px[idx + 0] = static_cast<uint8_t>((b * a) / 255);
            px[idx + 1] = static_cast<uint8_t>((g * a) / 255);
            px[idx + 2] = static_cast<uint8_t>((r * a) / 255);
            px[idx + 3] = a;
        }
    }

    ComPtr<ID2D1Bitmap> bmp;
    const D2D1_BITMAP_PROPERTIES props = D2D1::BitmapProperties(
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    rt->CreateBitmap(D2D1::SizeU(S, S), px.data(), S * 4, &props, &bmp);
    return bmp;
}

ComPtr<ID2D1Bitmap> build_realistic_earth_bitmap(ID2D1RenderTarget* rt) {
    static constexpr const char* kEarth[16] = {
        "................",
        ".....kwwwwk.....",
        "...ksswwcwwwk...",
        "..kssogggsoook..",
        ".ksoolggglosook.",
        ".ksllgttgsooodk.",
        ".ksoolggooolodk.",
        ".kdsoogoosllfdk.",
        ".kdooslloolgfdk.",
        ".kdooogggooofdk.",
        ".kdooooofoodddk.",
        "..kdooooodoodk..",
        "..kddooooooook..",
        "...kddwwcwwdk...",
        ".....kddddk.....",
        "................",
    };
    static constexpr std::pair<char, uint32_t> kPal[] = {
        { 'k', 0xFF0A1D3D }, // dark atmosphere outline
        { 'd', 0xFF103F86 }, // deep ocean
        { 'o', 0xFF1D6FC7 }, // mid ocean
        { 's', 0xFF3CA6F5 }, // sunlit ocean
        { 'f', 0xFF1C6B37 }, // shaded land
        { 'g', 0xFF2EA951 }, // lush green land
        { 'l', 0xFF62DE6C }, // sunlit green land
        { 't', 0xFFD9BC66 }, // warm desert sand
        { 'c', 0xFFC6DBF5 }, // shaded cloud / ice
        { 'w', 0xFFF4F8FF }, // crisp white ice / cloud
    };
    return build_pixel_sprite(rt, kEarth, kPal, std::size(kPal));
}

ComPtr<ID2D1Bitmap> build_realistic_moon_bitmap(ID2D1RenderTarget* rt) {
    static constexpr const char* kMoon[16] = {
        "................",
        ".....kllggk.....",
        "...kwlllgmmgk...",
        "..kwlmmllgmmak..",
        ".kwlwmclgmmmaak.",
        ".kwlllmggcmaack.",
        ".kwlllllgmaaack.",
        ".kwglgllmmmaaak.",
        ".kggccglmmmmaak.",
        ".kgmggglgmcaack.",
        ".kaggmllgmmmaak.",
        "..kagmmgmmmaak..",
        "..kagmmcmmaaak..",
        "...kaagggaaak...",
        ".....kaaaak.....",
        "................",
    };
    static constexpr std::pair<char, uint32_t> kPal[] = {
        { 'k', 0xFF3A3F52 }, // dark lunar outline
        { 'a', 0xFF62697E }, // shadowed side / earthshine
        { 'c', 0xFF747C94 }, // crater floor
        { 'm', 0xFF9098B0 }, // basalt mare patch
        { 'g', 0xFFB8C0D4 }, // mid lunar surface
        { 'l', 0xFFDDE3F2 }, // sunlit highland
        { 'w', 0xFFF6F8FF }, // bright sunlit edge
    };
    return build_pixel_sprite(rt, kMoon, kPal, std::size(kPal));
}

void draw_prev_glyph(ID2D1RenderTarget* rt, ID2D1Factory* factory, D2D1_POINT_2F c, ID2D1Brush* brush) {
    rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(c.x - 4.8f, c.y - 4.2f, c.x - 3.2f, c.y + 4.2f), 0.7f, 0.7f), brush);
    ComPtr<ID2D1PathGeometry> geo;
    if (!factory || FAILED(factory->CreatePathGeometry(&geo))) return;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(geo->Open(&sink))) return;
    sink->BeginFigure(D2D1::Point2F(c.x - 2.4f, c.y), D2D1_FIGURE_BEGIN_FILLED);
    sink->AddLine(D2D1::Point2F(c.x + 4.5f, c.y - 4.2f));
    sink->AddLine(D2D1::Point2F(c.x + 4.5f, c.y + 4.2f));
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    sink->Close();
    rt->FillGeometry(geo.Get(), brush);
}

void draw_next_glyph(ID2D1RenderTarget* rt, ID2D1Factory* factory, D2D1_POINT_2F c, ID2D1Brush* brush) {
    rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(c.x + 3.2f, c.y - 4.2f, c.x + 4.8f, c.y + 4.2f), 0.7f, 0.7f), brush);
    ComPtr<ID2D1PathGeometry> geo;
    if (!factory || FAILED(factory->CreatePathGeometry(&geo))) return;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(geo->Open(&sink))) return;
    sink->BeginFigure(D2D1::Point2F(c.x + 2.4f, c.y), D2D1_FIGURE_BEGIN_FILLED);
    sink->AddLine(D2D1::Point2F(c.x - 4.5f, c.y - 4.2f));
    sink->AddLine(D2D1::Point2F(c.x - 4.5f, c.y + 4.2f));
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    sink->Close();
    rt->FillGeometry(geo.Get(), brush);
}

void draw_play_glyph(ID2D1RenderTarget* rt, ID2D1Factory* factory, D2D1_POINT_2F c, ID2D1Brush* brush) {
    ComPtr<ID2D1PathGeometry> geo;
    if (!factory || FAILED(factory->CreatePathGeometry(&geo))) return;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(geo->Open(&sink))) return;
    sink->BeginFigure(D2D1::Point2F(c.x - 3.2f, c.y - 5.2f), D2D1_FIGURE_BEGIN_FILLED);
    sink->AddLine(D2D1::Point2F(c.x + 5.2f, c.y));
    sink->AddLine(D2D1::Point2F(c.x - 3.2f, c.y + 5.2f));
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    sink->Close();
    rt->FillGeometry(geo.Get(), brush);
}

void draw_pause_glyph(ID2D1RenderTarget* rt, D2D1_POINT_2F c, ID2D1Brush* brush) {
    rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(c.x - 4.2f, c.y - 5.0f, c.x - 1.2f, c.y + 5.0f), 1.0f, 1.0f), brush);
    rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(c.x + 1.2f, c.y - 5.0f, c.x + 4.2f, c.y + 5.0f), 1.0f, 1.0f), brush);
}

void draw_cpu_mini(ID2D1RenderTarget* rt, D2D1_POINT_2F c, ID2D1Brush* brush) {
    for (int i = 0; i < 8; ++i) {
        const float a = static_cast<float>(i) * (kPi / 4.0f);
        const float r1 = 2.0f;
        const float r2 = (i % 2 == 0) ? 6.2f : 4.8f;
        rt->DrawLine(D2D1::Point2F(c.x + r1 * std::cos(a), c.y + r1 * std::sin(a)),
                     D2D1::Point2F(c.x + r2 * std::cos(a), c.y + r2 * std::sin(a)), brush, 1.4f);
    }
    rt->FillEllipse(D2D1::Ellipse(c, 1.8f, 1.8f), brush);
}

void draw_ram_mini(ID2D1RenderTarget* rt, D2D1_POINT_2F c, ID2D1Brush* brush) {
    for (int i = -1; i <= 1; ++i) {
        const float x = c.x + i * 3.8f;
        const float hh = (i == 0) ? 5.2f : 3.6f;
        rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x - 1.2f, c.y - hh, x + 1.2f, c.y + hh), 1.1f, 1.1f), brush);
    }
}

void draw_bolt_mini(ID2D1RenderTarget* rt, ID2D1Factory* factory, D2D1_POINT_2F c, ID2D1Brush* brush) {
    ComPtr<ID2D1PathGeometry> geo;
    if (!factory || FAILED(factory->CreatePathGeometry(&geo))) return;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(geo->Open(&sink))) return;
    sink->BeginFigure(D2D1::Point2F(c.x + 1.2f, c.y - 6.0f), D2D1_FIGURE_BEGIN_FILLED);
    sink->AddLine(D2D1::Point2F(c.x - 4.0f, c.y + 0.6f));
    sink->AddLine(D2D1::Point2F(c.x - 0.2f, c.y + 0.6f));
    sink->AddLine(D2D1::Point2F(c.x - 1.4f, c.y + 6.0f));
    sink->AddLine(D2D1::Point2F(c.x + 4.0f, c.y - 1.0f));
    sink->AddLine(D2D1::Point2F(c.x + 0.4f, c.y - 1.0f));
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    sink->Close();
    rt->FillGeometry(geo.Get(), brush);
}

void draw_disk_mini(ID2D1RenderTarget* rt, D2D1_POINT_2F c, ID2D1Brush* brush) {
    rt->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(c.x - 5.5f, c.y - 4.2f, c.x + 5.5f, c.y + 4.2f), 2.0f, 2.0f), brush, 1.3f);
    rt->DrawLine(D2D1::Point2F(c.x - 3.6f, c.y + 1.4f), D2D1::Point2F(c.x + 3.6f, c.y + 1.4f), brush, 1.1f);
    rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(c.x + 2.5f, c.y - 1.4f), 1.0f, 1.0f), brush);
}

} // namespace

TopBar::TopBar(App& app) : app_(app) {}

TopBar::~TopBar() {
    destroy();
}

bool TopBar::register_window_classes(HINSTANCE hinstance) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = TopBar::bar_wnd_proc;
    wc.hInstance = hinstance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kTopBarClass;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }

    WNDCLASSEXW pwc{};
    pwc.cbSize = sizeof(pwc);
    pwc.style = CS_HREDRAW | CS_VREDRAW;
    pwc.lpfnWndProc = TopBar::popover_wnd_proc;
    pwc.hInstance = hinstance;
    pwc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    pwc.lpszClassName = kPopoverClass;
    return RegisterClassExW(&pwc) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
}

bool TopBar::create(HINSTANCE hinstance) {
    if (bar_hwnd_) return true;
    hinstance_ = hinstance;
    appbar_callback_msg_ = WM_APP + 20;

    LARGE_INTEGER freq{};
    QueryPerformanceFrequency(&freq);
    qpc_freq_ = freq.QuadPart;

    clock_widget_ = std::make_unique<ClockWidget>();
    stats_widget_ = std::make_unique<SystemStatsWidget>();
    media_widget_ = std::make_unique<MediaWidget>();
    calendar_widget_ = std::make_unique<CalendarWidget>();

    const WidgetContext ctx = app_.widget_context();
    clock_widget_->on_init(ctx);
    stats_widget_->on_init(ctx);
    media_widget_->on_init(ctx);
    calendar_widget_->on_init(ctx);

    clock_widget_->tick();
    stats_widget_->tick();
    media_widget_->tick();
    calendar_widget_->tick();

    const auto& g = app_.graphics();
    bar_bold_fmt_ = g.create_text_format(nullptr, 11.2f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    bar_med_fmt_ = g.create_text_format(nullptr, 11.0f, DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);
    bar_small_fmt_ = g.create_text_format(nullptr, 10.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);

    notch_hero_fmt_ = g.create_text_format(nullptr, 42.0f, DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    notch_title_fmt_ = g.create_text_format(nullptr, 14.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);
    notch_sub_fmt_ = g.create_text_format(nullptr, 11.5f, DWRITE_FONT_WEIGHT_REGULAR, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);
    notch_badge_fmt_ = g.create_text_format(nullptr, 10.0f, DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);
    notch_num_fmt_ = g.create_text_format(nullptr, 20.0f, DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    notch_num_sm_fmt_ = g.create_text_format(nullptr, 10.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    notch_right_fmt_ = g.create_text_format(nullptr, 10.0f, DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_TEXT_ALIGNMENT_TRAILING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    cal_day_fmt_ = g.create_text_format(nullptr, 11.2f, DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    cal_hdr_fmt_ = g.create_text_format(nullptr, 16.5f, DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    cal_icon_num_fmt_ = g.create_text_format(nullptr, 9.5f, DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);

    bar_hwnd_ = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST,
        kTopBarClass,
        L"winBar Top Bar",
        WS_POPUP,
        0, 0, 100, 28,
        nullptr,
        nullptr,
        hinstance_,
        this);
    if (!bar_hwnd_) return false;

    if (media_widget_) {
        media_widget_->set_notify_target(bar_hwnd_, kMediaChangedMsg);
    }
    weather_fahrenheit_ = app_.config().get_bool(L"weather", L"fahrenheit", false);
    weather_service_.start(bar_hwnd_, kWeatherUpdatedMsg);
    sync_audio_state(false);
    {
        SYSTEM_POWER_STATUS sps{};
        if (GetSystemPowerStatus(&sps) && (sps.BatteryFlag & 128) == 0 && sps.BatteryLifePercent != 255) {
            bat_present_ = true;
            bat_pct_ = static_cast<int>(sps.BatteryLifePercent);
            bat_charging_ = (sps.ACLineStatus == 1);
            bat_saver_ = (sps.SystemStatusFlag == 1);
            bat_life_sec_ = sps.BatteryLifeTime;
        }
    }

    popover_hwnd_ = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_TOPMOST,
        kPopoverClass,
        L"winBar Notch",
        WS_POPUP,
        0, 0, 100, 100,
        nullptr,
        nullptr,
        hinstance_,
        this);

    refresh_layout();
    if (app_.reserve_top_space()) {
        register_appbar();
        position_appbar();
    }

    render_bar();
    ShowWindow(bar_hwnd_, SW_SHOWNOACTIVATE);
    SetTimer(bar_hwnd_, kBarTimerId, 1000, nullptr);
    return true;
}

void TopBar::begin_high_res_timer() {
    if (!high_res_timer_active_) {
        timeBeginPeriod(1);
        high_res_timer_active_ = true;
    }
}

void TopBar::end_high_res_timer() {
    if (high_res_timer_active_) {
        timeEndPeriod(1);
        high_res_timer_active_ = false;
    }
}

void TopBar::destroy() {
    end_high_res_timer();
    weather_service_.stop();
    if (media_widget_) {
        media_widget_->set_notify_target(nullptr, 0);
    }
    if (popover_hwnd_) KillTimer(popover_hwnd_, kNotchTimerId);
    active_zone_ = BarZone::None;
    visual_zone_ = BarZone::None;
    notch_visible_ = false;
    notch_closing_ = false;
    unregister_appbar();

    if (popover_hwnd_) {
        DestroyWindow(popover_hwnd_);
        popover_hwnd_ = nullptr;
    }
    if (bar_hwnd_) {
        KillTimer(bar_hwnd_, kBarTimerId);
        DestroyWindow(bar_hwnd_);
        bar_hwnd_ = nullptr;
    }

    bar_art_bmp_.Reset();
    bar_art_rt_ = nullptr;
    notch_art_bmp_.Reset();
    notch_art_rt_ = nullptr;
    earth_bmp_.Reset();
    moon_bmp_.Reset();
    planet_rt_ = nullptr;
    release_surface(pop_dc_, pop_bmp_, pop_old_bmp_, pop_rt_, pop_surf_w_, pop_surf_h_);
    release_surface(bar_dc_, bar_bmp_, bar_old_bmp_, bar_rt_, bar_surf_w_, bar_surf_h_);

    bar_bold_fmt_.Reset();
    bar_med_fmt_.Reset();
    bar_small_fmt_.Reset();
    notch_hero_fmt_.Reset();
    notch_title_fmt_.Reset();
    notch_sub_fmt_.Reset();
    notch_badge_fmt_.Reset();
    notch_num_fmt_.Reset();
    notch_num_sm_fmt_.Reset();
    notch_right_fmt_.Reset();
    cal_day_fmt_.Reset();
    cal_hdr_fmt_.Reset();
    cal_icon_num_fmt_.Reset();

    calendar_widget_.reset();
    media_widget_.reset();
    stats_widget_.reset();
    clock_widget_.reset();
}

void TopBar::register_appbar() {
    if (!bar_hwnd_ || appbar_registered_) return;
    APPBARDATA abd{};
    abd.cbSize = sizeof(abd);
    abd.hWnd = bar_hwnd_;
    abd.uCallbackMessage = appbar_callback_msg_;
    appbar_registered_ = SHAppBarMessage(ABM_NEW, &abd) != FALSE;
}

void TopBar::unregister_appbar() {
    if (!bar_hwnd_ || !appbar_registered_) return;
    APPBARDATA abd{};
    abd.cbSize = sizeof(abd);
    abd.hWnd = bar_hwnd_;
    SHAppBarMessage(ABM_REMOVE, &abd);
    appbar_registered_ = false;
}

void TopBar::position_appbar() {
    if (!bar_hwnd_ || !appbar_registered_) return;
    APPBARDATA abd{};
    abd.cbSize = sizeof(abd);
    abd.hWnd = bar_hwnd_;
    abd.uEdge = ABE_TOP;
    // Reserve 1 px tighter so maximized apps sit completely flush with zero wallpaper sliver gap.
    const LONG reserve_h = std::max<LONG>(20, static_cast<LONG>(bar_h_px_) - 1);
    abd.rc = { bar_x_, bar_y_, bar_x_ + static_cast<LONG>(bar_w_px_), bar_y_ + reserve_h };
    SHAppBarMessage(ABM_QUERYPOS, &abd);
    abd.rc.bottom = abd.rc.top + reserve_h;
    SHAppBarMessage(ABM_SETPOS, &abd);
    bar_x_ = abd.rc.left;
    bar_y_ = abd.rc.top;
    bar_w_px_ = static_cast<UINT>(std::max<LONG>(100, abd.rc.right - abd.rc.left));
    bar_h_px_ = static_cast<UINT>(reserve_h + 1);
    SetWindowPos(bar_hwnd_, nullptr, bar_x_, bar_y_, static_cast<int>(bar_w_px_), static_cast<int>(bar_h_px_),
        SWP_NOZORDER | SWP_NOACTIVATE);
}

void TopBar::refresh_layout() {
    if (!bar_hwnd_) return;
    HMONITOR mon = MonitorFromPoint({ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(mon, &mi);

    UINT dx = 96, dy = 96;
    HMODULE shcore = GetModuleHandleW(L"shcore.dll");
    if (!shcore) shcore = LoadLibraryW(L"shcore.dll");
    using GetDpiForMonitorFn = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
    if (shcore) {
        auto fn = reinterpret_cast<GetDpiForMonitorFn>(GetProcAddress(shcore, "GetDpiForMonitor"));
        if (fn) fn(mon, 0, &dx, &dy);
    }
    dpi_ = dx ? dx : 96;

    const float scale = static_cast<float>(dpi_) / 96.0f;
    bar_x_ = mi.rcMonitor.left;
    bar_y_ = mi.rcMonitor.top;
    bar_w_px_ = static_cast<UINT>(std::max<LONG>(200, mi.rcMonitor.right - mi.rcMonitor.left));
    bar_h_px_ = std::max(24u, static_cast<UINT>(std::lround(kLogicalBarHeight * scale)));

    if (appbar_registered_) position_appbar();
    compute_zones();

    // Fixed max-size notch overlay positioned flush under the top bar (zero overlap double-alpha seam).
    notch_wnd_w_ = std::max(100u, static_cast<UINT>(std::lround(kMaxNotchLogicalW * scale)));
    notch_wnd_h_ = std::max(80u, static_cast<UINT>(std::lround(kMaxNotchLogicalH * scale)));
    notch_wnd_y_ = bar_y_ + static_cast<int>(bar_h_px_);
}

void TopBar::apply_reserve_space() {
    if (!bar_hwnd_) return;
    if (app_.reserve_top_space() && !hidden_for_fs_) {
        register_appbar();
        position_appbar();
    } else {
        unregister_appbar();
        refresh_layout();
    }
    notch_wnd_y_ = bar_y_ + static_cast<int>(bar_h_px_);
    render_bar();
}

void TopBar::apply_style_and_redraw() {
    if (!bar_hwnd_) return;
    if (notch_visible_ && !notch_closing_) {
        const bool disabled =
            (visual_zone_ == BarZone::Media   && !app_.bar_show_media()) ||
            (visual_zone_ == BarZone::Weather && !app_.bar_show_weather()) ||
            (visual_zone_ == BarZone::Stats   && !app_.bar_show_stats()) ||
            (visual_zone_ == BarZone::Volume  && !app_.bar_show_volume()) ||
            (visual_zone_ == BarZone::Battery && !app_.bar_show_battery());
        if (disabled) close_popover();
    }
    render_bar();
    if (notch_visible_) render_notch();
}

void TopBar::ensure_on_top() {
    if (!bar_hwnd_) return;

    // 1. Auto-hide cleanly whenever ANY real fullscreen app (F11, YouTube, VLC, games) is active.
    if (app_.pause_on_fullscreen()) {
        const bool fs = is_any_app_fullscreen_on_monitor(bar_hwnd_, popover_hwnd_);
        if (fs != hidden_for_fs_) {
            hidden_for_fs_ = fs;
            if (hidden_for_fs_) {
                close_popover();
                ShowWindow(bar_hwnd_, SW_HIDE);
            } else {
                ShowWindow(bar_hwnd_, SW_SHOWNOACTIVATE);
                yielded_to_overlay_ = false;
                SetWindowPos(bar_hwnd_, HWND_TOPMOST, bar_x_, bar_y_, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
                render_bar();
            }
        }
        if (hidden_for_fs_) return;
    }

    // 2. Always yield immediately to Snipping Tool (Win+Shift+S), ScreenClipping, Start, Search, etc.
    // Also check if Snipping Tool / ScreenClipping overlay is open even before it steals keyboard focus.
    HWND snip_toolbar = FindWindowW(L"Microsoft-Windows-SnipperToolbar", nullptr);
    HWND snip_host = FindWindowW(L"ScreenClippingHost", nullptr);
    const bool snip_open = (snip_toolbar && IsWindowVisible(snip_toolbar)) ||
                           (snip_host && IsWindowVisible(snip_host));

    const HWND fg = GetForegroundWindow();
    const bool overlay_active = snip_open || is_snipping_or_system_overlay(fg, bar_hwnd_, popover_hwnd_);
    const bool fg_is_other_topmost = (fg && fg != bar_hwnd_ && fg != popover_hwnd_ &&
        (GetWindowLongPtrW(fg, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0);

    if (overlay_active) {
        if (!yielded_to_overlay_) {
            yielded_to_overlay_ = true;
            close_popover();
            // Step out of the topmost band so Snipping Tool & screenshot dimmers draw cleanly above the bar.
            SetWindowPos(bar_hwnd_, HWND_NOTOPMOST, bar_x_, bar_y_, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
        }
        return;
    }

    if (yielded_to_overlay_) {
        yielded_to_overlay_ = false;
        if (!IsWindowVisible(bar_hwnd_) || IsIconic(bar_hwnd_)) {
            ShowWindow(bar_hwnd_, SW_SHOWNOACTIVATE);
        }
        SetWindowPos(bar_hwnd_, HWND_TOPMOST, bar_x_, bar_y_, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
        return;
    }

    // Never jump on top of another legitimate topmost app (e.g. Always-on-Top Task Manager / PiP).
    if (fg_is_other_topmost) {
        return;
    }

    const bool is_topmost = (GetWindowLongPtrW(bar_hwnd_, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
    if (!IsWindowVisible(bar_hwnd_) || IsIconic(bar_hwnd_)) {
        ShowWindow(bar_hwnd_, SW_SHOWNOACTIVATE);
        SetWindowPos(bar_hwnd_, HWND_TOPMOST, bar_x_, bar_y_, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
    } else if (!is_topmost) {
        SetWindowPos(bar_hwnd_, HWND_TOPMOST, bar_x_, bar_y_, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
    }
}

void TopBar::handle_explorer_restart() {
    if (!bar_hwnd_) return;
    appbar_registered_ = false;
    refresh_layout();
    if (app_.reserve_top_space() && !hidden_for_fs_) {
        register_appbar();
        position_appbar();
    }
    ensure_on_top();
    render_bar();
}

void TopBar::compute_zones() {
    const float scale = static_cast<float>(dpi_) / 96.0f;
    const float w_log = static_cast<float>(bar_w_px_) / scale;
    const float h_log = static_cast<float>(bar_h_px_) / scale;

    zone_brand_ = D2D1::RectF(8.0f, 2.0f, 36.0f, h_log - 2.0f);

    // Show the Music chip whenever enabled AND a media session is open (playing OR paused); hide only when closed/stopped/disabled.
    const bool has_media = app_.bar_show_media() && media_widget_ && media_widget_->has_session();
    const float target_vis = has_media ? 1.0f : 0.0f;
    if (std::fabs(media_vis_t_ - target_vis) > 0.005f && !bar_anim_active_ && bar_hwnd_) {
        bar_anim_active_ = true;
        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        bar_last_qpc_ = now.QuadPart;
        begin_high_res_timer();
        SetTimer(bar_hwnd_, kBarAnimTimerId, 10, nullptr);
    }

    media_chip_visible_ = media_vis_t_ > 0.01f;
    const float eased_media = 1.0f - std::pow(1.0f - std::clamp(media_vis_t_, 0.0f, 1.0f), 3.0f);
    const float full_media_w = std::min(210.0f, std::max(130.0f, w_log * 0.16f));

    float next_x = 42.0f;
    if (eased_media > 0.01f) {
        const float cur_media_w = full_media_w * eased_media;
        zone_media_ = D2D1::RectF(next_x, 2.0f, next_x + cur_media_w, h_log - 2.0f);
        next_x = zone_media_.right + 6.0f * eased_media;
    } else {
        zone_media_ = D2D1::RectF(0.0f, 0.0f, 0.0f, 0.0f);
    }

    // Weather chip sits immediately after Music* (or Brand when Music is hidden/disabled).
    if (app_.bar_show_weather()) {
        zone_weather_ = D2D1::RectF(next_x, 2.0f, next_x + 64.0f, h_log - 2.0f);
    } else {
        zone_weather_ = D2D1::RectF(0.0f, 0.0f, 0.0f, 0.0f);
    }

    // Combined dead-center Date | Time pill:
    //   clicking the date half opens Calendar, clicking the time half opens Clock.
    const bool use_24h = clock_widget_ ? clock_widget_->use_24h() : true;
    const float date_w = 82.0f;
    const float time_w = use_24h ? 54.0f : 74.0f;
    const float total_dt_w = date_w + time_w;
    const float dt_left = w_log * 0.5f - total_dt_w * 0.5f;
    zone_calendar_ = D2D1::RectF(dt_left, 2.0f, dt_left + date_w, h_log - 2.0f);
    zone_clock_ = D2D1::RectF(zone_calendar_.right, 2.0f, zone_calendar_.right + time_w, h_log - 2.0f);

    // Right side (right-to-left): [Battery* (if laptop)]  [Volume*]  [CPU • RAM*]
    float rx = w_log - 8.0f;
    if (app_.bar_show_battery() && bat_present_) {
        zone_battery_ = D2D1::RectF(rx - 62.0f, 2.0f, rx, h_log - 2.0f);
        rx = zone_battery_.left - 4.0f;
    } else {
        zone_battery_ = D2D1::RectF(0.0f, 0.0f, 0.0f, 0.0f);
    }
    if (app_.bar_show_volume()) {
        zone_volume_ = D2D1::RectF(rx - 58.0f, 2.0f, rx, h_log - 2.0f);
        rx = zone_volume_.left - 4.0f;
    } else {
        zone_volume_ = D2D1::RectF(0.0f, 0.0f, 0.0f, 0.0f);
    }
    if (app_.bar_show_stats() && stats_widget_) {
        zone_stats_ = D2D1::RectF(rx - 134.0f, 2.0f, rx, h_log - 2.0f);
    } else {
        zone_stats_ = D2D1::RectF(0.0f, 0.0f, 0.0f, 0.0f);
    }
}

void TopBar::step_bar_transition() {
    if (!bar_hwnd_) return;
    // Show the Music chip whenever enabled AND a media session is open (playing OR paused); hide only when closed/stopped/disabled.
    const bool has_media = app_.bar_show_media() && media_widget_ && media_widget_->has_session();
    const float target_vis = has_media ? 1.0f : 0.0f;

    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    float dt = 0.016f;
    if (qpc_freq_ > 0 && bar_last_qpc_ > 0 && now.QuadPart >= bar_last_qpc_) {
        dt = static_cast<float>(static_cast<double>(now.QuadPart - bar_last_qpc_) / static_cast<double>(qpc_freq_));
        dt = std::clamp(dt, 0.001f, 0.04f);
    }
    bar_last_qpc_ = now.QuadPart;

    const float speed = (target_vis > media_vis_t_) ? 3.8f : 4.2f; // ~240–265 ms silky slide & fade
    if (media_vis_t_ < target_vis) {
        media_vis_t_ = std::min(target_vis, media_vis_t_ + dt * speed);
    } else {
        media_vis_t_ = std::max(target_vis, media_vis_t_ - dt * speed);
    }

    render_bar();

    if (std::fabs(media_vis_t_ - target_vis) <= 0.005f) {
        media_vis_t_ = target_vis;
        bar_anim_active_ = false;
        KillTimer(bar_hwnd_, kBarAnimTimerId);
        if (!notch_visible_ || (!notch_closing_ && open_t_ >= 0.999f && content_t_ >= 0.999f && !cal_tasks_animating_)) {
            end_high_res_timer();
        }
        render_bar();
    }
}

TopBar::BarZone TopBar::hit_test_zone(float lx, float ly) const {
    if (pt_in_rect(lx, ly, zone_brand_)) return BarZone::Brand;
    if (app_.bar_show_media() && media_chip_visible_ && pt_in_rect(lx, ly, zone_media_)) return BarZone::Media;
    if (app_.bar_show_weather() && pt_in_rect(lx, ly, zone_weather_)) return BarZone::Weather;
    if (calendar_widget_ && pt_in_rect(lx, ly, zone_calendar_)) return BarZone::Calendar;
    if (clock_widget_ && pt_in_rect(lx, ly, zone_clock_)) return BarZone::Clock;
    if (app_.bar_show_stats() && stats_widget_ && pt_in_rect(lx, ly, zone_stats_)) return BarZone::Stats;
    if (app_.bar_show_volume() && pt_in_rect(lx, ly, zone_volume_)) return BarZone::Volume;
    if (app_.bar_show_battery() && bat_present_ && pt_in_rect(lx, ly, zone_battery_)) return BarZone::Battery;
    return BarZone::None;
}

void TopBar::target_notch_edges(BarZone zone, float& out_left, float& out_right, float& out_h) const {
    const float scale = static_cast<float>(dpi_) / 96.0f;
    const float bar_w_log = static_cast<float>(bar_w_px_) / scale;

    if (zone == BarZone::Media) {
        out_left = 0.0f;
        out_right = std::min(bar_w_log, 432.0f);
        out_h = 114.0f;
    } else if (zone == BarZone::Calendar) {
        const float w = std::min(bar_w_log, 504.0f);
        out_left = (bar_w_log - w) * 0.5f;
        out_right = out_left + w;
        out_h = 300.0f;
    } else if (zone == BarZone::Weather) {
        out_left = 0.0f;
        out_right = std::min(bar_w_log, 396.0f);
        out_h = 188.0f;
    } else if (zone == BarZone::Stats) {
        out_right = bar_w_log;
        out_left = std::max(0.0f, bar_w_log - 452.0f);
        out_h = 128.0f;
    } else if (zone == BarZone::Volume) {
        out_right = bar_w_log;
        out_left = std::max(0.0f, bar_w_log - 376.0f);
        out_h = 286.0f;
    } else if (zone == BarZone::Battery) {
        out_right = bar_w_log;
        out_left = std::max(0.0f, bar_w_log - 308.0f);
        out_h = 118.0f;
    } else {
        const float w = 340.0f;
        out_left = (bar_w_log - w) * 0.5f;
        out_right = out_left + w;
        out_h = 118.0f;
    }
}

void TopBar::sync_audio_state(bool include_sessions) {
    audio_mixer_.get_master(master_vol_, master_muted_, audio_device_name_);
    if (include_sessions) {
        audio_sessions_ = audio_mixer_.get_app_sessions();
    }
}

bool TopBar::ensure_surface(
    HDC& dc,
    HBITMAP& bmp,
    HGDIOBJ& old_bmp,
    ComPtr<ID2D1DCRenderTarget>& rt,
    UINT& cur_w,
    UINT& cur_h,
    UINT target_w,
    UINT target_h) {
    if (rt && dc && bmp && cur_w == target_w && cur_h == target_h) return true;
    release_surface(dc, bmp, old_bmp, rt, cur_w, cur_h);

    HDC screen_dc = GetDC(nullptr);
    dc = CreateCompatibleDC(screen_dc);
    ReleaseDC(nullptr, screen_dc);
    if (!dc) return false;

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = static_cast<LONG>(target_w);
    bmi.bmiHeader.biHeight = -static_cast<LONG>(target_h);
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    bmp = CreateDIBSection(dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bmp) {
        release_surface(dc, bmp, old_bmp, rt, cur_w, cur_h);
        return false;
    }
    old_bmp = SelectObject(dc, bmp);

    const D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        static_cast<float>(dpi_),
        static_cast<float>(dpi_),
        D2D1_RENDER_TARGET_USAGE_NONE,
        D2D1_FEATURE_LEVEL_DEFAULT);
    if (FAILED(app_.graphics().d2d_factory()->CreateDCRenderTarget(&props, &rt))) {
        release_surface(dc, bmp, old_bmp, rt, cur_w, cur_h);
        return false;
    }
    rt->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    cur_w = target_w;
    cur_h = target_h;
    return true;
}

void TopBar::release_surface(
    HDC& dc,
    HBITMAP& bmp,
    HGDIOBJ& old_bmp,
    ComPtr<ID2D1DCRenderTarget>& rt,
    UINT& cur_w,
    UINT& cur_h) {
    rt.Reset();
    if (dc && old_bmp) {
        SelectObject(dc, old_bmp);
        old_bmp = nullptr;
    }
    if (bmp) {
        DeleteObject(bmp);
        bmp = nullptr;
    }
    if (dc) {
        DeleteDC(dc);
        dc = nullptr;
    }
    cur_w = 0;
    cur_h = 0;
}

static bool decode_art_to_bitmap(
    ID2D1RenderTarget* rt,
    const std::vector<uint8_t>& bytes,
    ComPtr<ID2D1Bitmap>& out_bmp,
    D2D1_COLOR_F* out_glow,
    bool* out_has_glow) {
    out_bmp.Reset();
    if (out_has_glow) *out_has_glow = false;
    if (!rt || bytes.empty()) return false;

    ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) return false;
    ComPtr<IWICStream> stream;
    if (FAILED(wic->CreateStream(&stream))) return false;
    if (FAILED(stream->InitializeFromMemory(const_cast<WICInProcPointer>(bytes.data()), static_cast<DWORD>(bytes.size())))) return false;
    ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(wic->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &decoder))) return false;
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, &frame))) return false;
    ComPtr<IWICFormatConverter> converter;
    if (FAILED(wic->CreateFormatConverter(&converter))) return false;
    if (FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) return false;

    if (out_glow && out_has_glow) {
        *out_glow = extract_ambient(wic.Get(), converter.Get());
        *out_has_glow = true;
    }
    return SUCCEEDED(rt->CreateBitmapFromWicBitmap(converter.Get(), nullptr, &out_bmp));
}

void TopBar::update_bar_art(ID2D1RenderTarget* rt) {
    if (!media_widget_) return;
    const uint64_t ver = media_widget_->art_version();
    if (bar_art_rt_ == rt && bar_art_version_ == ver) return;
    bar_art_rt_ = rt;
    bar_art_version_ = ver;
    decode_art_to_bitmap(rt, media_widget_->art_bytes(), bar_art_bmp_, nullptr, nullptr);
}

void TopBar::update_notch_art(ID2D1RenderTarget* rt) {
    if (!media_widget_) return;
    const uint64_t ver = media_widget_->art_version();
    if (notch_art_rt_ == rt && notch_art_version_ == ver) return;
    notch_art_rt_ = rt;
    notch_art_version_ = ver;
    decode_art_to_bitmap(rt, media_widget_->art_bytes(), notch_art_bmp_, &art_glow_color_, &has_art_glow_);
}

void TopBar::ensure_planet_bitmaps(ID2D1RenderTarget* rt) {
    if (!rt) return;
    if (planet_rt_ == rt && earth_bmp_ && moon_bmp_) return;
    earth_bmp_.Reset();
    moon_bmp_.Reset();
    planet_rt_ = rt;
    earth_bmp_ = build_realistic_earth_bitmap(rt);
    moon_bmp_ = build_realistic_moon_bitmap(rt);
}

bool TopBar::render_bar() {
    if (!bar_hwnd_) return false;
    compute_zones(); // Dynamically show/hide Music chip & slide Calendar smoothly into place.
    if (!ensure_surface(bar_dc_, bar_bmp_, bar_old_bmp_, bar_rt_, bar_surf_w_, bar_surf_h_, bar_w_px_, bar_h_px_)) {
        return false;
    }
    const RECT bind_r{ 0, 0, static_cast<LONG>(bar_w_px_), static_cast<LONG>(bar_h_px_) };
    if (FAILED(bar_rt_->BindDC(bar_dc_, &bind_r))) return false;

    const float scale = static_cast<float>(dpi_) / 96.0f;
    const float w_log = static_cast<float>(bar_w_px_) / scale;
    const float h_log = static_cast<float>(bar_h_px_) / scale;
    const AccentPalette accent = get_accent_palette(app_.accent());
    ID2D1Factory* factory = app_.graphics().d2d_factory();

    bar_rt_->SetDpi(static_cast<float>(dpi_), static_cast<float>(dpi_));
    bar_rt_->BeginDraw();
    bar_rt_->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));

    ComPtr<ID2D1SolidColorBrush> bg_brush;
    ComPtr<ID2D1SolidColorBrush> hairline_brush;
    ComPtr<ID2D1SolidColorBrush> hover_brush;
    ComPtr<ID2D1SolidColorBrush> text_primary;
    ComPtr<ID2D1SolidColorBrush> text_muted;
    ComPtr<ID2D1SolidColorBrush> accent_brush;
    bar_rt_->CreateSolidColorBrush(kUnifiedBarColor, &bg_brush);
    bar_rt_->CreateSolidColorBrush(kUnifiedEdgeColor, &hairline_brush);
    bar_rt_->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.11f), &hover_brush);
    bar_rt_->CreateSolidColorBrush(D2D1::ColorF(0.97f, 0.97f, 0.99f, 0.98f), &text_primary);
    bar_rt_->CreateSolidColorBrush(D2D1::ColorF(0.72f, 0.74f, 0.80f, 0.82f), &text_muted);
    bar_rt_->CreateSolidColorBrush(accent.primary, &accent_brush);

    if (bg_brush) {
        bar_rt_->FillRectangle(D2D1::RectF(-1.0f, -1.0f, w_log + 2.0f, h_log + 2.0f), bg_brush.Get());
    }

    // Leave a seamless gap in the bottom hairline matching the FULL outer width of the notch
    // (including its concave shoulder ears) so the bar's hairline flows continuously into the curve.
    if (hairline_brush) {
        if (notch_visible_ && !notch_closing_) {
            const float seam_l = target_left_;
            const float seam_r = target_right_;
            if (seam_l > 0.5f) {
                bar_rt_->DrawLine(D2D1::Point2F(0.0f, h_log - 0.5f), D2D1::Point2F(seam_l, h_log - 0.5f), hairline_brush.Get(), 1.0f);
            }
            if (seam_r < w_log - 0.5f) {
                bar_rt_->DrawLine(D2D1::Point2F(seam_r, h_log - 0.5f), D2D1::Point2F(w_log, h_log - 0.5f), hairline_brush.Get(), 1.0f);
            }
        } else {
            bar_rt_->DrawLine(D2D1::Point2F(0.0f, h_log - 0.5f), D2D1::Point2F(w_log, h_log - 0.5f), hairline_brush.Get(), 1.0f);
        }
    }

    auto draw_zone_bg = [&](const D2D1_RECT_F& r, BarZone z) {
        if ((hovered_zone_ == z || active_zone_ == z) && hover_brush) {
            bar_rt_->FillRoundedRectangle(D2D1::RoundedRect(r, 7.0f, 7.0f), hover_brush.Get());
        }
    };

    // 1. Left crisp 16x16 pixel-art Day Earth (06:00–18:59) / Night Moon (19:00–05:59) menu icon.
    draw_zone_bg(zone_brand_, BarZone::Brand);
    ensure_planet_bitmaps(bar_rt_.Get());
    {
        SYSTEMTIME st{};
        GetLocalTime(&st);
        const bool is_day = (st.wHour >= 6 && st.wHour < 19);
        ID2D1Bitmap* planet = is_day ? earth_bmp_.Get() : moon_bmp_.Get();
        if (planet) {
            const float cx = std::round((zone_brand_.left + zone_brand_.right) * 0.5f);
            const float cy = std::round(h_log * 0.5f);
            const float r = 8.0f; // crisp 16x16 pixel-art globe
            bar_rt_->DrawBitmap(
                planet,
                D2D1::RectF(cx - r, cy - r, cx + r, cy + r),
                1.0f,
                D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
        }
    }

    // 2. Left Now Playing chip (smooth slide & fade transition when music starts/stops!).
    if (media_chip_visible_ && media_widget_) {
        const float media_alpha = std::clamp(media_vis_t_, 0.0f, 1.0f);
        const float slide_x = (1.0f - media_alpha) * -10.0f;

        update_bar_art(bar_rt_.Get());
        bar_rt_->PushAxisAlignedClip(zone_media_, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

        if ((hovered_zone_ == BarZone::Media || active_zone_ == BarZone::Media) && media_alpha > 0.5f && hover_brush) {
            bar_rt_->FillRoundedRectangle(D2D1::RoundedRect(zone_media_, 7.0f, 7.0f), hover_brush.Get());
        }

        const float art_s = 18.0f;
        const float art_x = zone_media_.left + 5.0f + slide_x;
        const float art_y = (h_log - art_s) * 0.5f;
        const D2D1_ROUNDED_RECT art_rr = D2D1::RoundedRect(D2D1::RectF(art_x, art_y, art_x + art_s, art_y + art_s), 4.5f, 4.5f);

        if (bar_art_bmp_) {
            const D2D1_SIZE_F bs = bar_art_bmp_->GetSize();
            if (bs.width > 0.0f && bs.height > 0.0f) {
                ComPtr<ID2D1BitmapBrush> bb;
                if (SUCCEEDED(bar_rt_->CreateBitmapBrush(bar_art_bmp_.Get(), &bb))) {
                    const float sc = std::max(art_s / bs.width, art_s / bs.height);
                    const float ox = art_x + (art_s - bs.width * sc) * 0.5f;
                    const float oy = art_y + (art_s - bs.height * sc) * 0.5f;
                    bb->SetTransform(D2D1::Matrix3x2F::Scale(sc, sc) * D2D1::Matrix3x2F::Translation(ox, oy));
                    bb->SetOpacity(media_alpha);
                    bb->SetInterpolationMode(D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                    bar_rt_->FillRoundedRectangle(art_rr, bb.Get());
                }
            }
        } else {
            ComPtr<ID2D1SolidColorBrush> soft_b;
            if (SUCCEEDED(bar_rt_->CreateSolidColorBrush(
                    D2D1::ColorF(accent.primary.r, accent.primary.g, accent.primary.b, 0.22f * media_alpha), &soft_b))) {
                bar_rt_->FillRoundedRectangle(art_rr, soft_b.Get());
            }
            ComPtr<ID2D1SolidColorBrush> acc_a;
            if (SUCCEEDED(bar_rt_->CreateSolidColorBrush(
                    D2D1::ColorF(accent.primary.r, accent.primary.g, accent.primary.b, media_alpha), &acc_a))) {
                bar_rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(art_x + 9.0f, art_y + 9.0f), 2.8f, 2.8f), acc_a.Get());
            }
        }

        const float eq_x = art_x + art_s + 8.0f;
        const float eq_base = h_log * 0.5f + 5.0f;
        const bool is_playing = media_widget_->is_playing();
        const D2D1_COLOR_F eq_col = is_playing
            ? D2D1::ColorF(accent.primary.r, accent.primary.g, accent.primary.b, media_alpha)
            : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.34f * media_alpha);
        ComPtr<ID2D1SolidColorBrush> eq_b;
        if (SUCCEEDED(bar_rt_->CreateSolidColorBrush(eq_col, &eq_b))) {
            bar_rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(eq_x, eq_base - (is_playing ? 6.0f : 3.2f), eq_x + 2.0f, eq_base), 1.0f, 1.0f), eq_b.Get());
            bar_rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(eq_x + 3.5f, eq_base - (is_playing ? 10.0f : 4.2f), eq_x + 5.5f, eq_base), 1.0f, 1.0f), eq_b.Get());
            bar_rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(eq_x + 7.0f, eq_base - (is_playing ? 7.5f : 3.2f), eq_x + 9.0f, eq_base), 1.0f, 1.0f), eq_b.Get());
        }

        const std::wstring mlabel = media_widget_->title().empty() ? L"Media" : media_widget_->title();
        const float txt_bright = is_playing ? 0.98f : 0.72f;
        ComPtr<ID2D1SolidColorBrush> mtext_b;
        if (bar_med_fmt_ && SUCCEEDED(bar_rt_->CreateSolidColorBrush(D2D1::ColorF(txt_bright, txt_bright, txt_bright + 0.01f, media_alpha), &mtext_b))) {
            bar_rt_->DrawText(mlabel.c_str(), static_cast<UINT32>(mlabel.size()), bar_med_fmt_.Get(),
                D2D1::RectF(eq_x + 15.0f, 0.0f, zone_media_.right - 8.0f, h_log), mtext_b.Get());
        }

        bar_rt_->PopAxisAlignedClip();
    }

    // 2b. Left Weather chip (toggleable; sits immediately after Music* or Brand).
    if (app_.bar_show_weather()) {
        draw_zone_bg(zone_weather_, BarZone::Weather);
        const D2D1_POINT_2F wc = D2D1::Point2F(zone_weather_.left + 15.0f, h_log * 0.5f);
        draw_weather_icon(
            bar_rt_.Get(),
            factory,
            wc,
            0.95f,
            weather_data_.valid ? weather_data_.wmo_code : 2,
            weather_data_.valid ? weather_data_.is_day : true,
            weather_data_.valid ? 1.0f : 0.55f);

        std::wstring wt = L"--°";
        if (weather_data_.valid) {
            const double t = WeatherService::format_temp(weather_data_.temp_c, weather_fahrenheit_);
            wt = std::to_wstring(static_cast<int>(std::lround(t))) + L"°";
        }
        if (bar_small_fmt_ && (weather_data_.valid ? text_primary : text_muted)) {
            bar_rt_->DrawText(wt.c_str(), static_cast<UINT32>(wt.size()), bar_small_fmt_.Get(),
                D2D1::RectF(zone_weather_.left + 27.0f, 0.0f, zone_weather_.right - 4.0f, h_log),
                weather_data_.valid ? text_primary.Get() : text_muted.Get());
        }
    }

    // 3. Dead-center combined Date | Time pill (Date -> Calendar drawer, Time -> Clock drawer).
    {
        if (calendar_widget_) {
            draw_zone_bg(zone_calendar_, BarZone::Calendar);
            const std::wstring dstr = format_bar_date();
            if (bar_bold_fmt_ && text_primary) {
                bar_rt_->DrawText(dstr.c_str(), static_cast<UINT32>(dstr.size()), bar_bold_fmt_.Get(), zone_calendar_, text_primary.Get());
            }
        }
        // Subtle vertical divider between Date & Time when neither half is hovered/active.
        const bool any_dt_hl =
            hovered_zone_ == BarZone::Calendar || active_zone_ == BarZone::Calendar ||
            hovered_zone_ == BarZone::Clock    || active_zone_ == BarZone::Clock;
        if (!any_dt_hl && calendar_widget_ && clock_widget_) {
            ComPtr<ID2D1SolidColorBrush> sep_b;
            if (SUCCEEDED(bar_rt_->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.16f), &sep_b))) {
                const float sx = zone_calendar_.right;
                bar_rt_->DrawLine(D2D1::Point2F(sx, h_log * 0.5f - 5.5f), D2D1::Point2F(sx, h_log * 0.5f + 5.5f), sep_b.Get(), 1.0f);
            }
        }
        if (clock_widget_) {
            draw_zone_bg(zone_clock_, BarZone::Clock);
            const std::wstring tstr = format_bar_time(clock_widget_->use_24h());
            if (bar_bold_fmt_ && text_primary) {
                bar_rt_->DrawText(tstr.c_str(), static_cast<UINT32>(tstr.size()), bar_bold_fmt_.Get(), zone_clock_, text_primary.Get());
            }
        }
    }

    // 4. Right side (all toggleable): [CPU • RAM*]  [Volume*]  [Battery* (laptops)]
    if (app_.bar_show_stats() && stats_widget_) {
        draw_zone_bg(zone_stats_, BarZone::Stats);
        const D2D1_COLOR_F track_col = D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.16f);
        const D2D1_COLOR_F col_cpu = D2D1::ColorF(1.00f, 0.32f, 0.12f, 1.0f);
        const D2D1_COLOR_F col_ram = D2D1::ColorF(0.18f, 0.90f, 0.48f, 1.0f);

        auto draw_chip = [&](float x, float pct, const D2D1_COLOR_F& col) {
            const float cy = h_log * 0.5f;
            GraphicsContext::draw_arc_gauge(bar_rt_.Get(), factory, D2D1::Point2F(x + 7.5f, cy), 6.2f, 2.0f, pct / 100.0f, col, track_col);
            std::array<wchar_t, 24> buf{};
            swprintf_s(buf.data(), buf.size(), L"%.0f%%", pct);
            if (bar_small_fmt_ && text_primary) {
                bar_rt_->DrawText(buf.data(), static_cast<UINT32>(wcslen(buf.data())), bar_small_fmt_.Get(),
                    D2D1::RectF(x + 19.0f, 0.0f, x + 62.0f, h_log), text_primary.Get());
            }
        };

        const float sx = zone_stats_.left + 9.0f;
        draw_chip(sx, stats_widget_->cpu_pct(), col_cpu);
        draw_chip(sx + 62.0f, stats_widget_->ram_pct(), col_ram);
    }

    // 4b. Volume chip (speaker icon + %).
    if (app_.bar_show_volume()) {
        draw_zone_bg(zone_volume_, BarZone::Volume);
        draw_speaker_icon(
            bar_rt_.Get(), factory,
            D2D1::Point2F(zone_volume_.left + 13.0f, h_log * 0.5f),
            master_vol_, master_muted_, 1.0f, true);
        std::array<wchar_t, 16> vbuf{};
        if (master_muted_) swprintf_s(vbuf.data(), vbuf.size(), L"0%%");
        else swprintf_s(vbuf.data(), vbuf.size(), L"%d%%", static_cast<int>(std::lround(master_vol_ * 100.0f)));
        if (bar_small_fmt_ && (master_muted_ ? text_muted : text_primary)) {
            bar_rt_->DrawText(vbuf.data(), static_cast<UINT32>(wcslen(vbuf.data())), bar_small_fmt_.Get(),
                D2D1::RectF(zone_volume_.left + 25.0f, 0.0f, zone_volume_.right - 4.0f, h_log),
                master_muted_ ? text_muted.Get() : text_primary.Get());
        }
    }

    // 4c. Battery chip (horizontal battery pill + %, laptops only).
    if (app_.bar_show_battery() && bat_present_) {
        draw_zone_bg(zone_battery_, BarZone::Battery);
        draw_battery_glyph(
            bar_rt_.Get(), factory,
            D2D1::Point2F(zone_battery_.left + 17.0f, h_log * 0.5f),
            bat_pct_, bat_charging_, 1.0f);
        std::array<wchar_t, 16> bbuf{};
        swprintf_s(bbuf.data(), bbuf.size(), L"%d%%", bat_pct_);
        if (bar_small_fmt_ && text_primary) {
            bar_rt_->DrawText(bbuf.data(), static_cast<UINT32>(wcslen(bbuf.data())), bar_small_fmt_.Get(),
                D2D1::RectF(zone_battery_.left + 32.0f, 0.0f, zone_battery_.right - 4.0f, h_log), text_primary.Get());
        }
    }

    const HRESULT hr = bar_rt_->EndDraw();
    if (FAILED(hr)) {
        if (hr == D2DERR_RECREATE_TARGET) {
            release_surface(bar_dc_, bar_bmp_, bar_old_bmp_, bar_rt_, bar_surf_w_, bar_surf_h_);
        }
        return false;
    }

    POINT dst{ bar_x_, bar_y_ };
    POINT src{ 0, 0 };
    SIZE sz{ static_cast<LONG>(bar_w_px_), static_cast<LONG>(bar_h_px_) };
    BLENDFUNCTION blend{};
    blend.BlendOp = AC_SRC_OVER;
    blend.SourceConstantAlpha = static_cast<BYTE>(std::clamp(app_.opacity(), 0.45f, 1.0f) * 255.0f);
    blend.AlphaFormat = AC_SRC_ALPHA;
    return UpdateLayeredWindow(bar_hwnd_, nullptr, &dst, &sz, bar_dc_, &src, 0, &blend, ULW_ALPHA) != FALSE;
}

void TopBar::open_popover(BarZone zone) {
    if (zone == BarZone::Brand) {
        close_popover();
        show_brand_menu();
        return;
    }
    if (zone == BarZone::None) {
        close_popover();
        return;
    }
    if (active_zone_ == zone && !notch_closing_) {
        close_popover();
        return;
    }

    const bool was_open = notch_visible_ && !notch_closing_;
    const BarZone visual_zone_prev = visual_zone_;
    active_zone_ = zone;
    visual_zone_ = zone;
    notch_closing_ = false;
    hovered_btn_ = NotchBtn::None;

    target_notch_edges(zone, target_left_, target_right_, target_h_);

    const float scale = static_cast<float>(dpi_) / 96.0f;
    const float bar_w_log = static_cast<float>(bar_w_px_) / scale;
    const float max_w = static_cast<float>(notch_wnd_w_) / scale;

    if (!was_open || zone != visual_zone_prev) {
        // Expand straight out from the clicked corner/center!
        if (zone == BarZone::Media) {
            start_left_ = 0.0f;
            start_right_ = std::min(bar_w_log, std::max(zone_media_.right + 8.0f, 180.0f));
        } else if (zone == BarZone::Calendar) {
            const float half = std::max(84.0f, (zone_clock_.right - zone_calendar_.left) * 0.5f);
            start_left_ = bar_w_log * 0.5f - half;
            start_right_ = bar_w_log * 0.5f + half;
            cal_scroll_offset_ = 0;
            cal_input_focused_ = false;
            cal_hover_task_ = -1;
            sync_calendar_anim_items(true);
        } else if (zone == BarZone::Weather) {
            start_left_ = 0.0f;
            start_right_ = std::min(bar_w_log, std::max(zone_weather_.right + 20.0f, 190.0f));
        } else if (zone == BarZone::Stats) {
            start_right_ = bar_w_log;
            start_left_ = std::max(0.0f, std::min(zone_stats_.left - 8.0f, bar_w_log - 180.0f));
        } else if (zone == BarZone::Volume) {
            start_right_ = bar_w_log;
            start_left_ = std::max(0.0f, std::min(zone_volume_.left - 24.0f, bar_w_log - 180.0f));
            audio_scroll_offset_ = 0;
            vol_dragging_target_ = -2;
            sync_audio_state(true);
        } else if (zone == BarZone::Battery) {
            start_right_ = bar_w_log;
            start_left_ = std::max(0.0f, std::min(zone_battery_.left - 24.0f, bar_w_log - 180.0f));
        } else {
            const float half = std::max(90.0f, (zone_clock_.right - zone_clock_.left) * 0.5f);
            start_left_ = bar_w_log * 0.5f - half;
            start_right_ = bar_w_log * 0.5f + half;
        }
        cur_left_ = start_left_;
        cur_right_ = start_right_;
        cur_h_ = was_open ? target_h_ * 0.25f : 0.0f;
        open_t_ = was_open ? 0.15f : 0.0f;
        content_t_ = 0.0f;
        notch_visible_ = true;
    }

    // Position the fixed max-size overlay window flush with the target edge (left / center / right).
    float wnd_left_log = 0.0f;
    if (zone == BarZone::Media || zone == BarZone::Weather) {
        wnd_left_log = 0.0f;
    } else if (zone == BarZone::Stats || zone == BarZone::Volume || zone == BarZone::Battery) {
        wnd_left_log = bar_w_log - max_w;
    } else {
        wnd_left_log = (bar_w_log - max_w) * 0.5f;
    }
    notch_wnd_x_ = bar_x_ + static_cast<int>(std::lround(wnd_left_log * scale));
    notch_wnd_y_ = bar_y_ + static_cast<int>(bar_h_px_);

    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    last_qpc_ = now.QuadPart;

    begin_high_res_timer();
    render_bar(); // single bar update to open the hairline seam!
    render_notch();
    ShowWindow(popover_hwnd_, SW_SHOW);
    SetForegroundWindow(popover_hwnd_);
    reschedule_notch_timer();
}

void TopBar::close_popover() {
    if (!notch_visible_ || notch_closing_) return;
    active_zone_ = BarZone::None;
    notch_closing_ = true;
    hovered_btn_ = NotchBtn::None;
    notch_pressing_ = false;
    start_left_ = cur_left_;
    start_right_ = cur_right_;
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    last_qpc_ = now.QuadPart;
    begin_high_res_timer();
    reschedule_notch_timer();
}

void TopBar::step_animation() {
    if (!notch_visible_) return;

    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    float dt = 0.016f;
    if (qpc_freq_ > 0 && last_qpc_ > 0 && now.QuadPart >= last_qpc_) {
        dt = static_cast<float>(static_cast<double>(now.QuadPart - last_qpc_) / static_cast<double>(qpc_freq_));
        dt = std::clamp(dt, 0.001f, 0.04f);
    }
    last_qpc_ = now.QuadPart;

    if (!notch_closing_) {
        open_t_ = std::min(1.0f, open_t_ + dt / 0.25f);
        content_t_ = std::min(1.0f, content_t_ + dt / 0.20f);
        const float e = ease_out_expo(open_t_);
        cur_left_ = start_left_ + (target_left_ - start_left_) * e;
        cur_right_ = start_right_ + (target_right_ - start_right_) * e;
        cur_h_ = target_h_ * e;

        if (open_t_ >= 0.999f && content_t_ >= 0.999f) {
            cur_left_ = target_left_;
            cur_right_ = target_right_;
            cur_h_ = target_h_;
            end_high_res_timer();
        }
    } else {
        open_t_ = std::max(0.0f, open_t_ - dt / 0.16f);
        content_t_ = std::max(0.0f, content_t_ - dt / 0.10f);
        const float e = 1.0f - ease_in_cubic(1.0f - open_t_);
        cur_h_ = target_h_ * e;

        // Tuck cleanly back toward the zone's origin edge/center.
        const float scale = static_cast<float>(dpi_) / 96.0f;
        const float bar_w_log = static_cast<float>(bar_w_px_) / scale;
        float end_l = target_left_;
        float end_r = target_right_;
        if (visual_zone_ == BarZone::Media) {
            end_l = 0.0f;
            end_r = std::min(bar_w_log, std::max(zone_media_.right, 160.0f));
        } else if (visual_zone_ == BarZone::Calendar) {
            const float half = std::max(84.0f, (zone_clock_.right - zone_calendar_.left) * 0.5f);
            end_l = bar_w_log * 0.5f - half;
            end_r = bar_w_log * 0.5f + half;
        } else if (visual_zone_ == BarZone::Weather) {
            end_l = 0.0f;
            end_r = std::min(bar_w_log, std::max(zone_weather_.right + 16.0f, 160.0f));
        } else if (visual_zone_ == BarZone::Stats || visual_zone_ == BarZone::Volume || visual_zone_ == BarZone::Battery) {
            end_r = bar_w_log;
            end_l = std::max(0.0f, std::min(zone_stats_.left, bar_w_log - 160.0f));
        } else {
            end_l = bar_w_log * 0.5f - 90.0f;
            end_r = bar_w_log * 0.5f + 90.0f;
        }
        cur_left_ = end_l + (start_left_ - end_l) * e;
        cur_right_ = end_r + (start_right_ - end_r) * e;

        if (open_t_ <= 0.004f) {
            notch_visible_ = false;
            notch_closing_ = false;
            visual_zone_ = BarZone::None;
            end_high_res_timer();
            KillTimer(popover_hwnd_, kNotchTimerId);
            ShowWindow(popover_hwnd_, SW_HIDE);
            render_bar(); // single bar update to restore hairline seam!
            return;
        }
    }

    // ZERO stats polling, ZERO WIC decoding, ZERO full-bar re-render during animation!
    render_notch();
}

void TopBar::reschedule_notch_timer() {
    if (!popover_hwnd_ || !notch_visible_) return;
    KillTimer(popover_hwnd_, kNotchTimerId);

    const bool animating = notch_closing_ || open_t_ < 0.999f || content_t_ < 0.999f;
    UINT interval = 10u; // Paired with timeBeginPeriod(1) → silky true 60+ FPS!
    if (!animating && !cal_tasks_animating_) {
        if (visual_zone_ == BarZone::Clock && clock_widget_ && clock_widget_->show_seconds()) {
            interval = 33u; // Smooth 30 FPS sweep for circular seconds dial.
        } else if (visual_zone_ == BarZone::Calendar && cal_input_focused_) {
            interval = 500u; // Blinking caret inside inline Add Task input.
        } else if (visual_zone_ == BarZone::Media && media_widget_ && media_widget_->is_playing()) {
            interval = 500u;
        } else {
            interval = 1000u;
        }
    }
    SetTimer(popover_hwnd_, kNotchTimerId, interval, nullptr);
}

void TopBar::render_media_notch(ID2D1RenderTarget* rt, float left, float width, float height, float alpha, float y_off) {
    if (!media_widget_) return;
    ID2D1Factory* factory = app_.graphics().d2d_factory();
    const AccentPalette accent = get_accent_palette(app_.accent());

    const bool flush_l = (visual_zone_ == BarZone::Media || visual_zone_ == BarZone::Weather);
    const bool flush_r = (visual_zone_ == BarZone::Stats || visual_zone_ == BarZone::Volume || visual_zone_ == BarZone::Battery);
    const float pad_l = left + (flush_l ? 18.0f : (kEarRadius + 16.0f));
    const float pad_r = left + width - (flush_r ? 18.0f : (kEarRadius + 16.0f));
    const float cy = height * 0.5f + y_off;

    // 1. Rounded album art thumbnail on the left.
    const float art_s = 56.0f;
    const float art_y = cy - art_s * 0.5f;
    const D2D1_RECT_F ar = D2D1::RectF(pad_l, art_y, pad_l + art_s, art_y + art_s);
    const D2D1_ROUNDED_RECT art_rr = D2D1::RoundedRect(ar, 13.0f, 13.0f);

    if (notch_art_bmp_) {
        const D2D1_SIZE_F bs = notch_art_bmp_->GetSize();
        if (bs.width > 0 && bs.height > 0) {
            ComPtr<ID2D1BitmapBrush> bb;
            if (SUCCEEDED(rt->CreateBitmapBrush(notch_art_bmp_.Get(), &bb))) {
                const float sc = std::max(art_s / bs.width, art_s / bs.height);
                const float ox = ar.left + (art_s - bs.width * sc) * 0.5f;
                const float oy = ar.top + (art_s - bs.height * sc) * 0.5f;
                bb->SetTransform(D2D1::Matrix3x2F::Scale(sc, sc) * D2D1::Matrix3x2F::Translation(ox, oy));
                bb->SetOpacity(alpha);
                bb->SetInterpolationMode(D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                rt->FillRoundedRectangle(art_rr, bb.Get());
            }
        }
    } else {
        ComPtr<ID2D1SolidColorBrush> soft_b;
        if (SUCCEEDED(rt->CreateSolidColorBrush(D2D1::ColorF(accent.primary.r, accent.primary.g, accent.primary.b, 0.22f * alpha), &soft_b))) {
            rt->FillRoundedRectangle(art_rr, soft_b.Get());
        }
        ComPtr<ID2D1SolidColorBrush> acc_b;
        if (SUCCEEDED(rt->CreateSolidColorBrush(D2D1::ColorF(accent.primary.r, accent.primary.g, accent.primary.b, alpha), &acc_b))) {
            rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(pad_l + art_s * 0.5f, art_y + art_s * 0.5f), 8.0f, 8.0f), acc_b.Get());
        }
    }
    ComPtr<ID2D1SolidColorBrush> art_border;
    if (SUCCEEDED(rt->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.16f * alpha), &art_border))) {
        rt->DrawRoundedRectangle(art_rr, art_border.Get(), 1.0f);
    }

    // 2. Right circular transport buttons (matches reference image's clean hardware circles!).
    const float btn_y = cy;
    next_btn_c_ = D2D1::Point2F(pad_r - 15.0f, btn_y);
    play_btn_c_ = D2D1::Point2F(pad_r - 53.0f, btn_y);
    prev_btn_c_ = D2D1::Point2F(pad_r - 91.0f, btn_y);

    const bool active = media_widget_->has_session();
    auto draw_circle_btn = [&](D2D1_POINT_2F c, float r, D2D1_COLOR_F bg) {
        ComPtr<ID2D1SolidColorBrush> b;
        if (SUCCEEDED(rt->CreateSolidColorBrush(bg, &b))) {
            rt->FillEllipse(D2D1::Ellipse(c, r, r), b.Get());
        }
    };

    const float side_a = (hovered_btn_ == NotchBtn::Prev ? 0.22f : 0.12f) * alpha;
    const float next_a = (hovered_btn_ == NotchBtn::Next ? 0.22f : 0.12f) * alpha;
    draw_circle_btn(prev_btn_c_, 14.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, side_a));
    draw_circle_btn(next_btn_c_, 14.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, next_a));
    draw_circle_btn(play_btn_c_, hovered_btn_ == NotchBtn::PlayPause ? 17.5f : 16.0f,
        D2D1::ColorF(accent.primary.r, accent.primary.g, accent.primary.b, (active ? 1.0f : 0.35f) * alpha));

    ComPtr<ID2D1SolidColorBrush> icon_w;
    ComPtr<ID2D1SolidColorBrush> icon_d;
    rt->CreateSolidColorBrush(D2D1::ColorF(0.97f, 0.97f, 0.99f, (active ? 0.96f : 0.45f) * alpha), &icon_w);
    rt->CreateSolidColorBrush(D2D1::ColorF(0.04f, 0.04f, 0.06f, alpha), &icon_d);
    if (icon_w) {
        draw_prev_glyph(rt, factory, prev_btn_c_, icon_w.Get());
        draw_next_glyph(rt, factory, next_btn_c_, icon_w.Get());
    }
    if (icon_d) {
        if (media_widget_->is_playing()) draw_pause_glyph(rt, play_btn_c_, icon_d.Get());
        else draw_play_glyph(rt, factory, play_btn_c_, icon_d.Get());
    }

    // 3. Center info column (source + live dot, bold title, progress bar + timestamps).
    const float tx0 = pad_l + art_s + 14.0f;
    const float tx1 = prev_btn_c_.x - 24.0f;

    ComPtr<ID2D1SolidColorBrush> t_pri;
    ComPtr<ID2D1SolidColorBrush> t_mut;
    ComPtr<ID2D1SolidColorBrush> status_dot;
    rt->CreateSolidColorBrush(D2D1::ColorF(0.98f, 0.98f, 0.99f, alpha), &t_pri);
    rt->CreateSolidColorBrush(D2D1::ColorF(0.68f, 0.70f, 0.76f, 0.85f * alpha), &t_mut);
    rt->CreateSolidColorBrush(media_widget_->is_playing()
        ? D2D1::ColorF(0.18f, 0.88f, 0.46f, alpha)
        : D2D1::ColorF(0.65f, 0.68f, 0.75f, 0.65f * alpha), &status_dot);

    const std::wstring badge = active
        ? (media_widget_->source() + (media_widget_->is_playing() ? L"  ·  Playing" : L"  ·  Paused"))
        : L"Now Playing";
    if (status_dot) {
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(tx0 + 3.0f, cy - 24.0f), 2.8f, 2.8f), status_dot.Get());
    }
    if (notch_badge_fmt_ && t_mut) {
        rt->DrawText(badge.c_str(), static_cast<UINT32>(badge.size()), notch_badge_fmt_.Get(),
            D2D1::RectF(tx0 + 10.0f, cy - 32.0f, tx1, cy - 16.0f), t_mut.Get());
    }

    const std::wstring title = active
        ? (media_widget_->title().empty() ? L"Unknown Track" : media_widget_->title())
        : L"Nothing playing right now";
    if (notch_title_fmt_ && t_pri) {
        rt->DrawText(title.c_str(), static_cast<UINT32>(title.size()), notch_title_fmt_.Get(),
            D2D1::RectF(tx0, cy - 18.0f, tx1, cy + 5.0f), t_pri.Get());
    }

    const double dur = media_widget_->duration_sec();
    double pos = media_widget_->position_sec();
    if (media_widget_->is_playing() && dur > 0.0) {
        const uint64_t now_ms = GetTickCount64();
        const uint64_t sm = media_widget_->snapshot_tick_ms();
        if (now_ms > sm) pos += static_cast<double>(now_ms - sm) / 1000.0;
        pos = std::clamp(pos, 0.0, dur);
    }
    const float frac = (active && dur > 0.0) ? static_cast<float>(pos / dur) : 0.0f;
    GraphicsContext::draw_progress_bar(
        rt,
        D2D1::RectF(tx0, cy + 12.0f, tx1, cy + 16.0f),
        frac,
        D2D1::ColorF(0.98f, 0.98f, 0.99f, alpha),
        D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.14f * alpha));

    const std::wstring left_s = (active && dur > 0.0) ? format_sec_mmss(pos) : (active ? media_widget_->artist() : L"Play music in Spotify, Chrome, or VLC");
    const std::wstring right_s = (active && dur > 0.0) ? format_sec_mmss(dur) : L"";
    if (notch_badge_fmt_ && t_mut) {
        rt->DrawText(left_s.c_str(), static_cast<UINT32>(left_s.size()), notch_badge_fmt_.Get(),
            D2D1::RectF(tx0, cy + 18.0f, tx1 - 36.0f, cy + 34.0f), t_mut.Get());
        if (!right_s.empty() && notch_right_fmt_) {
            rt->DrawText(right_s.c_str(), static_cast<UINT32>(right_s.size()), notch_right_fmt_.Get(),
                D2D1::RectF(tx1 - 44.0f, cy + 18.0f, tx1, cy + 34.0f), t_mut.Get());
        }
    }
}

void TopBar::render_clock_notch(ID2D1RenderTarget* rt, float left, float width, float height, float alpha, float y_off) {
    if (!clock_widget_) return;
    ID2D1Factory* factory = app_.graphics().d2d_factory();
    const AccentPalette accent = get_accent_palette(app_.accent());

    SYSTEMTIME st{};
    GetLocalTime(&st);

    // 3. Clock Notch Drawer: clean HH:MM + Day & Date (seconds hidden by default for minimal look).
    const bool show_sec = clock_widget_->show_seconds();
    const float cy = height * 0.5f + y_off;
    ComPtr<ID2D1SolidColorBrush> t_pri, t_mut, t_acc;
    rt->CreateSolidColorBrush(D2D1::ColorF(0.98f, 0.98f, 0.99f, alpha), &t_pri);
    rt->CreateSolidColorBrush(D2D1::ColorF(0.68f, 0.70f, 0.76f, 0.85f * alpha), &t_mut);
    rt->CreateSolidColorBrush(D2D1::ColorF(accent.primary.r, accent.primary.g, accent.primary.b, alpha), &t_acc);

    const bool use_24 = clock_widget_->use_24h();
    int h = st.wHour;
    const bool pm = h >= 12;
    if (!use_24) {
        h %= 12;
        if (h == 0) h = 12;
    }
    std::array<wchar_t, 16> hmbuf{};
    if (use_24) swprintf_s(hmbuf.data(), hmbuf.size(), L"%02d:%02d", h, st.wMinute);
    else swprintf_s(hmbuf.data(), hmbuf.size(), L"%d:%02d", h, st.wMinute);

    std::array<wchar_t, 48> daybuf{}, datebuf{};
    GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, 0, &st, L"dddd", daybuf.data(), static_cast<int>(daybuf.size()), nullptr);
    GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, 0, &st, L"MMMM d", datebuf.data(), static_cast<int>(datebuf.size()), nullptr);
    const std::wstring dayline = std::wstring(daybuf.data()) + L", " + datebuf.data();

    float tx0 = left + kEarRadius + 24.0f;
    const float tx1 = left + width - kEarRadius - 18.0f;

    if (show_sec) {
        const float dial_r = 34.0f;
        const D2D1_POINT_2F dial_c = D2D1::Point2F(tx0 + dial_r, cy);
        const float sec_frac = (static_cast<float>(st.wSecond) + static_cast<float>(st.wMilliseconds) / 1000.0f) / 60.0f;
        GraphicsContext::draw_arc_gauge(
            rt, factory, dial_c, dial_r, 4.2f, sec_frac,
            D2D1::ColorF(accent.primary.r, accent.primary.g, accent.primary.b, alpha),
            D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.13f * alpha));
        const float ang = (-90.0f + sec_frac * 360.0f) * (kPi / 180.0f);
        const D2D1_POINT_2F tip = D2D1::Point2F(dial_c.x + dial_r * std::cos(ang), dial_c.y + dial_r * std::sin(ang));
        ComPtr<ID2D1SolidColorBrush> halo_b, tip_b;
        if (SUCCEEDED(rt->CreateSolidColorBrush(D2D1::ColorF(accent.primary.r, accent.primary.g, accent.primary.b, 0.36f * alpha), &halo_b))) {
            rt->FillEllipse(D2D1::Ellipse(tip, 6.0f, 6.0f), halo_b.Get());
        }
        if (SUCCEEDED(rt->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, alpha), &tip_b))) {
            rt->FillEllipse(D2D1::Ellipse(tip, 2.2f, 2.2f), tip_b.Get());
        }
        std::array<wchar_t, 8> sbuf{};
        swprintf_s(sbuf.data(), sbuf.size(), L"%02d", st.wSecond);
        if (notch_num_fmt_ && t_pri) {
            rt->DrawText(sbuf.data(), 2, notch_num_fmt_.Get(),
                D2D1::RectF(dial_c.x - 24.0f, dial_c.y - 16.0f, dial_c.x + 24.0f, dial_c.y + 12.0f), t_pri.Get());
        }
        tx0 = dial_c.x + dial_r + 22.0f;
    } else {
        // Subtle day-progress ring on the left (no seconds digits at all!).
        const float dial_r = 30.0f;
        const D2D1_POINT_2F dial_c = D2D1::Point2F(tx0 + dial_r, cy);
        const float day_frac = static_cast<float>(st.wHour * 60 + st.wMinute) / 1440.0f;
        const int day_pct = static_cast<int>(day_frac * 100.0f + 0.5f);
        GraphicsContext::draw_arc_gauge(
            rt, factory, dial_c, dial_r, 3.8f, day_frac,
            D2D1::ColorF(accent.primary.r, accent.primary.g, accent.primary.b, alpha),
            D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.13f * alpha));
        std::array<wchar_t, 16> pbuf{};
        swprintf_s(pbuf.data(), pbuf.size(), L"%d%%", day_pct);
        if (notch_num_sm_fmt_ && t_pri) {
            rt->DrawText(pbuf.data(), static_cast<UINT32>(wcslen(pbuf.data())), notch_num_sm_fmt_.Get(),
                D2D1::RectF(dial_c.x - 24.0f, dial_c.y - 12.0f, dial_c.x + 24.0f, dial_c.y + 4.0f), t_pri.Get());
        }
        if (notch_num_sm_fmt_ && t_mut) {
            rt->DrawText(L"DAY", 3, notch_num_sm_fmt_.Get(),
                D2D1::RectF(dial_c.x - 24.0f, dial_c.y + 4.0f, dial_c.x + 24.0f, dial_c.y + 18.0f), t_mut.Get());
        }
        tx0 = dial_c.x + dial_r + 24.0f;
    }

    if (notch_hero_fmt_ && t_pri) {
        rt->DrawText(hmbuf.data(), static_cast<UINT32>(wcslen(hmbuf.data())), notch_hero_fmt_.Get(),
            D2D1::RectF(tx0, cy - 34.0f, tx1, cy + 16.0f), t_pri.Get());
    }
    if (notch_sub_fmt_ && t_mut) {
        rt->DrawText(dayline.c_str(), static_cast<UINT32>(dayline.size()), notch_sub_fmt_.Get(),
            D2D1::RectF(tx0 + 2.0f, cy + 12.0f, tx1, cy + 32.0f), t_mut.Get());
    }
    if (!use_24 && notch_badge_fmt_ && t_acc) {
        const wchar_t* ap = pm ? L"PM" : L"AM";
        rt->DrawText(ap, 2, notch_badge_fmt_.Get(), D2D1::RectF(tx1 - 28.0f, cy - 34.0f, tx1, cy - 18.0f), t_acc.Get());
    }
}

void TopBar::render_stats_notch(ID2D1RenderTarget* rt, float left, float width, float height, float alpha, float y_off) {
    if (!stats_widget_) return;
    ID2D1Factory* factory = app_.graphics().d2d_factory();

    const D2D1_COLOR_F col_cpu = D2D1::ColorF(1.00f, 0.32f, 0.12f, alpha);
    const D2D1_COLOR_F col_ram = D2D1::ColorF(0.18f, 0.90f, 0.48f, alpha);
    const D2D1_COLOR_F col_aux = D2D1::ColorF(0.92f, 0.92f, 0.18f, alpha);
    const D2D1_COLOR_F track_col = D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.12f * alpha);

    ComPtr<ID2D1SolidColorBrush> t_pri, t_mut, icon_w;
    rt->CreateSolidColorBrush(D2D1::ColorF(0.98f, 0.98f, 0.99f, alpha), &t_pri);
    rt->CreateSolidColorBrush(D2D1::ColorF(0.68f, 0.70f, 0.76f, 0.85f * alpha), &t_mut);
    rt->CreateSolidColorBrush(D2D1::ColorF(0.98f, 0.98f, 0.99f, 0.95f * alpha), &icon_w);

    const bool flush_r = (visual_zone_ == BarZone::Stats);
    const float pad_l = left + kEarRadius + 16.0f;
    const float pad_r_inset = flush_r ? 18.0f : (kEarRadius + 16.0f);
    const float usable_w = width - (pad_l - left) - pad_r_inset;
    const float col_w = (usable_w - 24.0f) / 3.0f;
    const float cy = height * 0.45f + y_off;

    auto draw_col_metric = [&](int idx, float pct, const D2D1_COLOR_F& col, const wchar_t* title, const std::wstring& sub) {
        const float x0 = pad_l + idx * (col_w + 12.0f);
        const D2D1_POINT_2F rc = D2D1::Point2F(x0 + 21.0f, cy);
        GraphicsContext::draw_arc_gauge(rt, factory, rc, 17.5f, 3.2f, pct / 100.0f, col, track_col);
        if (icon_w) {
            if (idx == 0) draw_cpu_mini(rt, rc, icon_w.Get());
            else if (idx == 1) draw_ram_mini(rt, rc, icon_w.Get());
            else if (stats_widget_->has_battery()) draw_bolt_mini(rt, factory, rc, icon_w.Get());
            else draw_disk_mini(rt, rc, icon_w.Get());
        }

        const float tx = x0 + 46.0f;
        const float tx1 = x0 + col_w;
        std::array<wchar_t, 16> pbuf{};
        swprintf_s(pbuf.data(), pbuf.size(), L"%.0f%%", pct);

        if (notch_badge_fmt_ && t_mut) {
            rt->DrawText(title, static_cast<UINT32>(wcslen(title)), notch_badge_fmt_.Get(), D2D1::RectF(tx, cy - 22.0f, tx1, cy - 8.0f), t_mut.Get());
        }
        if (notch_title_fmt_ && t_pri) {
            rt->DrawText(pbuf.data(), static_cast<UINT32>(wcslen(pbuf.data())), notch_title_fmt_.Get(), D2D1::RectF(tx, cy - 10.0f, tx1, cy + 10.0f), t_pri.Get());
        }
        if (idx == 0) {
            const auto samples = stats_widget_->recent_cpu_samples(12);
            const float bw = (tx1 - tx) / 12.0f;
            ComPtr<ID2D1SolidColorBrush> bb;
            rt->CreateSolidColorBrush(col, &bb);
            for (size_t i = 0; i < 12; ++i) {
                const float bx = tx + i * bw;
                const float v = (i < samples.size()) ? std::clamp(samples[i] / 100.0f, 0.08f, 1.0f) : 0.08f;
                const float bh = v * 12.0f;
                if (bb) {
                    rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(bx, cy + 23.0f - bh, bx + bw * 0.65f, cy + 23.0f), 1.0f, 1.0f), bb.Get());
                }
            }
        } else {
            GraphicsContext::draw_segmented_ticks(
                rt, D2D1::RectF(tx, cy + 12.0f, tx1, cy + 21.0f), 12, pct / 100.0f, col, track_col);
            if (notch_badge_fmt_ && t_mut) {
                rt->DrawText(sub.c_str(), static_cast<UINT32>(sub.size()), notch_badge_fmt_.Get(),
                    D2D1::RectF(tx, cy + 22.0f, tx1, cy + 35.0f), t_mut.Get());
            }
        }
    };

    std::array<wchar_t, 32> ram_sub{}, aux_sub{};
    swprintf_s(ram_sub.data(), ram_sub.size(), L"%.1f/%.0f GB", stats_widget_->ram_used_gb(), stats_widget_->ram_total_gb());
    const float aux_pct = stats_widget_->has_battery() ? static_cast<float>(stats_widget_->battery_pct()) : stats_widget_->disk_pct();
    if (stats_widget_->has_battery()) {
        swprintf_s(aux_sub.data(), aux_sub.size(), stats_widget_->battery_charging() ? L"Charging" : L"Battery");
    } else {
        swprintf_s(aux_sub.data(), aux_sub.size(), L"%.0f/%.0f GB", stats_widget_->disk_used_gb(), stats_widget_->disk_total_gb());
    }

    draw_col_metric(0, stats_widget_->cpu_pct(), col_cpu, L"CPU", L"");
    draw_col_metric(1, stats_widget_->ram_pct(), col_ram, L"RAM", ram_sub.data());
    draw_col_metric(2, aux_pct, col_aux, stats_widget_->has_battery() ? L"BAT" : L"DISK", aux_sub.data());

    // Compact live network throughput centered along the bottom edge of the notch.
    const std::wstring net_line = L"↓ " + format_rate(stats_widget_->rx_bps()) + L"    ·    ↑ " + format_rate(stats_widget_->tx_bps());
    if (notch_num_sm_fmt_ && t_mut) {
        rt->DrawText(net_line.c_str(), static_cast<UINT32>(net_line.size()), notch_num_sm_fmt_.Get(),
            D2D1::RectF(pad_l, height - 24.0f + y_off, left + width - pad_r_inset, height - 8.0f + y_off), t_mut.Get());
    }
}

void TopBar::sync_calendar_anim_items(bool snap) {
    cal_anim_items_.clear();
    cal_tasks_animating_ = false;
    if (!calendar_widget_) return;

    const CalendarDateKey sel = calendar_widget_->selected_date();
    cal_anim_date_key_ = sel.year * 10000 + sel.month * 100 + sel.day;
    const auto* list = calendar_widget_->tasks_for(sel);
    if (!list) return;

    cal_anim_items_.reserve(list->size());
    for (size_t i = 0; i < list->size(); ++i) {
        CalTaskAnimItem item{};
        item.text = (*list)[i].text;
        item.done = (*list)[i].done;
        item.model_index = i;
        item.enter_t = snap ? 1.0f : 0.0f;
        item.check_t = item.done ? 1.0f : 0.0f;
        item.strike_t = item.done ? 1.0f : 0.0f;
        cal_anim_items_.push_back(std::move(item));
    }
}

bool TopBar::step_calendar_animations(float dt) {
    bool any = false;
    for (size_t i = 0; i < cal_anim_items_.size();) {
        auto& it = cal_anim_items_[i];
        if (it.exiting) {
            it.exit_t = std::min(1.0f, it.exit_t + dt * 5.2f); // ~190 ms slide-out + collapse
            any = true;
            if (it.exit_t >= 1.0f) {
                cal_anim_items_.erase(cal_anim_items_.begin() + static_cast<ptrdiff_t>(i));
                continue;
            }
        } else {
            if (it.enter_t < 1.0f) {
                it.enter_t = std::min(1.0f, it.enter_t + dt * 4.5f); // ~220 ms slide-in
                any = true;
            }
            const float target_check = it.done ? 1.0f : 0.0f;
            if (std::fabs(it.check_t - target_check) > 0.005f) {
                if (it.check_t < target_check) it.check_t = std::min(1.0f, it.check_t + dt * 6.5f);
                else it.check_t = std::max(0.0f, it.check_t - dt * 6.5f);
                any = true;
            }
            if (std::fabs(it.strike_t - target_check) > 0.005f) {
                if (it.strike_t < target_check) it.strike_t = std::min(1.0f, it.strike_t + dt * 4.8f);
                else it.strike_t = std::max(0.0f, it.strike_t - dt * 5.8f);
                any = true;
            }
        }
        ++i;
    }

    cal_tasks_animating_ = any;
    if (!any && !bar_anim_active_ && open_t_ >= 0.999f && !notch_closing_) {
        end_high_res_timer();
    }
    return any;
}

void TopBar::render_calendar_notch(ID2D1RenderTarget* rt, float left, float width, float height, float alpha, float y_off) {
    if (!calendar_widget_) return;

    const CalendarDateKey sel = calendar_widget_->selected_date();
    const int cur_key = sel.year * 10000 + sel.month * 100 + sel.day;
    if (cur_key != cal_anim_date_key_) {
        sync_calendar_anim_items(true);
    }

    const float pad_l = left + kEarRadius + 16.0f;
    const float right_edge = left + width - kEarRadius - 16.0f;
    const float divider_x = pad_l + 228.0f;
    const float top_y = 14.0f + y_off;
    const float bot_y = height - 16.0f + y_off;

    ComPtr<ID2D1SolidColorBrush> t_pri, t_mut, t_dim, ios_red, accent_soft, pill_b, card_b, sel_b, div_b;
    rt->CreateSolidColorBrush(D2D1::ColorF(0.98f, 0.98f, 0.99f, alpha), &t_pri);
    rt->CreateSolidColorBrush(D2D1::ColorF(0.66f, 0.68f, 0.74f, 0.86f * alpha), &t_mut);
    rt->CreateSolidColorBrush(D2D1::ColorF(0.45f, 0.47f, 0.52f, 0.70f * alpha), &t_dim);
    rt->CreateSolidColorBrush(D2D1::ColorF(kIosRed.r, kIosRed.g, kIosRed.b, alpha), &ios_red);
    rt->CreateSolidColorBrush(D2D1::ColorF(kIosRed.r, kIosRed.g, kIosRed.b, 0.18f * alpha), &accent_soft);
    rt->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.08f * alpha), &pill_b);
    rt->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.032f * alpha), &card_b);
    rt->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.18f * alpha), &sel_b);
    rt->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.08f * alpha), &div_b);

    // Subtle rounded inner surface behind the right-hand iOS Reminders pane.
    if (card_b && div_b) {
        const D2D1_ROUNDED_RECT rcard = D2D1::RoundedRect(
            D2D1::RectF(divider_x + 8.0f, top_y - 2.0f, right_edge + 6.0f, bot_y + 4.0f), 16.0f, 16.0f);
        rt->FillRoundedRectangle(rcard, card_b.Get());
        rt->DrawRoundedRectangle(rcard, div_b.Get(), 1.0f);
    }

    // ── LEFT PANE: iOS Month Calendar ─────────────────────────────────────────
    const int vy = calendar_widget_->view_year();
    const int vm = calendar_widget_->view_month();
    const CalendarDateKey today = calendar_widget_->today();

    const std::wstring m_str = CalendarWidget::month_name(vm);
    const std::wstring y_str = std::to_wstring(vy);

    float month_w = 88.0f;
    if (cal_hdr_fmt_) {
        ComPtr<IDWriteTextLayout> layout;
        if (SUCCEEDED(app_.graphics().dwrite_factory()->CreateTextLayout(
                m_str.c_str(), static_cast<UINT32>(m_str.size()), cal_hdr_fmt_.Get(), 128.0f, 26.0f, &layout))) {
            DWRITE_TEXT_METRICS tm{};
            if (SUCCEEDED(layout->GetMetrics(&tm))) month_w = tm.width;
            if (t_pri) rt->DrawTextLayout(D2D1::Point2F(pad_l + 2.0f, top_y), layout.Get(), t_pri.Get());
        }
    }
    if (notch_sub_fmt_ && ios_red) {
        rt->DrawText(y_str.c_str(), static_cast<UINT32>(y_str.size()), notch_sub_fmt_.Get(),
            D2D1::RectF(pad_l + month_w + 7.0f, top_y + 2.0f, pad_l + 150.0f, top_y + 24.0f), ios_red.Get());
    }

    // Clean vector chevron nav buttons: <  Today  >
    const float nav_r = divider_x - 8.0f;
    cal_next_rect_ = D2D1::RectF(nav_r - 22.0f, top_y + 2.0f, nav_r, top_y + 24.0f);
    cal_today_rect_ = D2D1::RectF(nav_r - 66.0f, top_y + 2.0f, nav_r - 26.0f, top_y + 24.0f);
    cal_prev_rect_ = D2D1::RectF(nav_r - 92.0f, top_y + 2.0f, nav_r - 70.0f, top_y + 24.0f);

    if (pill_b) {
        rt->FillRoundedRectangle(D2D1::RoundedRect(cal_prev_rect_, 11.0f, 11.0f), pill_b.Get());
        rt->FillRoundedRectangle(D2D1::RoundedRect(cal_today_rect_, 11.0f, 11.0f), pill_b.Get());
        rt->FillRoundedRectangle(D2D1::RoundedRect(cal_next_rect_, 11.0f, 11.0f), pill_b.Get());
    }
    if (t_pri) {
        draw_chevron_left(rt, D2D1::Point2F((cal_prev_rect_.left + cal_prev_rect_.right) * 0.5f, (cal_prev_rect_.top + cal_prev_rect_.bottom) * 0.5f), t_pri.Get());
        draw_chevron_right(rt, D2D1::Point2F((cal_next_rect_.left + cal_next_rect_.right) * 0.5f, (cal_next_rect_.top + cal_next_rect_.bottom) * 0.5f), t_pri.Get());
    }
    if (notch_num_sm_fmt_ && ios_red) {
        rt->DrawText(L"Today", 5, notch_num_sm_fmt_.Get(), cal_today_rect_, ios_red.Get());
    }

    // Weekday headers.
    const float grid_x = pad_l;
    const float grid_w = divider_x - 8.0f - grid_x;
    const float cell_w = grid_w / 7.0f;
    const float wk_y = top_y + 32.0f;
    static constexpr const wchar_t* kWeekdays[7] = { L"S", L"M", L"T", L"W", L"T", L"F", L"S" };
    if (notch_num_sm_fmt_ && t_dim) {
        for (int c = 0; c < 7; ++c) {
            rt->DrawText(kWeekdays[c], 1, notch_num_sm_fmt_.Get(),
                D2D1::RectF(grid_x + c * cell_w, wk_y, grid_x + (c + 1) * cell_w, wk_y + 18.0f), t_dim.Get());
        }
    }

    // 6x7 day grid.
    const float grid_y = wk_y + 20.0f;
    const float cell_h = 34.0f;
    cal_grid_origin_ = D2D1::RectF(grid_x, grid_y, cell_w, cell_h);

    const int dim = CalendarWidget::days_in_month(vy, vm);
    const int first = CalendarWidget::first_weekday_of_month(vy, vm);

    for (int d = 1; d <= dim; ++d) {
        const int idx = first + d - 1;
        const int row = idx / 7;
        const int col = idx % 7;
        if (row >= 6) break;

        const float cx = grid_x + col * cell_w + cell_w * 0.5f;
        const float cy = grid_y + row * cell_h + cell_h * 0.5f - 2.0f;
        const CalendarDateKey key{ vy, vm, d };
        const bool is_today = (key == today);
        const bool is_sel = (key == sel);

        if (is_today && ios_red) {
            rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 12.5f, 12.5f), ios_red.Get());
            if (is_sel && t_pri) {
                rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 14.5f, 14.5f), t_pri.Get(), 1.2f);
            }
        } else if (is_sel && sel_b) {
            rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 12.5f, 12.5f), sel_b.Get());
        }

        const std::wstring ds = std::to_wstring(d);
        if (cal_day_fmt_ && t_pri) {
            rt->DrawText(ds.c_str(), static_cast<UINT32>(ds.size()), cal_day_fmt_.Get(),
                D2D1::RectF(cx - 14.0f, cy - 12.0f, cx + 14.0f, cy + 12.0f), t_pri.Get());
        }

        if (calendar_widget_->has_tasks_for(key)) {
            const bool has_pending = calendar_widget_->pending_count_for(key) > 0;
            ID2D1SolidColorBrush* dot_b = has_pending ? (is_today ? t_pri.Get() : ios_red.Get()) : t_dim.Get();
            if (dot_b) {
                rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy + 15.0f), 2.0f, 2.0f), dot_b);
            }
        }
    }

    // ── RIGHT PANE: iOS Reminders / Day Tasks (with fluid add/check/delete animations!) ──
    const float rx0 = divider_x + 20.0f;
    const float rx1 = right_edge - 4.0f;

    std::wstring day_title;
    if (sel == today) {
        day_title = L"Today";
    } else {
        SYSTEMTIME st{};
        st.wYear = static_cast<WORD>(sel.year);
        st.wMonth = static_cast<WORD>(sel.month);
        st.wDay = static_cast<WORD>(sel.day);
        std::array<wchar_t, 32> dbuf{};
        GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, 0, &st, L"ddd, MMM d", dbuf.data(), static_cast<int>(dbuf.size()), nullptr);
        day_title = dbuf.data();
    }

    if (notch_title_fmt_ && t_pri) {
        rt->DrawText(day_title.c_str(), static_cast<UINT32>(day_title.size()), notch_title_fmt_.Get(),
            D2D1::RectF(rx0, top_y + 4.0f, rx1 - 54.0f, top_y + 28.0f), t_pri.Get());
    }

    const int pending = calendar_widget_->pending_count_for(sel);
    if (pending > 0 && pill_b && notch_num_sm_fmt_ && ios_red) {
        const D2D1_RECT_F cnt_r = D2D1::RectF(rx1 - 50.0f, top_y + 7.0f, rx1 - 28.0f, top_y + 25.0f);
        rt->FillRoundedRectangle(D2D1::RoundedRect(cnt_r, 9.0f, 9.0f), accent_soft.Get());
        const std::wstring cs = std::to_wstring(pending);
        rt->DrawText(cs.c_str(), static_cast<UINT32>(cs.size()), notch_num_sm_fmt_.Get(), cnt_r, ios_red.Get());
    }

    // Circular '+' button.
    cal_add_btn_rect_ = D2D1::RectF(rx1 - 23.0f, top_y + 5.0f, rx1, top_y + 28.0f);
    if (accent_soft && ios_red) {
        const D2D1_POINT_2F pc = D2D1::Point2F((cal_add_btn_rect_.left + cal_add_btn_rect_.right) * 0.5f,
                                               (cal_add_btn_rect_.top + cal_add_btn_rect_.bottom) * 0.5f);
        rt->FillEllipse(D2D1::Ellipse(pc, 11.5f, 11.5f), cal_input_focused_ ? ios_red.Get() : accent_soft.Get());
        ID2D1SolidColorBrush* plus_b = cal_input_focused_ ? t_pri.Get() : ios_red.Get();
        rt->DrawLine(D2D1::Point2F(pc.x - 4.4f, pc.y), D2D1::Point2F(pc.x + 4.4f, pc.y), plus_b, 1.8f);
        rt->DrawLine(D2D1::Point2F(pc.x, pc.y - 4.4f), D2D1::Point2F(pc.x, pc.y + 4.4f), plus_b, 1.8f);
    }

    if (div_b) {
        rt->DrawLine(D2D1::Point2F(rx0, top_y + 34.0f), D2D1::Point2F(rx1, top_y + 34.0f), div_b.Get(), 1.0f);
    }

    // Animated task rows (clipped smoothly to the task list viewport).
    cal_task_row_rects_.clear();
    cal_task_check_rects_.clear();
    cal_task_del_rects_.clear();
    cal_task_model_indices_.clear();

    const float list_top = top_y + 40.0f;
    const float list_bot = bot_y - 38.0f;
    const float base_row_h = 34.0f;

    if (cal_anim_items_.empty()) {
        if (notch_sub_fmt_ && t_dim) {
            rt->DrawText(L"All clear", 9, notch_sub_fmt_.Get(),
                D2D1::RectF(rx0, list_top + 48.0f, rx1, list_top + 70.0f), t_dim.Get());
        }
        if (notch_badge_fmt_ && t_dim) {
            rt->DrawText(L"Tap + or type below to add", 26, notch_badge_fmt_.Get(),
                D2D1::RectF(rx0, list_top + 68.0f, rx1, list_top + 86.0f), t_dim.Get());
        }
    } else {
        rt->PushAxisAlignedClip(D2D1::RectF(rx0 - 6.0f, list_top - 2.0f, rx1 + 6.0f, list_bot + 2.0f), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

        const int total = static_cast<int>(cal_anim_items_.size());
        const int max_scroll = std::max(0, total - 5);
        cal_scroll_offset_ = std::clamp(cal_scroll_offset_, 0, max_scroll);

        float cur_y = list_top - static_cast<float>(cal_scroll_offset_) * base_row_h;
        for (size_t i = 0; i < cal_anim_items_.size(); ++i) {
            const auto& item = cal_anim_items_[i];
            const float ent = ease_out_expo(item.enter_t);
            const float ext = 1.0f - ease_in_cubic(item.exit_t);
            const float row_alpha = alpha * ent * ext;
            const float row_h = base_row_h * ext;
            const float slide_x = (item.exiting ? (item.exit_t * 18.0f) : ((1.0f - ent) * -10.0f));

            if (cur_y + row_h >= list_top - 4.0f && cur_y <= list_bot + 4.0f && row_alpha > 0.02f) {
                const D2D1_RECT_F row_r = D2D1::RectF(rx0 - 4.0f + slide_x, cur_y, rx1 + 4.0f + slide_x, cur_y + row_h - 4.0f);
                const D2D1_RECT_F chk_r = D2D1::RectF(rx0 + slide_x, cur_y + 5.0f, rx0 + 20.0f + slide_x, cur_y + 25.0f);
                const D2D1_RECT_F del_r = D2D1::RectF(rx1 - 18.0f + slide_x, cur_y + 5.0f, rx1 + slide_x, cur_y + 25.0f);

                if (!item.exiting) {
                    cal_task_row_rects_.push_back(row_r);
                    cal_task_check_rects_.push_back(chk_r);
                    cal_task_del_rects_.push_back(del_r);
                    cal_task_model_indices_.push_back(item.model_index);
                }

                const bool row_hover = (!item.exiting && cal_hover_task_ == static_cast<int>(item.model_index));
                if (row_hover) {
                    ComPtr<ID2D1SolidColorBrush> hb;
                    if (SUCCEEDED(rt->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.08f * row_alpha), &hb))) {
                        rt->FillRoundedRectangle(D2D1::RoundedRect(row_r, 8.0f, 8.0f), hb.Get());
                    }
                }

                // Animated circular checkbox (smooth scale pop + fill + white checkmark!).
                const D2D1_POINT_2F cc = D2D1::Point2F(chk_r.left + 9.0f, cur_y + row_h * 0.5f - 1.5f);
                const float pop_r = 7.3f + std::sin(item.check_t * kPi) * 2.0f;
                ComPtr<ID2D1SolidColorBrush> ring_b, fill_b, chk_w;
                rt->CreateSolidColorBrush(D2D1::ColorF(0.48f, 0.50f, 0.56f, 0.78f * row_alpha), &ring_b);
                rt->CreateSolidColorBrush(D2D1::ColorF(kIosRed.r, kIosRed.g, kIosRed.b, item.check_t * row_alpha), &fill_b);
                rt->CreateSolidColorBrush(D2D1::ColorF(0.98f, 0.98f, 0.99f, item.check_t * row_alpha), &chk_w);

                if (ring_b) rt->DrawEllipse(D2D1::Ellipse(cc, 7.3f, 7.3f), ring_b.Get(), 1.4f);
                if (item.check_t > 0.02f && fill_b) {
                    rt->FillEllipse(D2D1::Ellipse(cc, pop_r * item.check_t, pop_r * item.check_t), fill_b.Get());
                }
                if (item.check_t > 0.35f && chk_w) {
                    rt->DrawLine(D2D1::Point2F(cc.x - 3.1f, cc.y + 0.2f), D2D1::Point2F(cc.x - 0.8f, cc.y + 2.7f), chk_w.Get(), 1.6f);
                    rt->DrawLine(D2D1::Point2F(cc.x - 0.8f, cc.y + 2.7f), D2D1::Point2F(cc.x + 3.5f, cc.y - 2.5f), chk_w.Get(), 1.6f);
                }

                // Task label with smooth progressive strikethrough wipe.
                const float text_bright = 0.98f - 0.45f * item.strike_t;
                ComPtr<ID2D1SolidColorBrush> tb;
                rt->CreateSolidColorBrush(D2D1::ColorF(text_bright, text_bright, text_bright + 0.01f, row_alpha), &tb);
                const D2D1_RECT_F text_r = D2D1::RectF(rx0 + 25.0f + slide_x, cur_y, rx1 - 20.0f + slide_x, cur_y + row_h - 4.0f);
                if (notch_sub_fmt_ && tb) {
                    rt->DrawText(item.text.c_str(), static_cast<UINT32>(item.text.size()), notch_sub_fmt_.Get(), text_r, tb.Get());
                }
                if (item.strike_t > 0.02f && tb) {
                    ComPtr<IDWriteTextLayout> tl;
                    if (SUCCEEDED(app_.graphics().dwrite_factory()->CreateTextLayout(
                            item.text.c_str(), static_cast<UINT32>(item.text.size()), notch_sub_fmt_.Get(),
                            text_r.right - text_r.left, 24.0f, &tl))) {
                        DWRITE_TEXT_METRICS tm{};
                        if (SUCCEEDED(tl->GetMetrics(&tm))) {
                            const float full_w = std::min(text_r.right - text_r.left, tm.width);
                            const float strike_y = cur_y + row_h * 0.5f - 1.5f;
                            rt->DrawLine(
                                D2D1::Point2F(text_r.left, strike_y),
                                D2D1::Point2F(text_r.left + full_w * ease_out_expo(item.strike_t), strike_y),
                                tb.Get(), 1.2f);
                        }
                    }
                }

                if (row_hover) {
                    ComPtr<ID2D1SolidColorBrush> xb;
                    if (SUCCEEDED(rt->CreateSolidColorBrush(D2D1::ColorF(0.75f, 0.77f, 0.82f, row_alpha), &xb))) {
                        const D2D1_POINT_2F dc = D2D1::Point2F((del_r.left + del_r.right) * 0.5f, cur_y + row_h * 0.5f - 1.5f);
                        rt->DrawLine(D2D1::Point2F(dc.x - 3.4f, dc.y - 3.4f), D2D1::Point2F(dc.x + 3.4f, dc.y + 3.4f), xb.Get(), 1.4f);
                        rt->DrawLine(D2D1::Point2F(dc.x + 3.4f, dc.y - 3.4f), D2D1::Point2F(dc.x - 3.4f, dc.y + 3.4f), xb.Get(), 1.4f);
                    }
                }
            }

            cur_y += row_h;
        }
        rt->PopAxisAlignedClip();
    }

    // Bottom inline iOS "Add a task…" pill input bar.
    cal_input_rect_ = D2D1::RectF(rx0, bot_y - 30.0f, rx1, bot_y);
    if (pill_b) {
        rt->FillRoundedRectangle(D2D1::RoundedRect(cal_input_rect_, 11.0f, 11.0f), pill_b.Get());
    }
    if (cal_input_focused_ && ios_red) {
        rt->DrawRoundedRectangle(D2D1::RoundedRect(cal_input_rect_, 11.0f, 11.0f), ios_red.Get(), 1.2f);
    }

    const D2D1_RECT_F inp_text_r = D2D1::RectF(cal_input_rect_.left + 11.0f, cal_input_rect_.top, cal_input_rect_.right - 10.0f, cal_input_rect_.bottom);
    if (notch_sub_fmt_) {
        if (cal_input_text_.empty() && !cal_input_focused_) {
            if (t_dim) rt->DrawText(L"+  Add a task…", 14, notch_sub_fmt_.Get(), inp_text_r, t_dim.Get());
        } else {
            std::wstring display = cal_input_text_;
            if (cal_input_focused_ && ((GetTickCount64() / 500) % 2 == 0)) {
                display.push_back(L'|');
            }
            if (t_pri) rt->DrawText(display.c_str(), static_cast<UINT32>(display.size()), notch_sub_fmt_.Get(), inp_text_r, t_pri.Get());
        }
    }
}

bool TopBar::handle_calendar_click(float lx, float ly) {
    if (!calendar_widget_ || visual_zone_ != BarZone::Calendar) return false;

    if (pt_in_rect(lx, ly, cal_prev_rect_)) {
        calendar_widget_->prev_month();
        return true;
    }
    if (pt_in_rect(lx, ly, cal_next_rect_)) {
        calendar_widget_->next_month();
        return true;
    }
    if (pt_in_rect(lx, ly, cal_today_rect_)) {
        calendar_widget_->go_to_today();
        cal_scroll_offset_ = 0;
        sync_calendar_anim_items(false);
        cal_tasks_animating_ = true;
        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        cal_anim_last_qpc_ = now.QuadPart;
        begin_high_res_timer();
        return true;
    }
    if (pt_in_rect(lx, ly, cal_add_btn_rect_) || pt_in_rect(lx, ly, cal_input_rect_)) {
        cal_input_focused_ = true;
        cal_caret_tick_ = GetTickCount64();
        return true;
    }

    // Animated task row toggle / delete.
    const CalendarDateKey sel = calendar_widget_->selected_date();
    for (size_t i = 0; i < cal_task_row_rects_.size(); ++i) {
        const size_t model_idx = cal_task_model_indices_[i];
        if (pt_in_rect(lx, ly, cal_task_del_rects_[i])) {
            calendar_widget_->delete_task(sel, model_idx);
            // Trigger smooth slide-out & collapse animation on the deleted item and shift model indices.
            for (auto& a : cal_anim_items_) {
                if (!a.exiting && a.model_index == model_idx) {
                    a.exiting = true;
                    a.exit_t = 0.0f;
                } else if (!a.exiting && a.model_index > model_idx) {
                    --a.model_index;
                }
            }
            cal_tasks_animating_ = true;
            LARGE_INTEGER now{};
            QueryPerformanceCounter(&now);
            cal_anim_last_qpc_ = now.QuadPart;
            begin_high_res_timer();
            render_bar();
            return true;
        }
        if (pt_in_rect(lx, ly, cal_task_row_rects_[i])) {
            calendar_widget_->toggle_task(sel, model_idx);
            for (auto& a : cal_anim_items_) {
                if (!a.exiting && a.model_index == model_idx) {
                    a.done = !a.done;
                    break;
                }
            }
            cal_tasks_animating_ = true;
            LARGE_INTEGER now{};
            QueryPerformanceCounter(&now);
            cal_anim_last_qpc_ = now.QuadPart;
            begin_high_res_timer();
            render_bar();
            return true;
        }
    }

    // Day grid click.
    const float gx = cal_grid_origin_.left;
    const float gy = cal_grid_origin_.top;
    const float cw = cal_grid_origin_.right;
    const float ch = cal_grid_origin_.bottom;
    if (cw > 1.0f && ch > 1.0f && lx >= gx && lx < gx + cw * 7.0f && ly >= gy && ly < gy + ch * 6.0f) {
        const int col = static_cast<int>((lx - gx) / cw);
        const int row = static_cast<int>((ly - gy) / ch);
        const int first = CalendarWidget::first_weekday_of_month(calendar_widget_->view_year(), calendar_widget_->view_month());
        const int dim = CalendarWidget::days_in_month(calendar_widget_->view_year(), calendar_widget_->view_month());
        const int day = row * 7 + col - first + 1;
        if (day >= 1 && day <= dim) {
            calendar_widget_->select_date({ calendar_widget_->view_year(), calendar_widget_->view_month(), day });
            cal_scroll_offset_ = 0;
            cal_input_focused_ = false;
            sync_calendar_anim_items(false);
            if (!cal_anim_items_.empty()) {
                cal_tasks_animating_ = true;
                LARGE_INTEGER now{};
                QueryPerformanceCounter(&now);
                cal_anim_last_qpc_ = now.QuadPart;
                begin_high_res_timer();
            }
            return true;
        }
    }

    if (cal_input_focused_) {
        cal_input_focused_ = false;
        return true;
    }
    return false;
}

void TopBar::render_weather_notch(ID2D1RenderTarget* rt, float left, float width, float height, float alpha, float y_off) {
    ID2D1Factory* factory = app_.graphics().d2d_factory();
    const AccentPalette accent = get_accent_palette(app_.accent());

    const float pad_l = left + 20.0f;
    const float right_x = left + width - kEarRadius - 18.0f;
    const float top_y = 14.0f + y_off;

    ComPtr<ID2D1SolidColorBrush> t_pri, t_mut, t_dim, pill_b, acc_b;
    rt->CreateSolidColorBrush(D2D1::ColorF(0.98f, 0.98f, 0.99f, alpha), &t_pri);
    rt->CreateSolidColorBrush(D2D1::ColorF(0.70f, 0.72f, 0.78f, 0.85f * alpha), &t_mut);
    rt->CreateSolidColorBrush(D2D1::ColorF(0.50f, 0.52f, 0.58f, 0.70f * alpha), &t_dim);
    rt->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.075f * alpha), &pill_b);
    rt->CreateSolidColorBrush(D2D1::ColorF(accent.primary.r, accent.primary.g, accent.primary.b, alpha), &acc_b);

    // Top-right °C/°F pill & Refresh button.
    wx_refresh_rect_ = D2D1::RectF(right_x - 24.0f, top_y, right_x, top_y + 22.0f);
    wx_unit_rect_ = D2D1::RectF(right_x - 60.0f, top_y, right_x - 28.0f, top_y + 22.0f);
    if (pill_b) {
        rt->FillRoundedRectangle(D2D1::RoundedRect(wx_refresh_rect_, 11.0f, 11.0f), pill_b.Get());
        rt->FillRoundedRectangle(D2D1::RoundedRect(wx_unit_rect_, 11.0f, 11.0f), pill_b.Get());
    }
    if (notch_num_sm_fmt_ && t_pri) {
        rt->DrawText(weather_fahrenheit_ ? L"°F" : L"°C", 2, notch_num_sm_fmt_.Get(), wx_unit_rect_, t_pri.Get());
        rt->DrawText(L"↻", 1, notch_num_sm_fmt_.Get(), wx_refresh_rect_, t_pri.Get());
    }

    if (!weather_data_.valid) {
        const wchar_t* msg = weather_data_.fetching ? L"Fetching local weather…" : (weather_data_.error ? L"Offline — click ↻ to retry" : L"Loading weather…");
        if (notch_title_fmt_ && t_mut) {
            rt->DrawText(msg, static_cast<UINT32>(wcslen(msg)), notch_title_fmt_.Get(),
                D2D1::RectF(pad_l, height * 0.5f - 14.0f + y_off, right_x, height * 0.5f + 14.0f + y_off), t_mut.Get());
        }
        return;
    }

    // City + Big bold temp + Condition + H/L.
    if (notch_badge_fmt_ && t_mut) {
        rt->DrawText(weather_data_.city.c_str(), static_cast<UINT32>(weather_data_.city.size()), notch_badge_fmt_.Get(),
            D2D1::RectF(pad_l, top_y, right_x - 70.0f, top_y + 18.0f), t_mut.Get());
    }

    const int disp_temp = static_cast<int>(std::lround(WeatherService::format_temp(weather_data_.temp_c, weather_fahrenheit_)));
    const int disp_hi = static_cast<int>(std::lround(WeatherService::format_temp(weather_data_.high_c, weather_fahrenheit_)));
    const int disp_lo = static_cast<int>(std::lround(WeatherService::format_temp(weather_data_.low_c, weather_fahrenheit_)));
    const int disp_fl = static_cast<int>(std::lround(WeatherService::format_temp(weather_data_.feels_like_c, weather_fahrenheit_)));
    const std::wstring temp_str = std::to_wstring(disp_temp) + L"°";
    const std::wstring cond = WeatherService::condition_text(weather_data_.wmo_code);

    if (notch_hero_fmt_ && t_pri) {
        rt->DrawText(temp_str.c_str(), static_cast<UINT32>(temp_str.size()), notch_hero_fmt_.Get(),
            D2D1::RectF(pad_l, top_y + 14.0f, pad_l + 98.0f, top_y + 66.0f), t_pri.Get());
    }
    if (notch_sub_fmt_ && t_pri) {
        rt->DrawText(cond.c_str(), static_cast<UINT32>(cond.size()), notch_sub_fmt_.Get(),
            D2D1::RectF(pad_l + 98.0f, top_y + 24.0f, right_x - 86.0f, top_y + 44.0f), t_pri.Get());
    }
    std::array<wchar_t, 48> hl_buf{};
    swprintf_s(hl_buf.data(), hl_buf.size(), L"H: %d°   L: %d°", disp_hi, disp_lo);
    if (notch_badge_fmt_ && t_mut) {
        rt->DrawText(hl_buf.data(), static_cast<UINT32>(wcslen(hl_buf.data())), notch_badge_fmt_.Get(),
            D2D1::RectF(pad_l + 98.0f, top_y + 42.0f, right_x - 86.0f, top_y + 58.0f), t_mut.Get());
    }

    // Crisp large vector weather icon on the right.
    draw_weather_icon(rt, factory, D2D1::Point2F(right_x - 36.0f, top_y + 48.0f), 2.55f, weather_data_.wmo_code, weather_data_.is_day, alpha);

    // 3 compact metric pills (Feels Like · Humidity · Wind).
    const float pill_y = top_y + 72.0f;
    const float pill_w = (right_x - pad_l - 12.0f) / 3.0f;
    std::array<wchar_t, 32> b0{}, b1{}, b2{};
    swprintf_s(b0.data(), b0.size(), L"Feels %d°", disp_fl);
    swprintf_s(b1.data(), b1.size(), L"Humidity %d%%", weather_data_.humidity);
    swprintf_s(b2.data(), b2.size(), L"Wind %.0f km/h", weather_data_.wind_kmh);
    const wchar_t* labels[3] = { b0.data(), b1.data(), b2.data() };
    for (int i = 0; i < 3; ++i) {
        const D2D1_RECT_F pr = D2D1::RectF(pad_l + i * (pill_w + 6.0f), pill_y, pad_l + i * (pill_w + 6.0f) + pill_w, pill_y + 22.0f);
        if (pill_b) rt->FillRoundedRectangle(D2D1::RoundedRect(pr, 9.0f, 9.0f), pill_b.Get());
        if (notch_num_sm_fmt_ && t_mut) {
            rt->DrawText(labels[i], static_cast<UINT32>(wcslen(labels[i])), notch_num_sm_fmt_.Get(), pr, t_mut.Get());
        }
    }

    // Next 5 hours mini forecast strip.
    if (!weather_data_.hourly.empty()) {
        const float fy = pill_y + 30.0f;
        const size_t n = std::min<size_t>(5, weather_data_.hourly.size());
        const float fw = (right_x - pad_l) / static_cast<float>(n);
        for (size_t i = 0; i < n; ++i) {
            const auto& hf = weather_data_.hourly[i];
            const float cx = pad_l + (static_cast<float>(i) + 0.5f) * fw;
            const int h12 = hf.hour % 12 == 0 ? 12 : hf.hour % 12;
            std::array<wchar_t, 16> hbuf{};
            swprintf_s(hbuf.data(), hbuf.size(), L"%d%s", h12, hf.hour >= 12 ? L"p" : L"a");
            if (notch_num_sm_fmt_ && t_dim) {
                rt->DrawText(hbuf.data(), static_cast<UINT32>(wcslen(hbuf.data())), notch_num_sm_fmt_.Get(),
                    D2D1::RectF(cx - 24.0f, fy, cx + 24.0f, fy + 14.0f), t_dim.Get());
            }
            const bool h_day = (hf.hour >= 6 && hf.hour < 19);
            draw_weather_icon(rt, factory, D2D1::Point2F(cx, fy + 25.0f), 1.05f, hf.wmo_code, h_day, alpha);
            const std::wstring ht = std::to_wstring(static_cast<int>(std::lround(WeatherService::format_temp(hf.temp_c, weather_fahrenheit_)))) + L"°";
            if (notch_num_sm_fmt_ && t_pri) {
                rt->DrawText(ht.c_str(), static_cast<UINT32>(ht.size()), notch_num_sm_fmt_.Get(),
                    D2D1::RectF(cx - 24.0f, fy + 36.0f, cx + 24.0f, fy + 50.0f), t_pri.Get());
            }
        }
    }
}

bool TopBar::handle_weather_click(float lx, float ly) {
    if (visual_zone_ != BarZone::Weather) return false;
    if (pt_in_rect(lx, ly, wx_refresh_rect_)) {
        weather_service_.refresh_now();
        return true;
    }
    if (pt_in_rect(lx, ly, wx_unit_rect_)) {
        weather_fahrenheit_ = !weather_fahrenheit_;
        app_.config().set_bool(L"weather", L"fahrenheit", weather_fahrenheit_);
        render_bar();
        return true;
    }
    return false;
}

void TopBar::render_volume_notch(ID2D1RenderTarget* rt, float left, float width, float height, float alpha, float y_off) {
    ID2D1Factory* factory = app_.graphics().d2d_factory();
    const AccentPalette accent = get_accent_palette(app_.accent());

    const float pad_l = left + kEarRadius + 18.0f;
    const float right_x = left + width - 18.0f;
    const float top_y = 14.0f + y_off;

    ComPtr<ID2D1SolidColorBrush> t_pri, t_mut, t_dim, pill_b, track_b, fill_b, thumb_b, div_b;
    rt->CreateSolidColorBrush(D2D1::ColorF(0.98f, 0.98f, 0.99f, alpha), &t_pri);
    rt->CreateSolidColorBrush(D2D1::ColorF(0.68f, 0.70f, 0.76f, 0.85f * alpha), &t_mut);
    rt->CreateSolidColorBrush(D2D1::ColorF(0.45f, 0.47f, 0.52f, 0.72f * alpha), &t_dim);
    rt->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.08f * alpha), &pill_b);
    rt->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.14f * alpha), &track_b);
    rt->CreateSolidColorBrush(D2D1::ColorF(accent.primary.r, accent.primary.g, accent.primary.b, alpha), &fill_b);
    rt->CreateSolidColorBrush(D2D1::ColorF(0.99f, 0.99f, 1.0f, alpha), &thumb_b);
    rt->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.08f * alpha), &div_b);

    // Master Sound header + output device subtitle.
    if (notch_title_fmt_ && t_pri) {
        rt->DrawText(L"Sound", 5, notch_title_fmt_.Get(), D2D1::RectF(pad_l, top_y, right_x - 50.0f, top_y + 22.0f), t_pri.Get());
    }
    std::array<wchar_t, 16> mstr{};
    swprintf_s(mstr.data(), mstr.size(), master_muted_ ? L"Muted" : L"%d%%", static_cast<int>(std::lround(master_vol_ * 100.0f)));
    if (notch_right_fmt_ && (master_muted_ ? t_mut : t_pri)) {
        rt->DrawText(mstr.data(), static_cast<UINT32>(wcslen(mstr.data())), notch_right_fmt_.Get(),
            D2D1::RectF(right_x - 60.0f, top_y + 2.0f, right_x, top_y + 22.0f), master_muted_ ? t_mut.Get() : t_pri.Get());
    }

    // Master mute circle + wide draggable slider.
    vol_master_mute_rect_ = D2D1::RectF(pad_l, top_y + 27.0f, pad_l + 30.0f, top_y + 57.0f);
    if (pill_b) {
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(pad_l + 15.0f, top_y + 42.0f), 15.0f, 15.0f), pill_b.Get());
    }
    draw_speaker_icon(rt, factory, D2D1::Point2F(pad_l + 15.0f, top_y + 42.0f), master_vol_, master_muted_, alpha, false);

    vol_master_slider_rect_ = D2D1::RectF(pad_l + 42.0f, top_y + 32.0f, right_x - 6.0f, top_y + 52.0f);
    const float m_cy = top_y + 42.0f;
    const float m_w = vol_master_slider_rect_.right - vol_master_slider_rect_.left;
    const float m_frac = master_muted_ ? 0.0f : std::clamp(master_vol_, 0.0f, 1.0f);
    if (track_b) {
        rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(vol_master_slider_rect_.left, m_cy - 3.5f, vol_master_slider_rect_.right, m_cy + 3.5f), 3.5f, 3.5f), track_b.Get());
    }
    if (fill_b && m_frac > 0.005f) {
        rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(vol_master_slider_rect_.left, m_cy - 3.5f, vol_master_slider_rect_.left + m_w * m_frac, m_cy + 3.5f), 3.5f, 3.5f), fill_b.Get());
    }
    if (thumb_b) {
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(vol_master_slider_rect_.left + m_w * m_frac, m_cy), 7.2f, 7.2f), thumb_b.Get());
    }

    if (notch_badge_fmt_ && t_dim) {
        rt->DrawText(audio_device_name_.c_str(), static_cast<UINT32>(audio_device_name_.size()), notch_badge_fmt_.Get(),
            D2D1::RectF(pad_l + 2.0f, top_y + 60.0f, right_x, top_y + 76.0f), t_dim.Get());
    }

    // Hairline divider -> VOLUME MIXER.
    const float div_y = top_y + 82.0f;
    if (div_b) rt->DrawLine(D2D1::Point2F(pad_l, div_y), D2D1::Point2F(right_x, div_y), div_b.Get(), 1.0f);
    if (notch_badge_fmt_ && t_mut) {
        rt->DrawText(L"VOLUME MIXER", 12, notch_badge_fmt_.Get(), D2D1::RectF(pad_l, div_y + 8.0f, right_x, div_y + 24.0f), t_mut.Get());
    }

    vol_app_mute_rects_.clear();
    vol_app_slider_rects_.clear();
    vol_app_session_ids_.clear();

    const float list_top = div_y + 30.0f;
    const float row_h = 38.0f;
    constexpr int kMaxApps = 4;

    if (audio_sessions_.empty()) {
        if (notch_sub_fmt_ && t_dim) {
            rt->DrawText(L"No active app audio streams", 27, notch_sub_fmt_.Get(),
                D2D1::RectF(pad_l, list_top + 40.0f, right_x, list_top + 64.0f), t_dim.Get());
        }
        return;
    }

    const int total = static_cast<int>(audio_sessions_.size());
    audio_scroll_offset_ = std::clamp(audio_scroll_offset_, 0, std::max(0, total - kMaxApps));

    for (int i = 0; i < kMaxApps && (audio_scroll_offset_ + i) < total; ++i) {
        const auto& s = audio_sessions_[static_cast<size_t>(audio_scroll_offset_ + i)];
        const float ry = list_top + i * row_h;

        if (notch_sub_fmt_ && t_pri) {
            rt->DrawText(s.name.c_str(), static_cast<UINT32>(s.name.size()), notch_sub_fmt_.Get(),
                D2D1::RectF(pad_l + 28.0f, ry, right_x - 42.0f, ry + 16.0f), t_pri.Get());
        }
        std::array<wchar_t, 16> pbuf{};
        swprintf_s(pbuf.data(), pbuf.size(), s.muted ? L"Mute" : L"%d%%", static_cast<int>(std::lround(s.volume * 100.0f)));
        if (notch_right_fmt_ && t_mut) {
            rt->DrawText(pbuf.data(), static_cast<UINT32>(wcslen(pbuf.data())), notch_right_fmt_.Get(),
                D2D1::RectF(right_x - 46.0f, ry, right_x, ry + 16.0f), t_mut.Get());
        }

        const D2D1_RECT_F mute_r = D2D1::RectF(pad_l, ry + 2.0f, pad_l + 24.0f, ry + 28.0f);
        draw_speaker_icon(rt, factory, D2D1::Point2F(pad_l + 10.0f, ry + 15.0f), s.volume, s.muted, alpha, true);

        const D2D1_RECT_F sl_r = D2D1::RectF(pad_l + 28.0f, ry + 16.0f, right_x - 4.0f, ry + 32.0f);
        const float scy = ry + 24.0f;
        const float sw = sl_r.right - sl_r.left;
        const float sf = s.muted ? 0.0f : std::clamp(s.volume, 0.0f, 1.0f);
        if (track_b) {
            rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(sl_r.left, scy - 2.5f, sl_r.right, scy + 2.5f), 2.5f, 2.5f), track_b.Get());
        }
        if (t_pri && sf > 0.005f) {
            rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(sl_r.left, scy - 2.5f, sl_r.left + sw * sf, scy + 2.5f), 2.5f, 2.5f), t_pri.Get());
        }
        if (thumb_b) {
            rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(sl_r.left + sw * sf, scy), 5.2f, 5.2f), thumb_b.Get());
        }

        vol_app_mute_rects_.push_back(mute_r);
        vol_app_slider_rects_.push_back(sl_r);
        vol_app_session_ids_.push_back(s.id);
    }

    (void)height;
}

bool TopBar::handle_volume_down(float lx, float ly) {
    if (visual_zone_ != BarZone::Volume) return false;

    if (pt_in_rect(lx, ly, vol_master_mute_rect_)) {
        master_muted_ = !master_muted_;
        audio_mixer_.set_master_muted(master_muted_);
        render_bar();
        return true;
    }
    if (pt_in_rect(lx, ly, vol_master_slider_rect_)) {
        vol_dragging_target_ = -1;
        handle_volume_drag(lx);
        return true;
    }
    for (size_t i = 0; i < vol_app_mute_rects_.size(); ++i) {
        if (pt_in_rect(lx, ly, vol_app_mute_rects_[i])) {
            const size_t idx = static_cast<size_t>(audio_scroll_offset_) + i;
            if (idx < audio_sessions_.size()) {
                audio_sessions_[idx].muted = !audio_sessions_[idx].muted;
                audio_mixer_.set_app_muted(audio_sessions_[idx].id, audio_sessions_[idx].muted);
            }
            return true;
        }
        if (pt_in_rect(lx, ly, vol_app_slider_rects_[i])) {
            vol_dragging_target_ = static_cast<int>(i);
            handle_volume_drag(lx);
            return true;
        }
    }
    return false;
}

void TopBar::handle_volume_drag(float lx) {
    if (vol_dragging_target_ == -1) {
        const float w = vol_master_slider_rect_.right - vol_master_slider_rect_.left;
        if (w <= 1.0f) return;
        const float frac = std::clamp((lx - vol_master_slider_rect_.left) / w, 0.0f, 1.0f);
        master_vol_ = frac;
        if (frac > 0.005f) master_muted_ = false;
        audio_mixer_.set_master_volume(frac);
        render_bar();
    } else if (vol_dragging_target_ >= 0 && static_cast<size_t>(vol_dragging_target_) < vol_app_slider_rects_.size()) {
        const size_t ui_i = static_cast<size_t>(vol_dragging_target_);
        const size_t idx = static_cast<size_t>(audio_scroll_offset_) + ui_i;
        if (idx >= audio_sessions_.size()) return;
        const float w = vol_app_slider_rects_[ui_i].right - vol_app_slider_rects_[ui_i].left;
        if (w <= 1.0f) return;
        const float frac = std::clamp((lx - vol_app_slider_rects_[ui_i].left) / w, 0.0f, 1.0f);
        audio_sessions_[idx].volume = frac;
        if (frac > 0.005f) audio_sessions_[idx].muted = false;
        audio_mixer_.set_app_volume(audio_sessions_[idx].id, frac);
    }
}

void TopBar::render_battery_notch(ID2D1RenderTarget* rt, float left, float width, float height, float alpha, float y_off) {
    ID2D1Factory* factory = app_.graphics().d2d_factory();
    const float pad_l = left + kEarRadius + 20.0f;
    const float right_x = left + width - 20.0f;
    const float cy = height * 0.5f + y_off;

    ComPtr<ID2D1SolidColorBrush> t_pri, t_mut, badge_bg, badge_fg;
    rt->CreateSolidColorBrush(D2D1::ColorF(0.98f, 0.98f, 0.99f, alpha), &t_pri);
    rt->CreateSolidColorBrush(D2D1::ColorF(0.68f, 0.70f, 0.76f, 0.85f * alpha), &t_mut);
    rt->CreateSolidColorBrush(D2D1::ColorF(1.0f, 0.72f, 0.14f, 0.22f * alpha), &badge_bg);
    rt->CreateSolidColorBrush(D2D1::ColorF(1.0f, 0.76f, 0.20f, alpha), &badge_fg);

    D2D1_COLOR_F bat_col = D2D1::ColorF(0.20f, 0.88f, 0.48f, alpha);
    if (!bat_charging_ && bat_pct_ <= 15) bat_col = D2D1::ColorF(1.00f, 0.27f, 0.23f, alpha);
    else if (!bat_charging_ && bat_pct_ <= 30) bat_col = D2D1::ColorF(1.00f, 0.78f, 0.16f, alpha);

    std::array<wchar_t, 16> pstr{};
    swprintf_s(pstr.data(), pstr.size(), L"%d%%", bat_pct_);
    if (notch_hero_fmt_ && t_pri) {
        rt->DrawText(pstr.data(), static_cast<UINT32>(wcslen(pstr.data())), notch_hero_fmt_.Get(),
            D2D1::RectF(pad_l, cy - 38.0f, pad_l + 115.0f, cy + 12.0f), t_pri.Get());
    }
    draw_battery_glyph(rt, factory, D2D1::Point2F(right_x - 16.0f, cy - 16.0f), bat_pct_, bat_charging_, alpha);

    GraphicsContext::draw_progress_bar(
        rt,
        D2D1::RectF(pad_l, cy + 14.0f, right_x, cy + 21.0f),
        static_cast<float>(bat_pct_) / 100.0f,
        bat_col,
        D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.12f * alpha));

    const std::wstring rem = format_battery_remaining(bat_life_sec_, bat_charging_, bat_pct_);
    if (notch_badge_fmt_ && t_mut) {
        rt->DrawText(rem.c_str(), static_cast<UINT32>(rem.size()), notch_badge_fmt_.Get(),
            D2D1::RectF(pad_l, cy + 26.0f, right_x - (bat_saver_ ? 86.0f : 0.0f), cy + 44.0f), t_mut.Get());
    }
    if (bat_saver_ && badge_bg && badge_fg && notch_num_sm_fmt_) {
        const D2D1_RECT_F sr = D2D1::RectF(right_x - 82.0f, cy + 26.0f, right_x, cy + 43.0f);
        rt->FillRoundedRectangle(D2D1::RoundedRect(sr, 8.5f, 8.5f), badge_bg.Get());
        rt->DrawText(L"Energy Saver", 12, notch_num_sm_fmt_.Get(), sr, badge_fg.Get());
    }
}

bool TopBar::render_notch() {
    if (!popover_hwnd_ || !notch_visible_) return false;
    if (!ensure_surface(pop_dc_, pop_bmp_, pop_old_bmp_, pop_rt_, pop_surf_w_, pop_surf_h_, notch_wnd_w_, notch_wnd_h_)) {
        return false;
    }

    const RECT bind_r{ 0, 0, static_cast<LONG>(notch_wnd_w_), static_cast<LONG>(notch_wnd_h_) };
    if (FAILED(pop_rt_->BindDC(pop_dc_, &bind_r))) return false;

    const float scale = static_cast<float>(dpi_) / 96.0f;
    const float max_w = static_cast<float>(notch_wnd_w_) / scale;
    const float wnd_left_log = static_cast<float>(notch_wnd_x_ - bar_x_) / scale;
    const float draw_left = std::clamp(cur_left_ - wnd_left_log, 0.0f, max_w - 40.0f);
    const float draw_right = std::clamp(cur_right_ - wnd_left_log, draw_left + 40.0f, max_w);
    const float draw_w = draw_right - draw_left;
    const float draw_h = std::clamp(cur_h_, 2.0f, static_cast<float>(notch_wnd_h_) / scale - 1.0f);

    const bool flush_l = (visual_zone_ == BarZone::Media || visual_zone_ == BarZone::Weather);
    const bool flush_r = (visual_zone_ == BarZone::Stats || visual_zone_ == BarZone::Volume || visual_zone_ == BarZone::Battery);

    ID2D1Factory* factory = app_.graphics().d2d_factory();
    if (visual_zone_ == BarZone::Media) {
        update_notch_art(pop_rt_.Get());
    }

    pop_rt_->SetDpi(static_cast<float>(dpi_), static_cast<float>(dpi_));
    pop_rt_->BeginDraw();
    pop_rt_->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));

    // Exact SAME pitch-black color & hairline as the bar so both read as one single piece of hardware.
    const D2D1_COLOR_F* glow = (visual_zone_ == BarZone::Media && has_art_glow_) ? &art_glow_color_ : nullptr;
    const float glow_amt = (visual_zone_ == BarZone::Media && media_widget_ && media_widget_->is_playing()) ? 0.22f : 0.10f;

    GraphicsContext::draw_notch_drawer(
        pop_rt_.Get(),
        factory,
        draw_left,
        draw_w,
        draw_h,
        kEarRadius,
        kBotRadius,
        flush_l,
        flush_r,
        kUnifiedBarColor,
        kUnifiedEdgeColor,
        glow,
        glow_amt);

    // Content fades and settles smoothly right after the drawer clears the top edge.
    const float content_alpha = std::clamp((open_t_ - 0.20f) / 0.72f, 0.0f, 1.0f) * std::clamp(content_t_, 0.0f, 1.0f);
    const float y_off = (1.0f - ease_out_expo(content_t_)) * -6.0f;

    if (content_alpha > 0.02f && draw_h > 64.0f) {
        if (visual_zone_ == BarZone::Media) {
            render_media_notch(pop_rt_.Get(), draw_left, draw_w, draw_h, content_alpha, y_off);
        } else if (visual_zone_ == BarZone::Calendar) {
            render_calendar_notch(pop_rt_.Get(), draw_left, draw_w, draw_h, content_alpha, y_off);
        } else if (visual_zone_ == BarZone::Weather) {
            render_weather_notch(pop_rt_.Get(), draw_left, draw_w, draw_h, content_alpha, y_off);
        } else if (visual_zone_ == BarZone::Clock) {
            render_clock_notch(pop_rt_.Get(), draw_left, draw_w, draw_h, content_alpha, y_off);
        } else if (visual_zone_ == BarZone::Stats) {
            render_stats_notch(pop_rt_.Get(), draw_left, draw_w, draw_h, content_alpha, y_off);
        } else if (visual_zone_ == BarZone::Volume) {
            render_volume_notch(pop_rt_.Get(), draw_left, draw_w, draw_h, content_alpha, y_off);
        } else if (visual_zone_ == BarZone::Battery) {
            render_battery_notch(pop_rt_.Get(), draw_left, draw_w, draw_h, content_alpha, y_off);
        }
    }

    const HRESULT hr = pop_rt_->EndDraw();
    if (FAILED(hr)) return false;

    POINT dst{ notch_wnd_x_, notch_wnd_y_ };
    POINT src{ 0, 0 };
    SIZE sz{ static_cast<LONG>(notch_wnd_w_), static_cast<LONG>(notch_wnd_h_) };
    BLENDFUNCTION blend{};
    blend.BlendOp = AC_SRC_OVER;
    blend.SourceConstantAlpha = static_cast<BYTE>(std::clamp(app_.opacity(), 0.45f, 1.0f) * 255.0f);
    blend.AlphaFormat = AC_SRC_ALPHA;
    return UpdateLayeredWindow(popover_hwnd_, nullptr, &dst, &sz, pop_dc_, &src, 0, &blend, ULW_ALPHA) != FALSE;
}

TopBar::NotchBtn TopBar::hit_test_media_btn(float lx, float ly) const {
    if (visual_zone_ != BarZone::Media || notch_closing_ || open_t_ < 0.5f) return NotchBtn::None;
    auto hit = [lx, ly](D2D1_POINT_2F c, float r) {
        const float dx = lx - c.x;
        const float dy = ly - c.y;
        return dx * dx + dy * dy <= r * r;
    };
    if (hit(play_btn_c_, 18.0f)) return NotchBtn::PlayPause;
    if (hit(prev_btn_c_, 15.0f)) return NotchBtn::Prev;
    if (hit(next_btn_c_, 15.0f)) return NotchBtn::Next;
    return NotchBtn::None;
}

void TopBar::show_brand_menu() {
    std::vector<ObsidianMenuItem> widgets_sub = {
        ObsidianMenuItem::make_action(BM_SHOW_MEDIA,   L"Music (Now Playing)",      app_.bar_show_media()),
        ObsidianMenuItem::make_action(BM_SHOW_WEATHER, L"Weather",                  app_.bar_show_weather()),
        ObsidianMenuItem::make_action(BM_SHOW_STATS,   L"System Stats (CPU / RAM)", app_.bar_show_stats()),
        ObsidianMenuItem::make_action(BM_SHOW_VOLUME,  L"Volume & Mixer",           app_.bar_show_volume()),
        ObsidianMenuItem::make_action(BM_SHOW_BATTERY, L"Battery",                  app_.bar_show_battery()),
    };

    std::vector<ObsidianMenuItem> accent_sub;
    for (int i = 0; i < 5; ++i) {
        const auto preset = static_cast<AccentPreset>(i);
        const AccentPalette pal = get_accent_palette(preset);
        accent_sub.push_back(ObsidianMenuItem::make_swatch(BM_ACCENT_BASE + i, pal.name, pal.primary, preset == app_.accent()));
    }

    const int op_pct = static_cast<int>(std::lround(app_.opacity() * 100.0f));
    std::vector<ObsidianMenuItem> opacity_sub = {
        ObsidianMenuItem::make_action(BM_OPACITY_75,  L"75%",  op_pct <= 80),
        ObsidianMenuItem::make_action(BM_OPACITY_90,  L"90%",  op_pct > 80 && op_pct <= 95),
        ObsidianMenuItem::make_action(BM_OPACITY_100, L"100%", op_pct > 95),
    };

    std::vector<ObsidianMenuItem> items = {
        ObsidianMenuItem::make_submenu(L"Bar Widgets", std::move(widgets_sub)),
        ObsidianMenuItem::make_separator(),
        ObsidianMenuItem::make_action(BM_RESERVE_SPACE, L"Reserve Top Space",  app_.reserve_top_space()),
        ObsidianMenuItem::make_action(BM_PAUSE_FS,      L"Hide on Fullscreen", app_.pause_on_fullscreen()),
        ObsidianMenuItem::make_separator(),
        ObsidianMenuItem::make_submenu(L"Accent Color", std::move(accent_sub)),
        ObsidianMenuItem::make_submenu(L"Opacity",      std::move(opacity_sub)),
        ObsidianMenuItem::make_separator(),
        ObsidianMenuItem::make_action(BM_AUTOSTART,   L"Start with Windows", app_.start_with_windows()),
        ObsidianMenuItem::make_separator(),
        ObsidianMenuItem::make_action(BM_OPEN_CONFIG, L"Open Config File"),
        ObsidianMenuItem::make_action(BM_EXIT,        L"Exit", false, true),
    };

    const float scale = static_cast<float>(dpi_) / 96.0f;
    const POINT pt{
        bar_x_ + static_cast<int>(std::lround(zone_brand_.left * scale)),
        bar_y_ + static_cast<int>(bar_h_px_) + static_cast<int>(std::lround(4.0f * scale)),
    };

    const AccentPalette pal = get_accent_palette(app_.accent());
    const UINT cmd = show_obsidian_menu(bar_hwnd_, app_.graphics(), items, pt, pal.primary, false);

    if (cmd >= BM_ACCENT_BASE && cmd < BM_ACCENT_BASE + 5) {
        app_.set_accent(static_cast<AccentPreset>(cmd - BM_ACCENT_BASE));
        return;
    }

    switch (cmd) {
        case BM_SHOW_MEDIA:    app_.set_bar_show_media(!app_.bar_show_media()); break;
        case BM_SHOW_WEATHER:  app_.set_bar_show_weather(!app_.bar_show_weather()); break;
        case BM_SHOW_STATS:    app_.set_bar_show_stats(!app_.bar_show_stats()); break;
        case BM_SHOW_VOLUME:   app_.set_bar_show_volume(!app_.bar_show_volume()); break;
        case BM_SHOW_BATTERY:  app_.set_bar_show_battery(!app_.bar_show_battery()); break;
        case BM_RESERVE_SPACE: app_.set_reserve_top_space(!app_.reserve_top_space()); break;
        case BM_PAUSE_FS:      app_.set_pause_on_fullscreen(!app_.pause_on_fullscreen()); break;
        case BM_AUTOSTART:     app_.set_start_with_windows(!app_.start_with_windows()); break;
        case BM_OPACITY_75:    app_.set_opacity(0.75f); break;
        case BM_OPACITY_90:    app_.set_opacity(0.90f); break;
        case BM_OPACITY_100:   app_.set_opacity(1.00f); break;
        case BM_OPEN_CONFIG:
            ShellExecuteW(nullptr, L"open", app_.config().path().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            break;
        case BM_EXIT:          app_.quit(); break;
        default: break;
    }
}

void TopBar::show_popover_menu(POINT screen_pt) {
    IWidget* w = nullptr;
    if (visual_zone_ == BarZone::Clock) w = clock_widget_.get();
    else if (visual_zone_ == BarZone::Stats) w = stats_widget_.get();
    else if (visual_zone_ == BarZone::Media) w = media_widget_.get();
    if (!w) return;

    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    w->populate_menu(menu, kWidgetMenuCmdBase);
    if (GetMenuItemCount(menu) == 0) {
        DestroyMenu(menu);
        return;
    }
    const AccentPalette pal = get_accent_palette(app_.accent());
    const UINT cmd = show_obsidian_from_hmenu(popover_hwnd_, app_.graphics(), menu, screen_pt, pal.primary, false);
    DestroyMenu(menu);

    if (cmd >= kWidgetMenuCmdBase && cmd <= kWidgetMenuCmdMax) {
        if (w->on_menu_command(cmd - kWidgetMenuCmdBase, app_.widget_context())) {
            w->tick();
            render_notch();
            render_bar();
            reschedule_notch_timer();
        }
    }
}

LRESULT CALLBACK TopBar::bar_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    TopBar* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lparam);
        self = reinterpret_cast<TopBar*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->bar_hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<TopBar*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->handle_bar_msg(msg, wparam, lparam) : DefWindowProcW(hwnd, msg, wparam, lparam);
}

LRESULT CALLBACK TopBar::popover_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    TopBar* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lparam);
        self = reinterpret_cast<TopBar*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->popover_hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<TopBar*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->handle_popover_msg(msg, wparam, lparam) : DefWindowProcW(hwnd, msg, wparam, lparam);
}

LRESULT TopBar::handle_bar_msg(UINT msg, WPARAM wparam, LPARAM lparam) {
    if (msg == kWeatherUpdatedMsg) {
        weather_data_ = weather_service_.snapshot();
        if (app_.bar_show_weather()) render_bar();
        if (notch_visible_ && visual_zone_ == BarZone::Weather) {
            render_notch();
        }
        return 0;
    }

    if (msg == kMediaChangedMsg) {
        if (media_widget_ && media_widget_->tick()) {
            // Instantly sync bar chip transition & open media notch!
            if (app_.bar_show_media() || media_chip_visible_) render_bar();
            if (notch_visible_ && visual_zone_ == BarZone::Media) {
                render_notch();
            }
        }
        return 0;
    }

    if (appbar_callback_msg_ != 0 && msg == appbar_callback_msg_) {
        if (wparam == ABN_POSCHANGED && appbar_registered_) {
            position_appbar();
            ensure_on_top();
            render_bar();
        } else if (wparam == ABN_FULLSCREENAPP) {
            ensure_on_top();
        }
        return 0;
    }

    switch (msg) {
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;

        case WM_SYSCOMMAND:
            if ((wparam & 0xFFF0) == SC_MINIMIZE) return 0;
            break;

        case WM_WINDOWPOSCHANGING: {
            auto* wp = reinterpret_cast<WINDOWPOS*>(lparam);
            // Allow hiding when fullscreen, and allow yielding beneath Snipping Tool / system overlays.
            if (!hidden_for_fs_) {
                wp->flags &= ~SWP_HIDEWINDOW;
                if (!yielded_to_overlay_ && !(wp->flags & SWP_NOZORDER)) {
                    const HWND fg = GetForegroundWindow();
                    if (!is_snipping_or_system_overlay(fg, bar_hwnd_, popover_hwnd_)) {
                        wp->hwndInsertAfter = HWND_TOPMOST;
                    }
                }
            }
            return 0;
        }

        case WM_TIMER:
            if (wparam == kBarTimerId) {
                ensure_on_top();
                if (!hidden_for_fs_ && !app_.should_pause_updates()) {
                    if (clock_widget_) clock_widget_->tick();
                    if (stats_widget_) stats_widget_->tick();
                    if (media_widget_) media_widget_->tick();
                    if (calendar_widget_) calendar_widget_->tick();
                    sync_audio_state(notch_visible_ && visual_zone_ == BarZone::Volume);
                    SYSTEM_POWER_STATUS sps{};
                    if (GetSystemPowerStatus(&sps) && (sps.BatteryFlag & 128) == 0 && sps.BatteryLifePercent != 255) {
                        bat_present_ = true;
                        bat_pct_ = static_cast<int>(sps.BatteryLifePercent);
                        bat_charging_ = (sps.ACLineStatus == 1);
                        bat_saver_ = (sps.SystemStatusFlag == 1);
                        bat_life_sec_ = sps.BatteryLifeTime;
                    } else {
                        bat_present_ = false;
                    }
                    render_bar();
                    if (notch_visible_ && (visual_zone_ == BarZone::Volume || visual_zone_ == BarZone::Battery)) {
                        render_notch();
                    }
                }
                return 0;
            }
            if (wparam == kBarAnimTimerId) {
                step_bar_transition();
                return 0;
            }
            break;

        case WM_SETCURSOR:
            if (LOWORD(lparam) == HTCLIENT) {
                SetCursor(LoadCursorW(nullptr, hovered_zone_ != BarZone::None ? IDC_HAND : IDC_ARROW));
                return TRUE;
            }
            break;

        case WM_MOUSEMOVE: {
            if (!tracking_bar_leave_) {
                TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, bar_hwnd_, 0 };
                tracking_bar_leave_ = TrackMouseEvent(&tme) != FALSE;
            }
            const float scale = static_cast<float>(dpi_) / 96.0f;
            const float lx = static_cast<float>(GET_X_LPARAM(lparam)) / scale;
            const float ly = static_cast<float>(GET_Y_LPARAM(lparam)) / scale;
            const BarZone z = hit_test_zone(lx, ly);
            if (z != hovered_zone_) {
                hovered_zone_ = z;
                render_bar();
            }
            return 0;
        }

        case WM_MOUSELEAVE:
            tracking_bar_leave_ = false;
            if (hovered_zone_ != BarZone::None) {
                hovered_zone_ = BarZone::None;
                render_bar();
            }
            return 0;

        case WM_MOUSEWHEEL: {
            POINT pt{ GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam) };
            ScreenToClient(bar_hwnd_, &pt);
            const float scale = static_cast<float>(dpi_) / 96.0f;
            const float lx = static_cast<float>(pt.x) / scale;
            const float ly = static_cast<float>(pt.y) / scale;
            if (app_.bar_show_volume() && pt_in_rect(lx, ly, zone_volume_)) {
                const int delta = GET_WHEEL_DELTA_WPARAM(wparam);
                const float step = (delta > 0) ? 0.04f : -0.04f;
                master_vol_ = std::clamp(master_vol_ + step, 0.0f, 1.0f);
                if (master_vol_ > 0.005f) master_muted_ = false;
                audio_mixer_.set_master_volume(master_vol_);
                render_bar();
                if (notch_visible_ && visual_zone_ == BarZone::Volume) render_notch();
                return 0;
            }
            break;
        }

        case WM_LBUTTONUP: {
            const float scale = static_cast<float>(dpi_) / 96.0f;
            const float lx = static_cast<float>(GET_X_LPARAM(lparam)) / scale;
            const float ly = static_cast<float>(GET_Y_LPARAM(lparam)) / scale;
            open_popover(hit_test_zone(lx, ly));
            return 0;
        }

        case WM_RBUTTONUP:
            show_brand_menu();
            return 0;

        case WM_DISPLAYCHANGE:
            close_popover();
            refresh_layout();
            render_bar();
            return 0;

        case WM_DESTROY:
            KillTimer(bar_hwnd_, kBarTimerId);
            return 0;

        default:
            break;
    }
    return DefWindowProcW(bar_hwnd_, msg, wparam, lparam);
}

LRESULT TopBar::handle_popover_msg(UINT msg, WPARAM wparam, LPARAM lparam) {
    switch (msg) {
        case WM_ACTIVATE:
            if (LOWORD(wparam) == WA_INACTIVE) {
                const HWND new_fg = reinterpret_cast<HWND>(lparam);
                if (new_fg != bar_hwnd_) {
                    close_popover();
                }
            }
            return 0;

        case WM_KEYDOWN:
            if (wparam == VK_ESCAPE) {
                if (visual_zone_ == BarZone::Calendar && cal_input_focused_) {
                    cal_input_focused_ = false;
                    cal_input_text_.clear();
                    render_notch();
                    reschedule_notch_timer();
                    return 0;
                }
                close_popover();
                return 0;
            }
            if (visual_zone_ == BarZone::Calendar && cal_input_focused_) {
                if (wparam == VK_RETURN) {
                    if (!cal_input_text_.empty() && calendar_widget_) {
                        const CalendarDateKey sel = calendar_widget_->selected_date();
                        const std::wstring added = cal_input_text_;
                        calendar_widget_->add_task(sel, added);
                        const auto* list = calendar_widget_->tasks_for(sel);
                        if (list && !list->empty()) {
                            CalTaskAnimItem anim{};
                            anim.text = list->back().text;
                            anim.done = false;
                            anim.model_index = list->size() - 1;
                            anim.enter_t = 0.0f;
                            cal_anim_items_.push_back(std::move(anim));
                            cal_tasks_animating_ = true;
                            if (static_cast<int>(cal_anim_items_.size()) > 5) {
                                cal_scroll_offset_ = static_cast<int>(cal_anim_items_.size()) - 5;
                            }
                            LARGE_INTEGER qnow{};
                            QueryPerformanceCounter(&qnow);
                            cal_anim_last_qpc_ = qnow.QuadPart;
                            begin_high_res_timer();
                        }
                        cal_input_text_.clear();
                        render_notch();
                        reschedule_notch_timer();
                    }
                    return 0;
                }
                if (wparam == VK_BACK && !cal_input_text_.empty()) {
                    cal_input_text_.pop_back();
                    render_notch();
                    return 0;
                }
            }
            break;

        case WM_CHAR:
            if (visual_zone_ == BarZone::Calendar && cal_input_focused_) {
                const wchar_t ch = static_cast<wchar_t>(wparam);
                if (ch >= 32 && ch != 127 && cal_input_text_.size() < 80) {
                    cal_input_text_.push_back(ch);
                    render_notch();
                }
                return 0;
            }
            break;

        case WM_MOUSEWHEEL:
            if (visual_zone_ == BarZone::Calendar) {
                const int delta = GET_WHEEL_DELTA_WPARAM(wparam);
                cal_scroll_offset_ += (delta > 0) ? -1 : 1;
                if (cal_scroll_offset_ < 0) cal_scroll_offset_ = 0;
                render_notch();
                return 0;
            }
            if (visual_zone_ == BarZone::Volume) {
                const int delta = GET_WHEEL_DELTA_WPARAM(wparam);
                audio_scroll_offset_ += (delta > 0) ? -1 : 1;
                if (audio_scroll_offset_ < 0) audio_scroll_offset_ = 0;
                render_notch();
                return 0;
            }
            break;

        case WM_TIMER:
            if (wparam == kNotchTimerId) {
                if (visual_zone_ == BarZone::Calendar && cal_tasks_animating_) {
                    LARGE_INTEGER qnow{};
                    QueryPerformanceCounter(&qnow);
                    float dt = 0.016f;
                    if (qpc_freq_ > 0 && cal_anim_last_qpc_ > 0 && qnow.QuadPart >= cal_anim_last_qpc_) {
                        dt = static_cast<float>(static_cast<double>(qnow.QuadPart - cal_anim_last_qpc_) / static_cast<double>(qpc_freq_));
                        dt = std::clamp(dt, 0.001f, 0.04f);
                    }
                    cal_anim_last_qpc_ = qnow.QuadPart;
                    step_calendar_animations(dt);
                    if (open_t_ < 0.999f || notch_closing_ || content_t_ < 0.999f) {
                        step_animation();
                    } else {
                        render_notch();
                    }
                    if (notch_visible_) reschedule_notch_timer();
                    return 0;
                }
                if (visual_zone_ == BarZone::Calendar && cal_input_focused_ && open_t_ >= 0.999f && !notch_closing_) {
                    render_notch(); // blink caret cleanly
                    reschedule_notch_timer();
                    return 0;
                }
                step_animation();
                if (notch_visible_) reschedule_notch_timer();
                return 0;
            }
            break;

        case WM_SETCURSOR:
            if (LOWORD(lparam) == HTCLIENT) {
                LPCWSTR cur = IDC_ARROW;
                if (hovered_btn_ != NotchBtn::None || cal_over_interactive_ || wx_over_interactive_ || vol_over_interactive_) {
                    cur = IDC_HAND;
                }
                SetCursor(LoadCursorW(nullptr, cur));
                return TRUE;
            }
            break;

        case WM_MOUSEMOVE: {
            if (!notch_tracking_leave_) {
                TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, popover_hwnd_, 0 };
                notch_tracking_leave_ = TrackMouseEvent(&tme) != FALSE;
            }
            const float scale = static_cast<float>(dpi_) / 96.0f;
            const float lx = static_cast<float>(GET_X_LPARAM(lparam)) / scale;
            const float ly = static_cast<float>(GET_Y_LPARAM(lparam)) / scale;

            if (visual_zone_ == BarZone::Volume) {
                if (vol_dragging_target_ >= -1) {
                    handle_volume_drag(lx);
                    render_notch();
                    return 0;
                }
                bool over = pt_in_rect(lx, ly, vol_master_mute_rect_) || pt_in_rect(lx, ly, vol_master_slider_rect_);
                for (size_t i = 0; i < vol_app_mute_rects_.size() && !over; ++i) {
                    over = pt_in_rect(lx, ly, vol_app_mute_rects_[i]) || pt_in_rect(lx, ly, vol_app_slider_rects_[i]);
                }
                vol_over_interactive_ = over;
                return 0;
            }
            vol_over_interactive_ = false;

            if (visual_zone_ == BarZone::Weather) {
                wx_over_interactive_ = pt_in_rect(lx, ly, wx_refresh_rect_) || pt_in_rect(lx, ly, wx_unit_rect_);
                return 0;
            }
            wx_over_interactive_ = false;

            if (visual_zone_ == BarZone::Calendar) {
                int hover_idx = -1;
                const float gx = cal_grid_origin_.left;
                const float gy = cal_grid_origin_.top;
                const float cw = cal_grid_origin_.right;
                const float ch = cal_grid_origin_.bottom;
                const bool over_grid = (cw > 1.0f && ch > 1.0f && lx >= gx && lx < gx + cw * 7.0f && ly >= gy && ly < gy + ch * 6.0f);
                bool over_int = over_grid ||
                                pt_in_rect(lx, ly, cal_prev_rect_) ||
                                pt_in_rect(lx, ly, cal_next_rect_) ||
                                pt_in_rect(lx, ly, cal_today_rect_) ||
                                pt_in_rect(lx, ly, cal_add_btn_rect_) ||
                                pt_in_rect(lx, ly, cal_input_rect_);
                for (size_t i = 0; i < cal_task_row_rects_.size(); ++i) {
                    if (pt_in_rect(lx, ly, cal_task_row_rects_[i])) {
                        hover_idx = static_cast<int>(cal_task_model_indices_[i]);
                        over_int = true;
                        break;
                    }
                }
                cal_over_interactive_ = over_int;
                if (hover_idx != cal_hover_task_) {
                    cal_hover_task_ = hover_idx;
                    render_notch();
                }
                return 0;
            }

            cal_over_interactive_ = false;
            const NotchBtn nb = hit_test_media_btn(lx, ly);
            if (nb != hovered_btn_) {
                hovered_btn_ = nb;
                render_notch();
            }
            return 0;
        }

        case WM_MOUSELEAVE:
            notch_tracking_leave_ = false;
            cal_over_interactive_ = false;
            if (hovered_btn_ != NotchBtn::None || cal_hover_task_ != -1) {
                hovered_btn_ = NotchBtn::None;
                cal_hover_task_ = -1;
                render_notch();
            }
            return 0;

        case WM_LBUTTONDOWN: {
            const float scale = static_cast<float>(dpi_) / 96.0f;
            const float lx = static_cast<float>(GET_X_LPARAM(lparam)) / scale;
            const float ly = static_cast<float>(GET_Y_LPARAM(lparam)) / scale;
            if (visual_zone_ == BarZone::Weather) {
                if (handle_weather_click(lx, ly)) {
                    render_notch();
                }
                return 0;
            }
            if (visual_zone_ == BarZone::Volume) {
                if (handle_volume_down(lx, ly)) {
                    if (vol_dragging_target_ >= -1) {
                        SetCapture(popover_hwnd_);
                    }
                    render_notch();
                }
                return 0;
            }
            if (visual_zone_ == BarZone::Calendar) {
                if (handle_calendar_click(lx, ly)) {
                    render_notch();
                    reschedule_notch_timer();
                }
                return 0;
            }
            if (hit_test_media_btn(lx, ly) != NotchBtn::None) {
                notch_pressing_ = true;
                SetCapture(popover_hwnd_);
            }
            return 0;
        }

        case WM_LBUTTONUP: {
            if (vol_dragging_target_ >= -1) {
                vol_dragging_target_ = -2;
                ReleaseCapture();
                return 0;
            }
            if (notch_pressing_) {
                notch_pressing_ = false;
                ReleaseCapture();
                const float scale = static_cast<float>(dpi_) / 96.0f;
                const float lx = static_cast<float>(GET_X_LPARAM(lparam)) / scale;
                const float ly = static_cast<float>(GET_Y_LPARAM(lparam)) / scale;
                const NotchBtn nb = hit_test_media_btn(lx, ly);
                if (media_widget_ && media_widget_->has_session()) {
                    if (nb == NotchBtn::Prev) media_widget_->skip_previous();
                    else if (nb == NotchBtn::PlayPause) media_widget_->toggle_play_pause();
                    else if (nb == NotchBtn::Next) media_widget_->skip_next();
                    render_notch();
                    render_bar();
                    reschedule_notch_timer();
                }
            }
            return 0;
        }

        case WM_RBUTTONUP: {
            POINT pt{};
            GetCursorPos(&pt);
            show_popover_menu(pt);
            return 0;
        }

        default:
            break;
    }
    return DefWindowProcW(popover_hwnd_, msg, wparam, lparam);
}

} // namespace dw
