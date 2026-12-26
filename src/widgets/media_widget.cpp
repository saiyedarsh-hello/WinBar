#include "widgets/media_widget.hpp"

#include <wincodec.h>
#include <shlwapi.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <string>

// Suppress warnings from Windows SDK C++/WinRT headers while keeping our own code at /W4.
#pragma warning(push, 0)
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Media.Control.h>
#include <winrt/Windows.Storage.Streams.h>
#pragma warning(pop)

namespace dw {

namespace {

using winrt::Windows::Media::Control::GlobalSystemMediaTransportControlsSession;
using winrt::Windows::Media::Control::GlobalSystemMediaTransportControlsSessionManager;
using winrt::Windows::Media::Control::GlobalSystemMediaTransportControlsSessionPlaybackStatus;
using winrt::Windows::Storage::Streams::DataReader;
using winrt::Windows::Storage::Streams::IRandomAccessStreamWithContentType;

enum MediaMenuOffset : UINT {
    CMD_TOGGLE_ART      = 0,
    CMD_TOGGLE_PROGRESS = 1,
};

constexpr wchar_t kMediaSection[] = L"widget.media";

bool point_in_rect(float x, float y, const D2D1_RECT_F& r) {
    return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}

D2D1_COLOR_F extract_ambient_color(IWICImagingFactory* wic, IWICBitmapSource* source) {
    D2D1_COLOR_F fallback = D2D1::ColorF(1.00f, 0.31f, 0.10f, 1.0f);
    if (!wic || !source) return fallback;

    ComPtr<IWICBitmapScaler> scaler;
    if (FAILED(wic->CreateBitmapScaler(&scaler))) return fallback;
    if (FAILED(scaler->Initialize(source, 16, 16, WICBitmapInterpolationModeLinear))) return fallback;

    std::array<uint8_t, 16 * 16 * 4> px{};
    if (FAILED(scaler->CopyPixels(nullptr, 16 * 4, static_cast<UINT>(px.size()), px.data()))) {
        return fallback;
    }

    double sum_r = 0.0, sum_g = 0.0, sum_b = 0.0, sum_w = 0.0;
    for (size_t i = 0; i < 16 * 16; ++i) {
        const float b = static_cast<float>(px[i * 4 + 0]) / 255.0f;
        const float g = static_cast<float>(px[i * 4 + 1]) / 255.0f;
        const float r = static_cast<float>(px[i * 4 + 2]) / 255.0f;
        const float max_c = std::max({ r, g, b });
        const float min_c = std::min({ r, g, b });
        const float sat = (max_c > 0.01f) ? ((max_c - min_c) / max_c) : 0.0f;
        const float lum = 0.299f * r + 0.587f * g + 0.114f * b;
        // Favor saturated, mid-bright colors so dark/grey covers still feel atmospheric.
        const double w = static_cast<double>(0.08f + sat * sat * 2.2f) *
                         static_cast<double>(lum > 0.10f && lum < 0.90f ? 1.0f : 0.25f);
        sum_r += r * w;
        sum_g += g * w;
        sum_b += b * w;
        sum_w += w;
    }
    if (sum_w <= 0.001) return fallback;

    float ar = static_cast<float>(sum_r / sum_w);
    float ag = static_cast<float>(sum_g / sum_w);
    float ab = static_cast<float>(sum_b / sum_w);
    // Lift slightly if overall cover is very dark.
    const float peak = std::max({ ar, ag, ab });
    if (peak > 0.02f && peak < 0.65f) {
        const float lift = 0.65f / peak;
        ar = std::min(1.0f, ar * lift);
        ag = std::min(1.0f, ag * lift);
        ab = std::min(1.0f, ab * lift);
    }
    return D2D1::ColorF(ar, ag, ab, 1.0f);
}

std::wstring format_source_name(const std::wstring& aumid) {
    if (aumid.empty()) return L"MEDIA";

    std::wstring lower = aumid;
    CharLowerW(lower.data());
    if (lower.find(L"spotify") != std::wstring::npos) return L"SPOTIFY";
    if (lower.find(L"chrome") != std::wstring::npos) return L"CHROME";
    if (lower.find(L"msedge") != std::wstring::npos || lower.find(L"edge") != std::wstring::npos) return L"EDGE";
    if (lower.find(L"firefox") != std::wstring::npos) return L"FIREFOX";
    if (lower.find(L"brave") != std::wstring::npos) return L"BRAVE";
    if (lower.find(L"applemusic") != std::wstring::npos || lower.find(L"itunes") != std::wstring::npos) return L"APPLE MUSIC";
    if (lower.find(L"vlc") != std::wstring::npos) return L"VLC";
    if (lower.find(L"zunemusic") != std::wstring::npos || lower.find(L"mediaplayer") != std::wstring::npos) return L"MEDIA PLAYER";
    if (lower.find(L"youtube") != std::wstring::npos) return L"YOUTUBE";
    if (lower.find(L"tidal") != std::wstring::npos) return L"TIDAL";
    if (lower.find(L"foobar") != std::wstring::npos) return L"FOOBAR2000";

    // Take the filename stem before '.' or '!' if unrecognized.
    size_t cut = aumid.find_last_of(L"\\/");
    std::wstring name = (cut != std::wstring::npos) ? aumid.substr(cut + 1) : aumid;
    size_t dot = name.find(L'.');
    if (dot != std::wstring::npos) name = name.substr(0, dot);
    size_t bang = name.find(L'!');
    if (bang != std::wstring::npos) name = name.substr(0, bang);
    if (name.size() > 14) name = name.substr(0, 14);
    CharUpperW(name.data());
    return name.empty() ? L"MEDIA" : name;
}

std::wstring format_time_sec(double seconds) {
    if (seconds < 0.0) seconds = 0.0;
    const uint64_t total = static_cast<uint64_t>(seconds);
    const uint64_t h = total / 3600;
    const uint64_t m = (total % 3600) / 60;
    const uint64_t s = total % 60;
    std::array<wchar_t, 32> buf{};
    if (h > 0) {
        swprintf_s(buf.data(), buf.size(), L"%llu:%02llu:%02llu",
            static_cast<unsigned long long>(h),
            static_cast<unsigned long long>(m),
            static_cast<unsigned long long>(s));
    } else {
        swprintf_s(buf.data(), buf.size(), L"%llu:%02llu",
            static_cast<unsigned long long>(m),
            static_cast<unsigned long long>(s));
    }
    return buf.data();
}

std::vector<uint8_t> read_thumbnail_bytes(
    const winrt::Windows::Storage::Streams::IRandomAccessStreamReference& thumb_ref) {
    std::vector<uint8_t> bytes;
    if (!thumb_ref) return bytes;

    try {
        IRandomAccessStreamWithContentType stream = thumb_ref.OpenReadAsync().get();
        if (!stream) return bytes;
        const uint64_t size = stream.Size();
        // Guard against unexpectedly huge album art payloads (cap at 4 MB).
        if (size == 0 || size > 4 * 1024 * 1024) return bytes;

        DataReader reader(stream.GetInputStreamAt(0));
        const uint32_t loaded = reader.LoadAsync(static_cast<uint32_t>(size)).get();
        if (loaded == 0) return bytes;

        bytes.resize(loaded);
        reader.ReadBytes(winrt::array_view<uint8_t>(bytes.data(), bytes.data() + bytes.size()));
        reader.Close();
        stream.Close();
    } catch (...) {
        bytes.clear();
    }
    return bytes;
}

double extrapolated_position_sec(const double base_pos, const bool is_playing, const uint64_t snap_ms, const double dur) {
    if (!is_playing || dur <= 0.0) return std::clamp(base_pos, 0.0, dur > 0.0 ? dur : base_pos);
    const uint64_t now_ms = GetTickCount64();
    const double delta = (now_ms >= snap_ms) ? (static_cast<double>(now_ms - snap_ms) / 1000.0) : 0.0;
    return std::clamp(base_pos + delta, 0.0, dur);
}

void draw_prev_icon(ID2D1RenderTarget* rt, D2D1_POINT_2F c, ID2D1Brush* brush) {
    // Bar on the left + left-pointing triangle.
    rt->FillRoundedRectangle(
        D2D1::RoundedRect(D2D1::RectF(c.x - 5.5f, c.y - 5.0f, c.x - 3.7f, c.y + 5.0f), 0.8f, 0.8f),
        brush);

    ComPtr<ID2D1Factory> factory;
    rt->GetFactory(&factory);
    ComPtr<ID2D1PathGeometry> geo;
    if (!factory || FAILED(factory->CreatePathGeometry(&geo))) return;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(geo->Open(&sink))) return;
    sink->BeginFigure(D2D1::Point2F(c.x - 2.6f, c.y), D2D1_FIGURE_BEGIN_FILLED);
    sink->AddLine(D2D1::Point2F(c.x + 5.2f, c.y - 4.9f));
    sink->AddLine(D2D1::Point2F(c.x + 5.2f, c.y + 4.9f));
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    sink->Close();
    rt->FillGeometry(geo.Get(), brush);
}

void draw_next_icon(ID2D1RenderTarget* rt, D2D1_POINT_2F c, ID2D1Brush* brush) {
    // Right-pointing triangle + bar on the right.
    rt->FillRoundedRectangle(
        D2D1::RoundedRect(D2D1::RectF(c.x + 3.7f, c.y - 5.0f, c.x + 5.5f, c.y + 5.0f), 0.8f, 0.8f),
        brush);

    ComPtr<ID2D1Factory> factory;
    rt->GetFactory(&factory);
    ComPtr<ID2D1PathGeometry> geo;
    if (!factory || FAILED(factory->CreatePathGeometry(&geo))) return;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(geo->Open(&sink))) return;
    sink->BeginFigure(D2D1::Point2F(c.x + 2.6f, c.y), D2D1_FIGURE_BEGIN_FILLED);
    sink->AddLine(D2D1::Point2F(c.x - 5.2f, c.y - 4.9f));
    sink->AddLine(D2D1::Point2F(c.x - 5.2f, c.y + 4.9f));
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    sink->Close();
    rt->FillGeometry(geo.Get(), brush);
}

