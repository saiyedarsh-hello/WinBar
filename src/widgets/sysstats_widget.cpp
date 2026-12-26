#include "widgets/sysstats_widget.hpp"

#ifndef _WINSOCKAPI_
#define _WINSOCKAPI_
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <string>

namespace dw {

namespace {

enum StatsMenuOffset : UINT {
    CMD_INTERVAL_1S    = 0,
    CMD_INTERVAL_2S    = 1,
    CMD_INTERVAL_5S    = 2,
    CMD_TOGGLE_NETWORK = 3,
    CMD_TOGGLE_PIN     = 4,
};

constexpr wchar_t kStatsSection[] = L"widget.sysstats";
constexpr float kPi = 3.14159265359f;

uint64_t filetime_to_u64(const FILETIME& ft) {
    return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | static_cast<uint64_t>(ft.dwLowDateTime);
}

std::wstring format_rate(double bytes_per_sec) {
    std::array<wchar_t, 32> buf{};
    if (bytes_per_sec >= 1024.0 * 1024.0 * 1024.0) {
        swprintf_s(buf.data(), buf.size(), L"%.1f GB/s", bytes_per_sec / (1024.0 * 1024.0 * 1024.0));
    } else if (bytes_per_sec >= 1024.0 * 1024.0) {
        swprintf_s(buf.data(), buf.size(), L"%.1f MB/s", bytes_per_sec / (1024.0 * 1024.0));
    } else if (bytes_per_sec >= 1024.0) {
        swprintf_s(buf.data(), buf.size(), L"%.0f KB/s", bytes_per_sec / 1024.0);
    } else {
        swprintf_s(buf.data(), buf.size(), L"%.0f B/s", std::max(0.0, bytes_per_sec));
    }
    return buf.data();
}

float ease_out_cubic(float t) {
    const float inv = 1.0f - std::clamp(t, 0.0f, 1.0f);
    return 1.0f - inv * inv * inv;
}

// Crisp white starburst/processor icon inside the CPU ring (inspired by reference ring 1).
void draw_cpu_icon(ID2D1RenderTarget* rt, D2D1_POINT_2F c, ID2D1Brush* brush) {
    for (int i = 0; i < 8; ++i) {
        const float ang = static_cast<float>(i) * (kPi / 4.0f);
        const float inner = 2.6f;
        const float outer = (i % 2 == 0) ? 7.8f : 6.2f;
        rt->DrawLine(
            D2D1::Point2F(c.x + inner * std::cos(ang), c.y + inner * std::sin(ang)),
            D2D1::Point2F(c.x + outer * std::cos(ang), c.y + outer * std::sin(ang)),
            brush,
            1.6f);
    }
    rt->FillEllipse(D2D1::Ellipse(c, 2.2f, 2.2f), brush);
}

// Crisp white stacked-petal/chip icon inside the RAM ring (inspired by reference ring 2).
void draw_ram_icon(ID2D1RenderTarget* rt, D2D1_POINT_2F c, ID2D1Brush* brush) {
    for (int i = -1; i <= 1; ++i) {
        const float x = c.x + static_cast<float>(i) * 4.5f;
        const float half_h = (i == 0) ? 6.5f : 4.5f;
        rt->FillRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(x - 1.5f, c.y - half_h, x + 1.5f, c.y + half_h), 1.4f, 1.4f),
            brush);
    }
}

