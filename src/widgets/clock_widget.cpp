#include "widgets/clock_widget.hpp"

#include <array>
#include <cmath>
#include <cstdio>
#include <string>

namespace dw {

namespace {

enum ClockMenuOffset : UINT {
    CMD_TOGGLE_24H     = 0,
    CMD_TOGGLE_SECONDS = 1,
};

constexpr wchar_t kClockSection[] = L"widget.clock";
constexpr float kPi = 3.14159265359f;

} // namespace

void ClockWidget::on_init(const WidgetContext& ctx) {
    if (ctx.config) {
        use_24h_ = ctx.config->get_bool(kClockSection, L"use_24h", true);
        show_seconds_ = ctx.config->get_bool(kClockSection, L"show_seconds", false);
    }

    if (ctx.graphics) {
        time_fmt_ = ctx.graphics->create_text_format(
            nullptr, 34.0f, DWRITE_FONT_WEIGHT_BOLD,
            DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        seconds_fmt_ = ctx.graphics->create_text_format(
            nullptr, 10.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD,
            DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        ampm_fmt_ = ctx.graphics->create_text_format(
            nullptr, 9.5f, DWRITE_FONT_WEIGHT_BOLD,
            DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        date_fmt_ = ctx.graphics->create_text_format(
            nullptr, 11.5f, DWRITE_FONT_WEIGHT_MEDIUM,
            DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    }
}

UINT ClockWidget::next_tick_delay_ms() const {
    if (show_seconds_) {
        // ~25 FPS smooth sweep for the circular seconds dial (~0.1% CPU on a 172x172 card).
        return 40u;
    }
    SYSTEMTIME st{};
    GetLocalTime(&st);
    const UINT elapsed_ms = static_cast<UINT>(st.wSecond) * 1000u + static_cast<UINT>(st.wMilliseconds);
    return (elapsed_ms >= 60000u) ? 500u : (60000u - elapsed_ms + 25u);
}

bool ClockWidget::tick() {
    SYSTEMTIME now{};
    GetLocalTime(&now);

    if (show_seconds_) {
        const bool changed = !has_time_ ||
            now.wSecond != last_time_.wSecond ||
            now.wMilliseconds != last_time_.wMilliseconds ||
            now.wMinute != last_time_.wMinute ||
            now.wHour != last_time_.wHour ||
            now.wDay != last_time_.wDay;
        if (!changed) return false;
        last_time_ = now;
        has_time_ = true;
        return true;
    }

    const bool changed = !has_time_ ||
        now.wYear != last_time_.wYear ||
        now.wMonth != last_time_.wMonth ||
        now.wDay != last_time_.wDay ||
        now.wHour != last_time_.wHour ||
        now.wMinute != last_time_.wMinute;
    if (!changed) return false;
    last_time_ = now;
    has_time_ = true;
    return true;
}

void ClockWidget::render(ID2D1RenderTarget* rt, const WidgetContext& ctx) {
    const WidgetSize sz = logical_size();
    const AccentPalette accent = get_accent_palette(ctx.accent);
    ID2D1Factory* factory = ctx.graphics ? ctx.graphics->d2d_factory() : nullptr;

    GraphicsContext::draw_card_background(rt, sz.width, sz.height, 34.0f, accent.primary, ctx.hovered);

    if (!has_time_) {
        GetLocalTime(&last_time_);
        has_time_ = true;
    }

    const float cx = sz.width * 0.5f;
    const float cy = sz.height * 0.5f;
    const float ring_radius = 67.0f;

    // Smooth circular seconds dial around the entire time (or crisp minute ring when seconds off).
    const float sec_frac = show_seconds_
        ? (static_cast<float>(last_time_.wSecond) + static_cast<float>(last_time_.wMilliseconds) / 1000.0f) / 60.0f
        : (static_cast<float>(last_time_.wHour * 60 + last_time_.wMinute) / 1440.0f);

    GraphicsContext::draw_arc_gauge(
        rt,
        factory,
        D2D1::Point2F(cx, cy),
        ring_radius,
        3.6f,
        sec_frac,
        accent.primary,
        D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.09f));

    // Tiny glowing marker bead riding the leading tip of the smooth seconds arc.
    if (show_seconds_) {
        const float angle = (-90.0f + sec_frac * 360.0f) * (kPi / 180.0f);
        const D2D1_POINT_2F tip = D2D1::Point2F(
            cx + ring_radius * std::cos(angle),
            cy + ring_radius * std::sin(angle));

        ComPtr<ID2D1SolidColorBrush> halo_brush;
        ComPtr<ID2D1SolidColorBrush> tip_brush;
        if (SUCCEEDED(rt->CreateSolidColorBrush(
                D2D1::ColorF(accent.primary.r, accent.primary.g, accent.primary.b, 0.34f),
                &halo_brush))) {
            rt->FillEllipse(D2D1::Ellipse(tip, 6.2f, 6.2f), halo_brush.Get());
        }
        if (SUCCEEDED(rt->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.96f), &tip_brush))) {
            rt->FillEllipse(D2D1::Ellipse(tip, 2.3f, 2.3f), tip_brush.Get());
        }
    }

    int hour = last_time_.wHour;
    const bool is_pm = hour >= 12;
    if (!use_24h_) {
        hour = hour % 12;
        if (hour == 0) hour = 12;
    }

    std::array<wchar_t, 16> hm_buf{};
    if (use_24h_) {
        swprintf_s(hm_buf.data(), hm_buf.size(), L"%02d:%02d", hour, last_time_.wMinute);
    } else {
        swprintf_s(hm_buf.data(), hm_buf.size(), L"%d:%02d", hour, last_time_.wMinute);
    }

    std::array<wchar_t, 32> weekday_buf{};
    std::array<wchar_t, 32> date_buf{};
    GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, 0, &last_time_, L"dddd", weekday_buf.data(), static_cast<int>(weekday_buf.size()), nullptr);
    GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, 0, &last_time_, L"MMMM d", date_buf.data(), static_cast<int>(date_buf.size()), nullptr);