void draw_play_icon(ID2D1RenderTarget* rt, D2D1_POINT_2F c, ID2D1Brush* brush) {
    ComPtr<ID2D1Factory> factory;
    rt->GetFactory(&factory);
    ComPtr<ID2D1PathGeometry> geo;
    if (!factory || FAILED(factory->CreatePathGeometry(&geo))) return;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(geo->Open(&sink))) return;
    sink->BeginFigure(D2D1::Point2F(c.x - 3.6f, c.y - 5.6f), D2D1_FIGURE_BEGIN_FILLED);
    sink->AddLine(D2D1::Point2F(c.x + 5.6f, c.y));
    sink->AddLine(D2D1::Point2F(c.x - 3.6f, c.y + 5.6f));
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    sink->Close();
    rt->FillGeometry(geo.Get(), brush);
}

void draw_pause_icon(ID2D1RenderTarget* rt, D2D1_POINT_2F c, ID2D1Brush* brush) {
    rt->FillRoundedRectangle(
        D2D1::RoundedRect(D2D1::RectF(c.x - 4.5f, c.y - 5.5f, c.x - 1.3f, c.y + 5.5f), 1.0f, 1.0f),
        brush);
    rt->FillRoundedRectangle(
        D2D1::RoundedRect(D2D1::RectF(c.x + 1.3f, c.y - 5.5f, c.x + 4.5f, c.y + 5.5f), 1.0f, 1.0f),
        brush);
}

