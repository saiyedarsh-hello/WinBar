#pragma once

#include "core/widget.hpp"

#include <array>
#include <cstdint>

namespace dw {

class SystemStatsWidget final : public IWidget {
public:
    std::wstring id() const override { return L"sysstats"; }
    std::wstring display_name() const override { return L"System Stats"; }

    // Smoothly expands from the slim vertical ring pill (78 px) to full detail (286 px).
    WidgetSize logical_size() const override;
    WidgetSize collapsed_logical_size() const override { return { kCollapsedWidth, kHeight }; }

    void on_init(const WidgetContext& ctx) override;
    UINT next_tick_delay_ms() const override;
    bool tick() override;
    void render(ID2D1RenderTarget* rt, const WidgetContext& ctx) override;
    void populate_menu(HMENU menu, UINT base_cmd) const override;
    bool on_menu_command(UINT cmd_offset, const WidgetContext& ctx) override;

    bool hit_test_interactive(float lx, float ly) const override;
    bool on_mouse_move(float lx, float ly) override;
    bool on_mouse_leave() override;
    bool on_click(float lx, float ly, const WidgetContext& ctx) override;

    // Compact read-only snapshots for the macOS-style Top Bar & Dynamic Notch drawer.
    float cpu_pct() const { return cpu_pct_; }
    float ram_pct() const { return ram_pct_; }
    double ram_used_gb() const { return ram_used_gb_; }
    double ram_total_gb() const { return ram_total_gb_; }
    bool has_battery() const { return has_battery_; }
    int battery_pct() const { return battery_pct_; }
    bool battery_charging() const { return battery_charging_; }
    float disk_pct() const { return disk_pct_; }
    double disk_used_gb() const { return disk_used_gb_; }
    double disk_total_gb() const { return disk_total_gb_; }
    double rx_bps() const { return rx_bps_; }
    double tx_bps() const { return tx_bps_; }
    std::vector<float> recent_cpu_samples(size_t max_count) const;
    void set_force_expanded(bool force);

private:
    static constexpr float kCollapsedWidth = 78.0f;
    static constexpr float kExpandedWidth  = 286.0f;
    static constexpr float kHeight         = 268.0f;
    static constexpr size_t kHistoryLen    = 48;

    void sample_cpu();
    void sample_memory();
    void sample_storage();
    void sample_network();
    void sample_battery();
    void draw_histogram(
        ID2D1RenderTarget* rt,
        const D2D1_RECT_F& rect,
        const D2D1_COLOR_F& bar_color) const;
    D2D1_RECT_F expand_button_rect() const;

    // Settings
    UINT interval_ms_ = 1000;
    bool show_network_ = true;
    bool pinned_expanded_ = false;
    bool force_expanded_ = false;

    // Smooth expand/collapse animation state (0 = slim pill, 1 = expanded info panel).
    bool hovered_ = false;
    bool btn_hovered_ = false;
    float expand_t_ = 0.0f;
    uint64_t last_anim_ms_ = 0;
    uint64_t last_sample_ms_ = 0;

    // CPU sampling state (GetSystemTimes deltas — near-zero overhead).
    uint64_t prev_idle_ = 0;
    uint64_t prev_kernel_ = 0;
    uint64_t prev_user_ = 0;
    bool has_cpu_prev_ = false;
    float cpu_pct_ = 0.0f;
    std::array<float, kHistoryLen> cpu_history_{};
    size_t history_count_ = 0;
    size_t history_head_ = 0;

    // Memory state
    float ram_pct_ = 0.0f;
    double ram_used_gb_ = 0.0;
    double ram_total_gb_ = 0.0;

    // Disk C: state (used for ring 3 on desktops without a battery).
    float disk_pct_ = 0.0f;
    double disk_used_gb_ = 0.0;
    double disk_total_gb_ = 0.0;

    // Network throughput state (GetIfTable2 64-bit byte counters).
    uint64_t prev_rx_bytes_ = 0;
    uint64_t prev_tx_bytes_ = 0;
    uint64_t prev_net_tick_ms_ = 0;
    bool has_net_prev_ = false;
    double rx_bps_ = 0.0;
    double tx_bps_ = 0.0;

    // Optional laptop battery (used for ring 3 when present).
    bool has_battery_ = false;
    int battery_pct_ = 0;
    bool battery_charging_ = false;

    // Cached text formats
    ComPtr<IDWriteTextFormat> pct_fmt_;
    ComPtr<IDWriteTextFormat> header_fmt_;
    ComPtr<IDWriteTextFormat> value_fmt_;
    ComPtr<IDWriteTextFormat> net_fmt_;
};

} // namespace dw