    ComPtr<ID2D1SolidColorBrush> text_primary;
    ComPtr<ID2D1SolidColorBrush> text_secondary;
    ComPtr<ID2D1SolidColorBrush> text_muted;
    ComPtr<ID2D1SolidColorBrush> accent_brush;
    rt->CreateSolidColorBrush(D2D1::ColorF(0.98f, 0.98f, 0.99f, 1.0f), &text_primary);
    rt->CreateSolidColorBrush(D2D1::ColorF(0.84f, 0.86f, 0.90f, 0.90f), &text_secondary);
    rt->CreateSolidColorBrush(D2D1::ColorF(0.62f, 0.65f, 0.72f, 0.78f), &text_muted);
    rt->CreateSolidColorBrush(accent.primary, &accent_brush);

    // Subtle AM/PM label above time in 12-hour mode (no box, no dot).
    if (!use_24h_ && ampm_fmt_ && accent_brush) {
        const wchar_t* ampm = is_pm ? L"PM" : L"AM";
        rt->DrawText(
            ampm,
            2,
            ampm_fmt_.Get(),
            D2D1::RectF(cx - 32.0f, cy - 42.0f, cx + 32.0f, cy - 26.0f),
            accent_brush.Get());
    }

    // Hero centered HH:MM time cleanly inside the circular seconds dial.
    if (time_fmt_ && text_primary) {
        const float time_y = use_24h_ ? (cy - 31.0f) : (cy - 26.0f);
        rt->DrawText(
            hm_buf.data(),
            static_cast<UINT32>(wcslen(hm_buf.data())),
            time_fmt_.Get(),
            D2D1::RectF(cx - 58.0f, time_y, cx + 58.0f, time_y + 42.0f),
            text_primary.Get());
    }

    // Clean day and date centered underneath — no box, no pill, no dot.
    if (date_fmt_ && text_secondary) {
        const float day_y = use_24h_ ? (cy + 12.0f) : (cy + 16.0f);
        rt->DrawText(
            weekday_buf.data(),
            static_cast<UINT32>(wcslen(weekday_buf.data())),
            date_fmt_.Get(),
            D2D1::RectF(cx - 56.0f, day_y, cx + 56.0f, day_y + 18.0f),
            text_secondary.Get());
    }
    if (seconds_fmt_ && text_muted) {
        const float d_y = use_24h_ ? (cy + 28.0f) : (cy + 32.0f);
        rt->DrawText(
            date_buf.data(),
            static_cast<UINT32>(wcslen(date_buf.data())),
            seconds_fmt_.Get(),
            D2D1::RectF(cx - 56.0f, d_y, cx + 56.0f, d_y + 16.0f),
            text_muted.Get());
    }
}

void ClockWidget::populate_menu(HMENU menu, UINT base_cmd) const {
    AppendMenuW(menu, MF_STRING | (use_24h_ ? MF_CHECKED : 0), base_cmd + CMD_TOGGLE_24H, L"24-Hour Format");
    AppendMenuW(menu, MF_STRING | (show_seconds_ ? MF_CHECKED : 0), base_cmd + CMD_TOGGLE_SECONDS, L"Show Seconds Dial");
}

bool ClockWidget::on_menu_command(UINT cmd_offset, const WidgetContext& ctx) {
    if (cmd_offset == CMD_TOGGLE_24H) {
        use_24h_ = !use_24h_;
        if (ctx.config) ctx.config->set_bool(kClockSection, L"use_24h", use_24h_);
        return true;
    }
    if (cmd_offset == CMD_TOGGLE_SECONDS) {
        show_seconds_ = !show_seconds_;
        if (ctx.config) ctx.config->set_bool(kClockSection, L"show_seconds", show_seconds_);
        return true;
    }
    return false;
}

} // namespace dw