void draw_note_placeholder(ID2D1RenderTarget* rt, const D2D1_RECT_F& r, ID2D1Brush* brush) {
    const float cx = (r.left + r.right) * 0.5f;
    const float cy = (r.top + r.bottom) * 0.5f;
    // Minimal stylized double eighth-note icon.
    rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx - 7.5f, cy + 8.5f), 4.5f, 3.5f), brush);
    rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx + 6.5f, cy + 6.0f), 4.5f, 3.5f), brush);
    rt->FillRectangle(D2D1::RectF(cx - 4.5f, cy - 10.5f, cx - 2.3f, cy + 8.5f), brush);
    rt->FillRectangle(D2D1::RectF(cx + 9.5f, cy - 13.0f, cx + 11.7f, cy + 6.0f), brush);

    ComPtr<ID2D1Factory> factory;
    rt->GetFactory(&factory);
    ComPtr<ID2D1PathGeometry> geo;
    if (!factory || FAILED(factory->CreatePathGeometry(&geo))) return;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(geo->Open(&sink))) return;
    sink->BeginFigure(D2D1::Point2F(cx - 4.5f, cy - 11.0f), D2D1_FIGURE_BEGIN_FILLED);
    sink->AddLine(D2D1::Point2F(cx + 11.7f, cy - 13.8f));
    sink->AddLine(D2D1::Point2F(cx + 11.7f, cy - 9.2f));
    sink->AddLine(D2D1::Point2F(cx - 4.5f, cy - 6.4f));
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    sink->Close();
    rt->FillGeometry(geo.Get(), brush);
}

} // namespace

MediaWidget::~MediaWidget() {
    stop_worker();
    album_bitmap_.Reset();
}

void MediaWidget::on_init(const WidgetContext& ctx) {
    if (ctx.config) {
        show_art_ = ctx.config->get_bool(kMediaSection, L"show_art", true);
        show_progress_ = ctx.config->get_bool(kMediaSection, L"show_progress", true);
    }

    if (ctx.graphics) {
        badge_fmt_ = ctx.graphics->create_text_format(
            nullptr, 9.5f, DWRITE_FONT_WEIGHT_BOLD,
            DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);
        title_fmt_ = ctx.graphics->create_text_format(
            nullptr, 14.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD,
            DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);
        artist_fmt_ = ctx.graphics->create_text_format(
            nullptr, 11.5f, DWRITE_FONT_WEIGHT_REGULAR,
            DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);
        time_fmt_ = ctx.graphics->create_text_format(
            nullptr, 9.5f, DWRITE_FONT_WEIGHT_REGULAR,
            DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        time_right_fmt_ = ctx.graphics->create_text_format(
            nullptr, 9.5f, DWRITE_FONT_WEIGHT_REGULAR,
            DWRITE_TEXT_ALIGNMENT_TRAILING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    }

    start_worker();
}

void MediaWidget::start_worker() {
    if (worker_.joinable()) return;
    stop_requested_.store(false);
    worker_ = std::thread([this]() { worker_loop(); });
}

void MediaWidget::stop_worker() {
    stop_requested_.store(true);
    cv_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
}

void MediaWidget::enqueue_action(TransportAction action) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        pending_actions_.push(action);
    }
    cv_.notify_one();
}

