#pragma once

#include "core/widget.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <vector>

namespace dw {

class MediaWidget final : public IWidget {
public:
    MediaWidget() = default;
    ~MediaWidget() override;

    std::wstring id() const override { return L"media"; }
    std::wstring display_name() const override { return L"Now Playing"; }
    WidgetSize logical_size() const override { return { 292.0f, 150.0f }; }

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

    // Lightweight read-only snapshots & actions for the macOS-style Top Bar & Dynamic Notch drawer.
    bool has_session() const { return ui_state_.has_session; }
    bool is_playing() const { return ui_state_.is_playing; }
    const std::wstring& title() const { return ui_state_.title; }
    const std::wstring& artist() const { return ui_state_.artist; }
    const std::wstring& source() const { return ui_state_.source; }
    double position_sec() const { return ui_state_.position_sec; }
    double duration_sec() const { return ui_state_.duration_sec; }
    uint64_t snapshot_tick_ms() const { return ui_state_.snapshot_tick_ms; }
    uint64_t art_version() const { return ui_state_.art_version; }
    const std::vector<uint8_t>& art_bytes() const { return ui_state_.art_bytes; }
    void set_notify_target(HWND hwnd, UINT msg) {
        notify_hwnd_.store(hwnd);
        notify_msg_.store(msg);
    }

    void skip_previous() { enqueue_action(TransportAction::Previous); }
    void toggle_play_pause() {
        ui_state_.is_playing = !ui_state_.is_playing;
        worker_is_playing_.store(ui_state_.is_playing);
        enqueue_action(TransportAction::TogglePlayPause);
    }
    void skip_next() { enqueue_action(TransportAction::Next); }

private:
    enum class TransportAction {
        Previous,
        TogglePlayPause,
        Next,
    };

    enum class HoverButton {
        None,
        Prev,
        PlayPause,
        Next,
    };

    struct MediaSnapshot {
        bool has_session = false;
        bool is_playing = false;
        std::wstring title;
        std::wstring artist;
        std::wstring source;
        double position_sec = 0.0;
        double duration_sec = 0.0;
        uint64_t snapshot_tick_ms = 0;
        uint64_t art_version = 0;
        std::vector<uint8_t> art_bytes;
    };

    void start_worker();
    void stop_worker();
    void worker_loop();
    void enqueue_action(TransportAction action);
    HoverButton hit_button(float lx, float ly) const;
    D2D1_RECT_F art_rect() const;
    D2D1_RECT_F prev_pill_rect() const;
    D2D1_RECT_F play_pill_rect() const;
    D2D1_RECT_F next_pill_rect() const;
    void ensure_album_bitmap(ID2D1RenderTarget* rt, const std::vector<uint8_t>& bytes, uint64_t version);

    // Settings
    bool show_art_ = true;
    bool show_progress_ = true;

    // UI-side cached state (compared to skip redundant redraws).
    MediaSnapshot ui_state_;
    uint64_t last_displayed_sec_ = static_cast<uint64_t>(-1);
    HoverButton hovered_btn_ = HoverButton::None;
    uint64_t last_seen_version_ = 0;

    // Cached bitmap + extracted dominant ambient tint for album art.
    ComPtr<ID2D1Bitmap> album_bitmap_;
    D2D1_COLOR_F art_glow_color_ = D2D1::ColorF(1.00f, 0.31f, 0.10f, 1.0f);
    bool has_art_glow_ = false;
    uint64_t cached_art_version_ = 0;
    ID2D1RenderTarget* cached_rt_ = nullptr;

    // Cached text formats.
    ComPtr<IDWriteTextFormat> badge_fmt_;
    ComPtr<IDWriteTextFormat> title_fmt_;
    ComPtr<IDWriteTextFormat> artist_fmt_;
    ComPtr<IDWriteTextFormat> time_fmt_;
    ComPtr<IDWriteTextFormat> time_right_fmt_;

    // Background WinRT GSMTC worker thread.
    std::mutex mutex_;
    std::condition_variable cv_;
    std::atomic<bool> stop_requested_{ false };
    std::atomic<bool> force_refresh_{ false };
    std::atomic<bool> worker_is_playing_{ false };
    std::atomic<bool> worker_has_session_{ false };
    std::atomic<HWND> notify_hwnd_{ nullptr };
    std::atomic<UINT> notify_msg_{ 0 };
    std::queue<TransportAction> pending_actions_;
    MediaSnapshot shared_state_;
    uint64_t shared_version_ = 0;
    std::thread worker_;
};

} // namespace dw