// Crisp white battery bolt icon for laptops.
void draw_battery_icon(ID2D1RenderTarget* rt, ID2D1Factory* factory, D2D1_POINT_2F c, ID2D1Brush* brush) {
    if (!factory) return;
    ComPtr<ID2D1PathGeometry> geo;
    if (FAILED(factory->CreatePathGeometry(&geo))) return;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(geo->Open(&sink))) return;
    sink->BeginFigure(D2D1::Point2F(c.x + 1.5f, c.y - 7.5f), D2D1_FIGURE_BEGIN_FILLED);
    sink->AddLine(D2D1::Point2F(c.x - 4.8f, c.y + 0.8f));
    sink->AddLine(D2D1::Point2F(c.x - 0.3f, c.y + 0.8f));
    sink->AddLine(D2D1::Point2F(c.x - 1.8f, c.y + 7.5f));
    sink->AddLine(D2D1::Point2F(c.x + 4.8f, c.y - 1.2f));
    sink->AddLine(D2D1::Point2F(c.x + 0.4f, c.y - 1.2f));
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    sink->Close();
    rt->FillGeometry(geo.Get(), brush);
}

// Crisp white drive icon for desktops without a battery.
void draw_disk_icon(ID2D1RenderTarget* rt, D2D1_POINT_2F c, ID2D1Brush* brush) {
    const D2D1_ROUNDED_RECT body = D2D1::RoundedRect(
        D2D1::RectF(c.x - 6.8f, c.y - 5.2f, c.x + 6.8f, c.y + 5.2f), 2.4f, 2.4f);
    rt->DrawRoundedRectangle(body, brush, 1.5f);
    rt->DrawLine(D2D1::Point2F(c.x - 4.5f, c.y + 1.6f), D2D1::Point2F(c.x + 4.5f, c.y + 1.6f), brush, 1.3f);
    rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(c.x + 3.2f, c.y - 1.7f), 1.2f, 1.2f), brush);
}

// Crisp white pin/expand icon inside the bottom-corner toggle button.
void draw_pin_icon(ID2D1RenderTarget* rt, D2D1_POINT_2F c, bool expanded, ID2D1Brush* brush) {
    const float dir = expanded ? 1.0f : -1.0f;
    rt->DrawLine(D2D1::Point2F(c.x - 2.0f * dir, c.y - 3.6f), D2D1::Point2F(c.x + 2.0f * dir, c.y), brush, 1.6f);
    rt->DrawLine(D2D1::Point2F(c.x + 2.0f * dir, c.y), D2D1::Point2F(c.x - 2.0f * dir, c.y + 3.6f), brush, 1.6f);
}

} // namespace

void SystemStatsWidget::set_force_expanded(bool force) {
    force_expanded_ = force;
    if (force_expanded_) {
        expand_t_ = 1.0f;
    } else if (!pinned_expanded_ && !hovered_) {
        expand_t_ = 0.0f;
    }
}

std::vector<float> SystemStatsWidget::recent_cpu_samples(size_t max_count) const {
    std::vector<float> out;
    if (history_count_ == 0 || max_count == 0) return out;
    const size_t n = std::min(history_count_, max_count);
    out.reserve(n);
    const size_t start = (history_count_ < kHistoryLen) ? 0 : history_head_;
    const size_t skip = history_count_ - n;
    for (size_t i = skip; i < history_count_; ++i) {
        out.push_back(cpu_history_[(start + i) % kHistoryLen]);
    }
    return out;
}

WidgetSize SystemStatsWidget::logical_size() const {
    const float t = force_expanded_ ? 1.0f : expand_t_;
    const float w = kCollapsedWidth + (kExpandedWidth - kCollapsedWidth) * ease_out_cubic(t);
    return { w, kHeight };
}