void MediaWidget::worker_loop() {
    try {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
    } catch (...) {
        // Apartment may already be initialized on this thread; continue safely.
    }

    GlobalSystemMediaTransportControlsSessionManager manager{ nullptr };
    GlobalSystemMediaTransportControlsSession bound_session{ nullptr };
    winrt::event_token cur_session_tok{};
    winrt::event_token sessions_tok{};
    winrt::event_token playback_tok{};
    winrt::event_token props_tok{};
    bool manager_subscribed = false;
    bool session_subscribed = false;

    auto unbind_session = [&]() {
        if (session_subscribed && bound_session) {
            try { bound_session.PlaybackInfoChanged(playback_tok); } catch (...) {}
            try { bound_session.MediaPropertiesChanged(props_tok); } catch (...) {}
        }
        session_subscribed = false;
        bound_session = nullptr;
    };

    auto wake_worker = [this]() {
        force_refresh_.store(true);
        cv_.notify_one();
    };

    std::wstring last_track_key;
    std::vector<uint8_t> cached_art_bytes;
    uint64_t art_version = 0;

    while (!stop_requested_.load()) {
        force_refresh_.store(false);
        bool state_changed_significantly = false;

        try {
            if (!manager) {
                manager = GlobalSystemMediaTransportControlsSessionManager::RequestAsync().get();
                manager_subscribed = false;
                if (manager) {
                    try {
                        cur_session_tok = manager.CurrentSessionChanged([&](auto&&, auto&&) { wake_worker(); });
                        sessions_tok = manager.SessionsChanged([&](auto&&, auto&&) { wake_worker(); });
                        manager_subscribed = true;
                    } catch (...) {}
                }
            }

            GlobalSystemMediaTransportControlsSession session{ nullptr };
            if (manager) {
                session = manager.GetCurrentSession();
            }

            // Bind instant PlaybackInfoChanged / MediaPropertiesChanged events to the active session.
            if (session != bound_session) {
                unbind_session();
                bound_session = session;
                if (bound_session) {
                    try {
                        playback_tok = bound_session.PlaybackInfoChanged([&](auto&&, auto&&) { wake_worker(); });
                        props_tok = bound_session.MediaPropertiesChanged([&](auto&&, auto&&) { wake_worker(); });
                        session_subscribed = true;
                    } catch (...) {}
                }
            }

            // Execute any queued transport button presses immediately on the worker thread.
            std::queue<TransportAction> actions;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                std::swap(actions, pending_actions_);
            }
            while (!actions.empty() && !stop_requested_.load()) {
                const TransportAction act = actions.front();
                actions.pop();
                if (session) {
                    try {
                        if (act == TransportAction::Previous) {
                            session.TrySkipPreviousAsync().get();
                        } else if (act == TransportAction::TogglePlayPause) {
                            session.TryTogglePlayPauseAsync().get();
                        } else if (act == TransportAction::Next) {
                            session.TrySkipNextAsync().get();
                        }
                    } catch (...) {}
                }
            }

            MediaSnapshot next{};
            if (session) {
                next.has_session = true;
                next.snapshot_tick_ms = GetTickCount64();

                const auto pb = session.GetPlaybackInfo();
                next.is_playing = (pb && pb.PlaybackStatus() == GlobalSystemMediaTransportControlsSessionPlaybackStatus::Playing);

                // If Windows reports Closed/Stopped status, treat session as ended immediately.
                if (pb && pb.PlaybackStatus() == GlobalSystemMediaTransportControlsSessionPlaybackStatus::Closed) {
                    next.has_session = false;
                    next.is_playing = false;
                }

                if (next.has_session) {
                    next.source = format_source_name(std::wstring(session.SourceAppUserModelId().c_str()));

                    const auto props = session.TryGetMediaPropertiesAsync().get();
                    if (props) {
                        next.title = std::wstring(props.Title().c_str());
                        next.artist = std::wstring(props.Artist().c_str());
                        const std::wstring track_key = next.source + L"|" + next.title + L"|" + next.artist;
                        if (track_key != last_track_key) {
                            last_track_key = track_key;
                            cached_art_bytes = read_thumbnail_bytes(props.Thumbnail());
                            ++art_version;
                            state_changed_significantly = true;
                        }
                    } else if (!last_track_key.empty()) {
                        last_track_key.clear();
                        cached_art_bytes.clear();
                        ++art_version;
                        state_changed_significantly = true;
                    }

                    const auto tl = session.GetTimelineProperties();
                    if (tl) {
                        const double start_sec = std::chrono::duration<double>(tl.StartTime()).count();
                        const double end_sec = std::chrono::duration<double>(tl.EndTime()).count();
                        const double pos_sec = std::chrono::duration<double>(tl.Position()).count();
                        if (end_sec > start_sec) {
                            next.duration_sec = end_sec - start_sec;
                            next.position_sec = std::clamp(pos_sec - start_sec, 0.0, next.duration_sec);
                        }
                    }

                    next.art_version = art_version;
                    next.art_bytes = cached_art_bytes;
                }
            }

            if (!next.has_session && !last_track_key.empty()) {
                last_track_key.clear();
                cached_art_bytes.clear();
                ++art_version;
                next.art_version = art_version;
                state_changed_significantly = true;
            }

            const bool prev_playing = worker_is_playing_.exchange(next.is_playing);
            const bool prev_has = worker_has_session_.exchange(next.has_session);
            if (prev_playing != next.is_playing || prev_has != next.has_session) {
                state_changed_significantly = true;
            }

            {
                std::lock_guard<std::mutex> lock(mutex_);
                shared_state_ = std::move(next);
                ++shared_version_;
            }

            // Notify TopBar instantly (sub-20 ms) whenever playback starts, pauses, closes, or changes track!
            if (state_changed_significantly) {
                HWND target = notify_hwnd_.load();
                UINT msg = notify_msg_.load();
                if (target && msg != 0) {
                    PostMessageW(target, msg, 0, 0);
                }
            }
        } catch (...) {
            unbind_session();
            manager = nullptr;
            manager_subscribed = false;
            const bool prev_has = worker_has_session_.exchange(false);
            worker_is_playing_.store(false);
            if (prev_has) {
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    shared_state_ = MediaSnapshot{};
                    ++shared_version_;
                }
                HWND target = notify_hwnd_.load();
                UINT msg = notify_msg_.load();
                if (target && msg != 0) {
                    PostMessageW(target, msg, 0, 0);
                }
            }
        }

        // Fast safety-net poll for browsers that don't always emit SessionsChanged on tab close.
        const int sleep_ms = worker_has_session_.load() ? 500 : 800;
        std::unique_lock<std::mutex> lock(mutex_);
        cv_.wait_for(lock, std::chrono::milliseconds(sleep_ms), [this]() {
            return stop_requested_.load() || force_refresh_.load() || !pending_actions_.empty();
        });
    }

    unbind_session();
    if (manager_subscribed && manager) {
        try { manager.CurrentSessionChanged(cur_session_tok); } catch (...) {}
        try { manager.SessionsChanged(sessions_tok); } catch (...) {}
    }
}

