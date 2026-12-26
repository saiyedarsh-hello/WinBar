#pragma once

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>

#include <string>
#include <vector>

namespace dw {

struct AudioAppSession {
    std::wstring id;         // session instance identifier
    std::wstring name;       // friendly display name (e.g. "Spotify", "Chrome")
    DWORD pid = 0;
    float volume = 1.0f;     // 0.0..1.0
    bool muted = false;
};

// Lightweight Windows Core Audio wrapper for Master volume/mute and per-app Volume Mixer.
class AudioMixer {
public:
    AudioMixer() = default;
    ~AudioMixer() = default;

    // Master endpoint controls.
    bool get_master(float& out_vol, bool& out_muted, std::wstring& out_device_name) const;
    bool set_master_volume(float vol) const;
    bool set_master_muted(bool muted) const;
    bool toggle_master_mute() const;

    // Per-app active audio sessions (Volume Mixer).
    std::vector<AudioAppSession> get_app_sessions() const;
    bool set_app_volume(const std::wstring& session_id, float vol) const;
    bool set_app_muted(const std::wstring& session_id, bool muted) const;
};

} // namespace dw