void SystemStatsWidget::on_init(const WidgetContext& ctx) {
    if (ctx.config) {
        const int ms = ctx.config->get_int(kStatsSection, L"interval_ms", 1000);
        if (ms == 1000 || ms == 2000 || ms == 5000) {
            interval_ms_ = static_cast<UINT>(ms);
        }
        show_network_ = ctx.config->get_bool(kStatsSection, L"show_network", true);
        pinned_expanded_ = ctx.config->get_bool(kStatsSection, L"pinned_expanded", false);
        if (pinned_expanded_) {
            expand_t_ = 1.0f;
        }
    }

    if (ctx.graphics) {
        pct_fmt_ = ctx.graphics->create_text_format(
            nullptr, 12.0f, DWRITE_FONT_WEIGHT_BOLD,
            DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        header_fmt_ = ctx.graphics->create_text_format(
            nullptr, 9.5f, DWRITE_FONT_WEIGHT_BOLD,
            DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        value_fmt_ = ctx.graphics->create_text_format(
            nullptr, 10.0f, DWRITE_FONT_WEIGHT_BOLD,
            DWRITE_TEXT_ALIGNMENT_TRAILING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        net_fmt_ = ctx.graphics->create_text_format(
            nullptr, 9.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD,
            DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    }

    last_anim_ms_ = GetTickCount64();
}

UINT SystemStatsWidget::next_tick_delay_ms() const {
    const float target = (hovered_ || pinned_expanded_ || force_expanded_) ? 1.0f : 0.0f;
    if (std::fabs(expand_t_ - target) > 0.004f) {
        // Silky ~45 FPS only during the brief ~180 ms expand/collapse glide.
        return 22u;
    }
    return interval_ms_;
}

void SystemStatsWidget::sample_cpu() {
    FILETIME idle_ft{}, kernel_ft{}, user_ft{};
    if (!GetSystemTimes(&idle_ft, &kernel_ft, &user_ft)) return;

    const uint64_t idle = filetime_to_u64(idle_ft);
    const uint64_t kernel = filetime_to_u64(kernel_ft);
    const uint64_t user = filetime_to_u64(user_ft);

    if (has_cpu_prev_) {
        const uint64_t d_idle = idle - prev_idle_;
        const uint64_t d_kernel = kernel - prev_kernel_;
        const uint64_t d_user = user - prev_user_;
        const uint64_t total = d_kernel + d_user;
        if (total > 0) {
            const uint64_t busy = (total > d_idle) ? (total - d_idle) : 0;
            cpu_pct_ = std::clamp(static_cast<float>(busy) * 100.0f / static_cast<float>(total), 0.0f, 100.0f);
        }
    }

    prev_idle_ = idle;
    prev_kernel_ = kernel;
    prev_user_ = user;
    has_cpu_prev_ = true;

    cpu_history_[history_head_] = cpu_pct_;
    history_head_ = (history_head_ + 1) % kHistoryLen;
    if (history_count_ < kHistoryLen) ++history_count_;
}

void SystemStatsWidget::sample_memory() {
    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof(ms);
    if (!GlobalMemoryStatusEx(&ms)) return;

    constexpr double kBytesPerGiB = 1024.0 * 1024.0 * 1024.0;
    ram_total_gb_ = static_cast<double>(ms.ullTotalPhys) / kBytesPerGiB;
    ram_used_gb_ = static_cast<double>(ms.ullTotalPhys - ms.ullAvailPhys) / kBytesPerGiB;
    ram_pct_ = static_cast<float>(ms.dwMemoryLoad);
}

void SystemStatsWidget::sample_storage() {
    ULARGE_INTEGER free_caller{}, total{}, free_total{};
    if (!GetDiskFreeSpaceExW(L"C:\\", &free_caller, &total, &free_total) || total.QuadPart == 0) {
        return;
    }
    constexpr double kBytesPerGiB = 1024.0 * 1024.0 * 1024.0;
    const uint64_t used = total.QuadPart - free_total.QuadPart;
    disk_total_gb_ = static_cast<double>(total.QuadPart) / kBytesPerGiB;
    disk_used_gb_ = static_cast<double>(used) / kBytesPerGiB;
    disk_pct_ = std::clamp(static_cast<float>(used) * 100.0f / static_cast<float>(total.QuadPart), 0.0f, 100.0f);
}

void SystemStatsWidget::sample_network() {
    if (!show_network_) {
        rx_bps_ = 0.0;
        tx_bps_ = 0.0;
        return;
    }

    PMIB_IF_TABLE2 table = nullptr;
    if (GetIfTable2(&table) != NO_ERROR || !table) return;

    uint64_t rx_total = 0;
    uint64_t tx_total = 0;
    for (ULONG i = 0; i < table->NumEntries; ++i) {
        const MIB_IF_ROW2& row = table->Table[i];
        if (row.OperStatus != IfOperStatusUp) continue;
        if (row.Type == IF_TYPE_SOFTWARE_LOOPBACK || row.Type == IF_TYPE_TUNNEL) continue;
        if (row.InterfaceAndOperStatusFlags.FilterInterface) continue;
        rx_total += row.InOctets;
        tx_total += row.OutOctets;
    }
    FreeMibTable(table);

    const uint64_t now_ms = GetTickCount64();
    if (has_net_prev_ && now_ms > prev_net_tick_ms_) {
        const double dt = static_cast<double>(now_ms - prev_net_tick_ms_) / 1000.0;
        if (rx_total >= prev_rx_bytes_) rx_bps_ = static_cast<double>(rx_total - prev_rx_bytes_) / dt;
        if (tx_total >= prev_tx_bytes_) tx_bps_ = static_cast<double>(tx_total - prev_tx_bytes_) / dt;
    }

    prev_rx_bytes_ = rx_total;
    prev_tx_bytes_ = tx_total;
    prev_net_tick_ms_ = now_ms;
    has_net_prev_ = true;
}

void SystemStatsWidget::sample_battery() {
    SYSTEM_POWER_STATUS sps{};
    if (!GetSystemPowerStatus(&sps) || (sps.BatteryFlag & 128) != 0 || sps.BatteryLifePercent == 255) {
        has_battery_ = false;
        return;
    }
    has_battery_ = true;
    battery_pct_ = static_cast<int>(sps.BatteryLifePercent);
    battery_charging_ = (sps.ACLineStatus == 1);
}

bool SystemStatsWidget::tick() {
    const uint64_t now = GetTickCount64();
    bool anim_changed = false;

    const float target = (hovered_ || pinned_expanded_ || force_expanded_) ? 1.0f : 0.0f;
    if (std::fabs(expand_t_ - target) > 0.004f) {
        const float dt = (last_anim_ms_ > 0 && now >= last_anim_ms_)
            ? std::min(0.08f, static_cast<float>(now - last_anim_ms_) / 1000.0f)
            : 0.02f;
        const float speed = 5.4f; // ~185 ms total expand/collapse
        if (expand_t_ < target) {
            expand_t_ = std::min(target, expand_t_ + dt * speed);
        } else {
            expand_t_ = std::max(target, expand_t_ - dt * speed);
        }
        anim_changed = true;
    }
    last_anim_ms_ = now;

    bool sampled = false;
    if (last_sample_ms_ == 0 || (now - last_sample_ms_) >= static_cast<uint64_t>(interval_ms_ - 50)) {
        sample_cpu();
        sample_memory();
        sample_storage();
        sample_network();
        sample_battery();
        last_sample_ms_ = now;
        sampled = true;
    }

    return anim_changed || sampled;
}

D2D1_RECT_F SystemStatsWidget::expand_button_rect() const {
    const WidgetSize sz = logical_size();
    return D2D1::RectF(sz.width - 30.0f, sz.height - 30.0f, sz.width - 10.0f, sz.height - 10.0f);
}

bool SystemStatsWidget::hit_test_interactive(float lx, float ly) const {
    if (expand_t_ < 0.25f) return false;
    const D2D1_RECT_F r = expand_button_rect();
    return lx >= r.left && lx <= r.right && ly >= r.top && ly <= r.bottom;
}

bool SystemStatsWidget::on_mouse_move(float lx, float ly) {
    bool changed = false;
    if (!hovered_) {
        hovered_ = true;
        changed = true;
    }
    const bool over_btn = hit_test_interactive(lx, ly);
    if (over_btn != btn_hovered_) {
        btn_hovered_ = over_btn;
        changed = true;
    }
    return changed;
}

bool SystemStatsWidget::on_mouse_leave() {
    hovered_ = false;
    btn_hovered_ = false;
    return !pinned_expanded_;
}

bool SystemStatsWidget::on_click(float lx, float ly, const WidgetContext& ctx) {
    if (hit_test_interactive(lx, ly)) {
        pinned_expanded_ = !pinned_expanded_;
        if (ctx.config) ctx.config->set_bool(kStatsSection, L"pinned_expanded", pinned_expanded_);
        return true;
    }
    return false;
}

void SystemStatsWidget::draw_histogram(
    ID2D1RenderTarget* rt,
    const D2D1_RECT_F& rect,
    const D2D1_COLOR_F& bar_color) const {
    constexpr int kBars = 22;
    const float total_w = rect.right - rect.left;
    const float h = rect.bottom - rect.top;
    const float step = total_w / static_cast<float>(kBars);
    const float bar_w = std::max(2.5f, step * 0.62f);
    const float r = bar_w * 0.45f;

    ComPtr<ID2D1SolidColorBrush> bg_brush;
    rt->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.06f), &bg_brush);

    const size_t start = (history_count_ < kHistoryLen) ? 0 : history_head_;
    const int count_use = std::min(kBars, static_cast<int>(history_count_));
    const int offset = std::max(0, static_cast<int>(history_count_) - kBars);

    for (int i = 0; i < kBars; ++i) {
        const float x0 = rect.left + static_cast<float>(i) * step;
        if (bg_brush) {
            rt->FillRoundedRectangle(
                D2D1::RoundedRect(D2D1::RectF(x0, rect.top, x0 + bar_w, rect.bottom), r, r),
                bg_brush.Get());
        }

        const int sample_idx = offset + i - (kBars - count_use);
        if (sample_idx < 0 || static_cast<size_t>(sample_idx) >= history_count_) continue;

        const size_t ring_i = (start + static_cast<size_t>(sample_idx)) % kHistoryLen;
        const float val = std::clamp(cpu_history_[ring_i], 0.0f, 100.0f) / 100.0f;
        const float bar_h = std::max(bar_w, val * h);
        const float age_alpha = 0.38f + 0.62f * (static_cast<float>(i + 1) / static_cast<float>(kBars));

        ComPtr<ID2D1SolidColorBrush> b;
        if (SUCCEEDED(rt->CreateSolidColorBrush(
                D2D1::ColorF(bar_color.r, bar_color.g, bar_color.b, age_alpha), &b))) {
            rt->FillRoundedRectangle(
                D2D1::RoundedRect(D2D1::RectF(x0, rect.bottom - bar_h, x0 + bar_w, rect.bottom), r, r),
                b.Get());
        }
    }
}

void SystemStatsWidget::render(ID2D1RenderTarget* rt, const WidgetContext& ctx) {
    const WidgetSize sz = logical_size();
    const float eased = force_expanded_ ? 1.0f : ease_out_cubic(expand_t_);
    ID2D1Factory* factory = ctx.graphics ? ctx.graphics->d2d_factory() : nullptr;

    // Distinct signature tri-color palette straight from the reference pill strip:
    // Ring 1 = Signal Orange, Ring 2 = Emerald Green, Ring 3 = Solar Yellow.
    const D2D1_COLOR_F col_cpu  = D2D1::ColorF(1.00f, 0.32f, 0.12f, 1.0f);
    const D2D1_COLOR_F col_ram  = D2D1::ColorF(0.18f, 0.90f, 0.48f, 1.0f);
    const D2D1_COLOR_F col_aux  = D2D1::ColorF(0.92f, 0.92f, 0.18f, 1.0f);
    const D2D1_COLOR_F col_high = D2D1::ColorF(1.00f, 0.24f, 0.22f, 1.0f);
    const D2D1_COLOR_F track_col = D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.11f);

    const float radius = 39.0f - 9.0f * eased; // Full stadium pill (39) → sleek rounded card (30).
    GraphicsContext::draw_card_background(rt, sz.width, sz.height, radius, col_cpu, ctx.hovered);

    ComPtr<ID2D1SolidColorBrush> text_primary;
    ComPtr<ID2D1SolidColorBrush> text_muted;
    ComPtr<ID2D1SolidColorBrush> white_icon;
    ComPtr<ID2D1SolidColorBrush> pill_brush;
    rt->CreateSolidColorBrush(D2D1::ColorF(0.97f, 0.97f, 0.99f, 1.0f), &text_primary);
    rt->CreateSolidColorBrush(D2D1::ColorF(0.68f, 0.70f, 0.76f, 0.80f), &text_muted);
    rt->CreateSolidColorBrush(D2D1::ColorF(0.98f, 0.98f, 0.99f, 0.95f), &white_icon);
    rt->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.06f), &pill_brush);

    const float ring_col_cx = 39.0f;
    const float row_y[3] = { 46.0f, 126.0f, 206.0f };
    const float ring_r = 21.0f;

    const float aux_pct = has_battery_ ? static_cast<float>(battery_pct_) : disk_pct_;
    const D2D1_COLOR_F cpu_c = (cpu_pct_ >= 85.0f) ? col_high : col_cpu;
    const D2D1_COLOR_F ram_c = (ram_pct_ >= 88.0f) ? col_high : col_ram;
    const D2D1_COLOR_F aux_c = (has_battery_ && !battery_charging_ && battery_pct_ <= 20) ? col_high : col_aux;

    auto draw_ring_item = [&](float cy, float pct, const D2D1_COLOR_F& col, int icon_kind) {
        const D2D1_POINT_2F c = D2D1::Point2F(ring_col_cx, cy - 6.0f);
        GraphicsContext::draw_arc_gauge(rt, factory, c, ring_r, 3.6f, pct / 100.0f, col, track_col);
        if (white_icon) {
            if (icon_kind == 0) draw_cpu_icon(rt, c, white_icon.Get());
            else if (icon_kind == 1) draw_ram_icon(rt, c, white_icon.Get());
            else if (has_battery_) draw_battery_icon(rt, factory, c, white_icon.Get());
            else draw_disk_icon(rt, c, white_icon.Get());
        }
        std::array<wchar_t, 16> pbuf{};
        swprintf_s(pbuf.data(), pbuf.size(), L"%.0f%%", pct);
        if (pct_fmt_ && text_primary) {
            rt->DrawText(
                pbuf.data(),
                static_cast<UINT32>(wcslen(pbuf.data())),
                pct_fmt_.Get(),
                D2D1::RectF(ring_col_cx - 32.0f, cy + 19.0f, ring_col_cx + 32.0f, cy + 35.0f),
                text_primary.Get());
        }
    };

    draw_ring_item(row_y[0], cpu_pct_, cpu_c, 0);
    draw_ring_item(row_y[1], ram_pct_, ram_c, 1);
    draw_ring_item(row_y[2], aux_pct, aux_c, 2);

    // Expanded detail panel (fades in smoothly right beside the 3 vertical rings).
    if (eased > 0.12f) {
        const float detail_alpha = std::clamp((eased - 0.12f) / 0.88f, 0.0f, 1.0f);
        const float dx0 = 84.0f;
        const float dx1 = sz.width - 18.0f;

        if (dx1 > dx0 + 30.0f) {
            // Subtle vertical divider separating the slim pill rail from expanded metrics.
            ComPtr<ID2D1SolidColorBrush> div_brush;
            if (SUCCEEDED(rt->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.08f * detail_alpha), &div_brush))) {
                rt->DrawLine(D2D1::Point2F(77.0f, 24.0f), D2D1::Point2F(77.0f, sz.height - 24.0f), div_brush.Get(), 1.0f);
            }

            ComPtr<ID2D1SolidColorBrush> det_primary;
            ComPtr<ID2D1SolidColorBrush> det_muted;
            rt->CreateSolidColorBrush(D2D1::ColorF(0.97f, 0.97f, 0.99f, detail_alpha), &det_primary);
            rt->CreateSolidColorBrush(D2D1::ColorF(0.68f, 0.70f, 0.76f, 0.82f * detail_alpha), &det_muted);

            // Row 1: CPU histogram.
            float peak_cpu = cpu_pct_;
            for (size_t i = 0; i < history_count_; ++i) peak_cpu = std::max(peak_cpu, cpu_history_[i]);
            std::array<wchar_t, 32> peak_buf{};
            swprintf_s(peak_buf.data(), peak_buf.size(), L"PEAK %.0f%%", peak_cpu);

            if (header_fmt_ && det_muted) {
                rt->DrawText(L"CPU LOAD", 8, header_fmt_.Get(), D2D1::RectF(dx0, 22.0f, dx0 + 90.0f, 36.0f), det_muted.Get());
            }
            if (value_fmt_ && det_primary) {
                rt->DrawText(peak_buf.data(), static_cast<UINT32>(wcslen(peak_buf.data())), value_fmt_.Get(),
                    D2D1::RectF(dx0 + 80.0f, 22.0f, dx1, 36.0f), det_primary.Get());
            }
            draw_histogram(rt, D2D1::RectF(dx0, 40.0f, dx1, 70.0f), D2D1::ColorF(cpu_c.r, cpu_c.g, cpu_c.b, detail_alpha));

            // Row 2: Memory segmented tick meter.
            std::array<wchar_t, 48> ram_buf{};
            swprintf_s(ram_buf.data(), ram_buf.size(), L"%.1f / %.1f GB", ram_used_gb_, ram_total_gb_);
            if (header_fmt_ && det_muted) {
                rt->DrawText(L"MEMORY", 6, header_fmt_.Get(), D2D1::RectF(dx0, 102.0f, dx0 + 80.0f, 116.0f), det_muted.Get());
            }
            if (value_fmt_ && det_primary) {
                rt->DrawText(ram_buf.data(), static_cast<UINT32>(wcslen(ram_buf.data())), value_fmt_.Get(),
                    D2D1::RectF(dx0 + 70.0f, 102.0f, dx1, 116.0f), det_primary.Get());
            }
            GraphicsContext::draw_segmented_ticks(
                rt,
                D2D1::RectF(dx0, 122.0f, dx1, 136.0f),
                26,
                ram_pct_ / 100.0f,
                D2D1::ColorF(ram_c.r, ram_c.g, ram_c.b, detail_alpha),
                D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.10f * detail_alpha));

            // Row 3: Battery or Disk C: segmented meter.
            std::array<wchar_t, 48> aux_buf{};
            const wchar_t* aux_title = has_battery_ ? L"BATTERY" : L"DISK (C:)";
            if (has_battery_) {
                swprintf_s(aux_buf.data(), aux_buf.size(), battery_charging_ ? L"CHARGING" : L"ON BATTERY");
            } else {
                swprintf_s(aux_buf.data(), aux_buf.size(), L"%.0f / %.0f GB", disk_used_gb_, disk_total_gb_);
            }
            if (header_fmt_ && det_muted) {
                rt->DrawText(aux_title, static_cast<UINT32>(wcslen(aux_title)), header_fmt_.Get(),
                    D2D1::RectF(dx0, 180.0f, dx0 + 85.0f, 194.0f), det_muted.Get());
            }
            if (value_fmt_ && det_primary) {
                rt->DrawText(aux_buf.data(), static_cast<UINT32>(wcslen(aux_buf.data())), value_fmt_.Get(),
                    D2D1::RectF(dx0 + 70.0f, 180.0f, dx1, 194.0f), det_primary.Get());
            }
            GraphicsContext::draw_segmented_ticks(
                rt,
                D2D1::RectF(dx0, 199.0f, dx1, 213.0f),
                26,
                aux_pct / 100.0f,
                D2D1::ColorF(aux_c.r, aux_c.g, aux_c.b, detail_alpha),
                D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.10f * detail_alpha));

            // Bottom network pill footer + pin/collapse circular button.
            if (show_network_ && net_fmt_ && det_muted) {
                const D2D1_RECT_F net_r = D2D1::RectF(dx0, 236.0f, sz.width - 36.0f, 256.0f);
                ComPtr<ID2D1SolidColorBrush> npill;
                if (SUCCEEDED(rt->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.06f * detail_alpha), &npill))) {
                    rt->FillRoundedRectangle(D2D1::RoundedRect(net_r, 10.0f, 10.0f), npill.Get());
                }
                const std::wstring net_line = L"↓ " + format_rate(rx_bps_) + L"  ·  ↑ " + format_rate(tx_bps_);
                rt->DrawText(net_line.c_str(), static_cast<UINT32>(net_line.size()), net_fmt_.Get(), net_r, det_muted.Get());
            }

            const D2D1_RECT_F er = expand_button_rect();
            const D2D1_POINT_2F ec = D2D1::Point2F((er.left + er.right) * 0.5f, (er.top + er.bottom) * 0.5f);
            ComPtr<ID2D1SolidColorBrush> btn_bg;
            if (SUCCEEDED(rt->CreateSolidColorBrush(
                    D2D1::ColorF(1.0f, 1.0f, 1.0f, (btn_hovered_ ? 0.22f : (pinned_expanded_ ? 0.16f : 0.09f)) * detail_alpha),
                    &btn_bg))) {
                rt->FillEllipse(D2D1::Ellipse(ec, 10.0f, 10.0f), btn_bg.Get());
            }
            if (det_primary) {
                draw_pin_icon(rt, ec, pinned_expanded_, det_primary.Get());
            }
        }
    }
}