UINT MediaWidget::next_tick_delay_ms() const {
    return worker_is_playing_.load() ? 500u : 1200u;
}

bool MediaWidget::tick() {
    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (shared_version_ != last_seen_version_) {
            ui_state_ = shared_state_;
            last_seen_version_ = shared_version_;
            changed = true;
        }
    }

    if (ui_state_.has_session && ui_state_.is_playing && ui_state_.duration_sec > 0.0 && show_progress_) {
        const double cur_pos = extrapolated_position_sec(
            ui_state_.position_sec, ui_state_.is_playing, ui_state_.snapshot_tick_ms, ui_state_.duration_sec);
        const uint64_t sec_i = static_cast<uint64_t>(cur_pos);
        if (sec_i != last_displayed_sec_) {
            last_displayed_sec_ = sec_i;
            changed = true;
        }
    }

    return changed;
}

D2D1_RECT_F MediaWidget::art_rect() const {
    return D2D1::RectF(16.0f, 16.0f, 74.0f, 74.0f);
}

D2D1_RECT_F MediaWidget::prev_pill_rect() const {
    return D2D1::RectF(16.0f, 108.0f, 97.0f, 136.0f);
}

D2D1_RECT_F MediaWidget::play_pill_rect() const {
    return D2D1::RectF(103.0f, 108.0f, 189.0f, 136.0f);
}

D2D1_RECT_F MediaWidget::next_pill_rect() const {
    return D2D1::RectF(195.0f, 108.0f, 276.0f, 136.0f);
}

MediaWidget::HoverButton MediaWidget::hit_button(float lx, float ly) const {
    if (!ui_state_.has_session) return HoverButton::None;
    if (point_in_rect(lx, ly, play_pill_rect())) return HoverButton::PlayPause;
    if (point_in_rect(lx, ly, prev_pill_rect())) return HoverButton::Prev;
    if (point_in_rect(lx, ly, next_pill_rect())) return HoverButton::Next;
    return HoverButton::None;
}

bool MediaWidget::hit_test_interactive(float lx, float ly) const {
    return hit_button(lx, ly) != HoverButton::None;
}

bool MediaWidget::on_mouse_move(float lx, float ly) {
    const HoverButton next = hit_button(lx, ly);
    if (next == hovered_btn_) return false;
    hovered_btn_ = next;
    return true;
}

bool MediaWidget::on_mouse_leave() {
    const bool changed = (hovered_btn_ != HoverButton::None);
    hovered_btn_ = HoverButton::None;
    return changed;
}

bool MediaWidget::on_click(float lx, float ly, const WidgetContext& /*ctx*/) {
    const HoverButton btn = hit_button(lx, ly);
    if (btn == HoverButton::Prev) {
        enqueue_action(TransportAction::Previous);
        return true;
    }
    if (btn == HoverButton::PlayPause) {
        ui_state_.is_playing = !ui_state_.is_playing;
        worker_is_playing_.store(ui_state_.is_playing);
        enqueue_action(TransportAction::TogglePlayPause);
        return true;
    }
    if (btn == HoverButton::Next) {
        enqueue_action(TransportAction::Next);
        return true;
    }
    return false;
}

void MediaWidget::ensure_album_bitmap(ID2D1RenderTarget* rt, const std::vector<uint8_t>& bytes, uint64_t version) {
    if (cached_rt_ == rt && cached_art_version_ == version) {
        return;
    }
    cached_rt_ = rt;
    cached_art_version_ = version;
    album_bitmap_.Reset();
    has_art_glow_ = false;

    if (bytes.empty()) return;

    ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) {
        return;
    }

    ComPtr<IWICStream> stream;
    if (FAILED(wic->CreateStream(&stream))) return;
    if (FAILED(stream->InitializeFromMemory(
            const_cast<WICInProcPointer>(bytes.data()),
            static_cast<DWORD>(bytes.size())))) {
        return;
    }

    ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(wic->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &decoder))) {
        return;
    }

    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, &frame))) return;

    ComPtr<IWICFormatConverter> converter;
    if (FAILED(wic->CreateFormatConverter(&converter))) return;
    if (FAILED(converter->Initialize(
            frame.Get(),
            GUID_WICPixelFormat32bppPBGRA,
            WICBitmapDitherTypeNone,
            nullptr,
            0.0,
            WICBitmapPaletteTypeCustom))) {
        return;
    }

    art_glow_color_ = extract_ambient_color(wic.Get(), converter.Get());
    has_art_glow_ = true;
    rt->CreateBitmapFromWicBitmap(converter.Get(), nullptr, &album_bitmap_);
}