void SystemStatsWidget::populate_menu(HMENU menu, UINT base_cmd) const {
    AppendMenuW(menu, MF_STRING | (pinned_expanded_ ? MF_CHECKED : 0), base_cmd + CMD_TOGGLE_PIN, L"Pin Expanded View");
    HMENU interval_menu = CreatePopupMenu();
    AppendMenuW(interval_menu, MF_STRING | (interval_ms_ == 1000 ? MF_CHECKED : 0), base_cmd + CMD_INTERVAL_1S, L"1 second");
    AppendMenuW(interval_menu, MF_STRING | (interval_ms_ == 2000 ? MF_CHECKED : 0), base_cmd + CMD_INTERVAL_2S, L"2 seconds");
    AppendMenuW(interval_menu, MF_STRING | (interval_ms_ == 5000 ? MF_CHECKED : 0), base_cmd + CMD_INTERVAL_5S, L"5 seconds");
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(interval_menu), L"Refresh Interval");
    AppendMenuW(menu, MF_STRING | (show_network_ ? MF_CHECKED : 0), base_cmd + CMD_TOGGLE_NETWORK, L"Show Network");
}

bool SystemStatsWidget::on_menu_command(UINT cmd_offset, const WidgetContext& ctx) {
    switch (cmd_offset) {
        case CMD_INTERVAL_1S: interval_ms_ = 1000; break;
        case CMD_INTERVAL_2S: interval_ms_ = 2000; break;
        case CMD_INTERVAL_5S: interval_ms_ = 5000; break;
        case CMD_TOGGLE_NETWORK:
            show_network_ = !show_network_;
            if (ctx.config) ctx.config->set_bool(kStatsSection, L"show_network", show_network_);
            return true;
        case CMD_TOGGLE_PIN:
            pinned_expanded_ = !pinned_expanded_;
            if (ctx.config) ctx.config->set_bool(kStatsSection, L"pinned_expanded", pinned_expanded_);
            return true;
        default:
            return false;
    }
    if (ctx.config) ctx.config->set_int(kStatsSection, L"interval_ms", static_cast<int>(interval_ms_));
    return true;
}

} // namespace dw