void MediaWidget::render(ID2D1RenderTarget* rt, const WidgetContext& ctx) {
    const WidgetSize sz = logical_size();
    const AccentPalette accent = get_accent_palette(ctx.accent);

    // Ensure album art & dominant glow color are ready before drawing the card backdrop.
    if (show_art_) {
        ensure_album_bitmap(rt, ui_state_.art_bytes, ui_state_.art_version);
    }

    const D2D1_COLOR_F* glow_ptr = (show_art_ && has_art_glow_) ? &art_glow_color_ : nullptr;
    const float glow_amt = ui_state_.is_playing ? 0.30f : 0.18f;
    GraphicsContext::draw_card_background(
        rt, sz.width, sz.height, 26.0f, accent.primary, ctx.hovered, 1.0f, glow_ptr, glow_amt);

    ComPtr<ID2D1SolidColorBrush> text_primary;
    ComPtr<ID2D1SolidColorBrush> text_muted;
    ComPtr<ID2D1SolidColorBrush> accent_brush;
    ComPtr<ID2D1SolidColorBrush> accent_soft_brush;
    ComPtr<ID2D1SolidColorBrush> pill_brush;
    ComPtr<ID2D1SolidColorBrush> pill_hover_brush;
    ComPtr<ID2D1SolidColorBrush> dark_icon_brush;
    rt->CreateSolidColorBrush(D2D1::ColorF(0.98f, 0.98f, 0.99f, 1.0f), &text_primary);
    rt->CreateSolidColorBrush(D2D1::ColorF(0.74f, 0.76f, 0.82f, 0.82f), &text_muted);
    rt->CreateSolidColorBrush(accent.primary, &accent_brush);
    rt->CreateSolidColorBrush(accent.soft, &accent_soft_brush);
    rt->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.08f), &pill_brush);
    rt->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.16f), &pill_hover_brush);
    rt->CreateSolidColorBrush(D2D1::ColorF(0.05f, 0.05f, 0.07f, 0.98f), &dark_icon_brush);

    const float pad_x = 16.0f;
    const float right_x = sz.width - pad_x;
    const float text_x = show_art_ ? 88.0f : pad_x;

    // Album art thumbnail (rounded squircle) or bold music-note tile.
    if (show_art_) {
        const D2D1_RECT_F ar = art_rect();
        const D2D1_ROUNDED_RECT rounded = D2D1::RoundedRect(ar, 14.0f, 14.0f);

        if (album_bitmap_) {
            const D2D1_SIZE_F bmp_sz = album_bitmap_->GetSize();
            if (bmp_sz.width > 0.0f && bmp_sz.height > 0.0f) {
                ComPtr<ID2D1BitmapBrush> bmp_brush;
                if (SUCCEEDED(rt->CreateBitmapBrush(album_bitmap_.Get(), &bmp_brush))) {
                    const float dest_w = ar.right - ar.left;
                    const float dest_h = ar.bottom - ar.top;
                    const float scale = std::max(dest_w / bmp_sz.width, dest_h / bmp_sz.height);
                    const float offset_x = ar.left + (dest_w - bmp_sz.width * scale) * 0.5f;
                    const float offset_y = ar.top + (dest_h - bmp_sz.height * scale) * 0.5f;
                    bmp_brush->SetTransform(
                        D2D1::Matrix3x2F::Scale(scale, scale) * D2D1::Matrix3x2F::Translation(offset_x, offset_y));
                    bmp_brush->SetInterpolationMode(D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                    rt->FillRoundedRectangle(rounded, bmp_brush.Get());
                }
            }
        } else {
            if (accent_soft_brush) {
                rt->FillRoundedRectangle(rounded, accent_soft_brush.Get());
            }
            if (accent_brush) {
                draw_note_placeholder(rt, ar, accent_brush.Get());
            }
        }

        ComPtr<ID2D1SolidColorBrush> art_border;
        if (SUCCEEDED(rt->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.18f), &art_border))) {
            rt->DrawRoundedRectangle(rounded, art_border.Get(), 1.0f);
        }
    }

    // Source badge row + crisp 3-bar mini equalizer glyph on far right when playing.
    const std::wstring badge_text = ui_state_.has_session
        ? (ui_state_.source + (ui_state_.is_playing ? L" · PLAYING" : L" · PAUSED"))
        : L"NOW PLAYING";
    if (badge_fmt_ && text_muted) {
        rt->DrawText(
            badge_text.c_str(),
            static_cast<UINT32>(badge_text.size()),
            badge_fmt_.Get(),
            D2D1::RectF(text_x, 17.0f, right_x - 24.0f, 31.0f),
            text_muted.Get());
    }
    if (accent_brush) {
        const float eq_x = right_x - 14.0f;
        const float eq_base = 28.0f;
        const D2D1_COLOR_F eq_col = ui_state_.is_playing ? accent.primary : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.25f);
        ComPtr<ID2D1SolidColorBrush> eq_brush;
        if (SUCCEEDED(rt->CreateSolidColorBrush(eq_col, &eq_brush))) {
            const float h1 = ui_state_.is_playing ? 6.0f : 3.5f;
            const float h2 = ui_state_.is_playing ? 11.0f : 5.0f;
            const float h3 = ui_state_.is_playing ? 7.5f : 3.0f;
            rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(eq_x, eq_base - h1, eq_x + 2.6f, eq_base), 1.3f, 1.3f), eq_brush.Get());
            rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(eq_x + 4.4f, eq_base - h2, eq_x + 7.0f, eq_base), 1.3f, 1.3f), eq_brush.Get());
            rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(eq_x + 8.8f, eq_base - h3, eq_x + 11.4f, eq_base), 1.3f, 1.3f), eq_brush.Get());
        }
    }

    // Track title & artist (high contrast, clean ellipsis).
    const std::wstring title = ui_state_.has_session
        ? (ui_state_.title.empty() ? L"Unknown Track" : ui_state_.title)
        : L"Nothing playing";
    const std::wstring artist = ui_state_.has_session
        ? (ui_state_.artist.empty() ? L"Media session active" : ui_state_.artist)
        : L"Start Spotify, YouTube, or VLC";

    if (title_fmt_ && text_primary) {
        rt->DrawText(
            title.c_str(),
            static_cast<UINT32>(title.size()),
            title_fmt_.Get(),
            D2D1::RectF(text_x, 31.0f, right_x, 53.0f),
            text_primary.Get());
    }
    if (artist_fmt_ && text_muted) {
        rt->DrawText(
            artist.c_str(),
            static_cast<UINT32>(artist.size()),
            artist_fmt_.Get(),
            D2D1::RectF(text_x, 51.0f, right_x, 69.0f),
            text_muted.Get());
    }

    // Slim progress bar + timestamps right above the transport dock.
    if (show_progress_) {
        const D2D1_COLOR_F track_col = D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.12f);
        const bool has_dur = ui_state_.has_session && ui_state_.duration_sec > 0.0;
        const double pos = has_dur
            ? extrapolated_position_sec(ui_state_.position_sec, ui_state_.is_playing, ui_state_.snapshot_tick_ms, ui_state_.duration_sec)
            : 0.0;
        const float frac = has_dur ? static_cast<float>(pos / ui_state_.duration_sec) : 0.0f;

        if (has_dur && time_fmt_ && time_right_fmt_ && text_muted) {
            const std::wstring elapsed_s = format_time_sec(pos);
            const std::wstring total_s = format_time_sec(ui_state_.duration_sec);
            rt->DrawText(
                elapsed_s.c_str(),
                static_cast<UINT32>(elapsed_s.size()),
                time_fmt_.Get(),
                D2D1::RectF(pad_x, 82.0f, pad_x + 42.0f, 99.0f),
                text_muted.Get());
            rt->DrawText(
                total_s.c_str(),
                static_cast<UINT32>(total_s.size()),
                time_right_fmt_.Get(),
                D2D1::RectF(right_x - 42.0f, 82.0f, right_x, 99.0f),
                text_muted.Get());
            GraphicsContext::draw_progress_bar(
                rt,
                D2D1::RectF(pad_x + 44.0f, 89.0f, right_x - 44.0f, 92.5f),
                frac,
                accent.primary,
                track_col);
        } else {
            GraphicsContext::draw_progress_bar(
                rt,
                D2D1::RectF(pad_x, 89.0f, right_x, 92.5f),
                0.0f,
                accent.primary,
                track_col);
        }
    }

    // Bottom full-width 3-pill hardware transport dock (inspired by the Bach music widget).
    const D2D1_RECT_F pr = prev_pill_rect();
    const D2D1_RECT_F mr = play_pill_rect();
    const D2D1_RECT_F nr = next_pill_rect();

    auto center_of = [](const D2D1_RECT_F& r) {
        return D2D1::Point2F((r.left + r.right) * 0.5f, (r.top + r.bottom) * 0.5f);
    };

    const bool active = ui_state_.has_session;
    if (pill_brush && pill_hover_brush) {
        rt->FillRoundedRectangle(
            D2D1::RoundedRect(pr, 11.0f, 11.0f),
            (active && hovered_btn_ == HoverButton::Prev) ? pill_hover_brush.Get() : pill_brush.Get());
        rt->FillRoundedRectangle(
            D2D1::RoundedRect(nr, 11.0f, 11.0f),
            (active && hovered_btn_ == HoverButton::Next) ? pill_hover_brush.Get() : pill_brush.Get());
    }

    // Center Play/Pause pill in bold vibrant accent color (subtle dim when idle).
    const D2D1_COLOR_F play_bg = active
        ? (hovered_btn_ == HoverButton::PlayPause
            ? D2D1::ColorF(
                std::min(1.0f, accent.primary.r + 0.10f),
                std::min(1.0f, accent.primary.g + 0.10f),
                std::min(1.0f, accent.primary.b + 0.10f),
                1.0f)
            : accent.primary)
        : D2D1::ColorF(accent.primary.r, accent.primary.g, accent.primary.b, 0.28f);
    ComPtr<ID2D1SolidColorBrush> play_pill_brush;
    if (SUCCEEDED(rt->CreateSolidColorBrush(play_bg, &play_pill_brush))) {
        rt->FillRoundedRectangle(D2D1::RoundedRect(mr, 11.0f, 11.0f), play_pill_brush.Get());
    }

    ComPtr<ID2D1SolidColorBrush> side_icon_brush;
    rt->CreateSolidColorBrush(
        active ? D2D1::ColorF(0.95f, 0.96f, 0.98f, 0.94f) : D2D1::ColorF(0.75f, 0.77f, 0.82f, 0.42f),
        &side_icon_brush);

    if (side_icon_brush) {
        draw_prev_icon(rt, center_of(pr), side_icon_brush.Get());
        draw_next_icon(rt, center_of(nr), side_icon_brush.Get());
    }
    if (dark_icon_brush) {
        if (ui_state_.is_playing) {
            draw_pause_icon(rt, center_of(mr), dark_icon_brush.Get());
        } else {
            draw_play_icon(rt, center_of(mr), dark_icon_brush.Get());
        }
    }
}

void MediaWidget::populate_menu(HMENU menu, UINT base_cmd) const {
    AppendMenuW(menu, MF_STRING | (show_art_ ? MF_CHECKED : 0), base_cmd + CMD_TOGGLE_ART, L"Show Album Art");
    AppendMenuW(menu, MF_STRING | (show_progress_ ? MF_CHECKED : 0), base_cmd + CMD_TOGGLE_PROGRESS, L"Show Progress Bar");
}

bool MediaWidget::on_menu_command(UINT cmd_offset, const WidgetContext& ctx) {
    if (cmd_offset == CMD_TOGGLE_ART) {
        show_art_ = !show_art_;
        if (ctx.config) ctx.config->set_bool(kMediaSection, L"show_art", show_art_);
        return true;
    }
    if (cmd_offset == CMD_TOGGLE_PROGRESS) {
        show_progress_ = !show_progress_;
        if (ctx.config) ctx.config->set_bool(kMediaSection, L"show_progress", show_progress_);
        return true;
    }
    return false;
}

} // namespace dw
