#include "core/audio_mixer.hpp"

#include <mmdeviceapi.h>
#include <endpointvolume.h>
#include <audiopolicy.h>
#include <functiondiscoverykeys_devpkey.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>

namespace dw {

namespace {

using Microsoft::WRL::ComPtr;

ComPtr<IMMDevice> get_default_render_device() {
    ComPtr<IMMDeviceEnumerator> enumerator;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator)))) {
        return nullptr;
    }
    ComPtr<IMMDevice> device;
    if (FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eMultimedia, &device))) {
        return nullptr;
    }
    return device;
}

std::wstring friendly_app_name(DWORD pid, const std::wstring& session_display) {
    if (!session_display.empty() && session_display[0] != L'@') {
        if (session_display.size() > 26) return session_display.substr(0, 26);
        return session_display;
    }
    if (pid == 0) return L"System Sounds";

    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!proc) return L"App Audio";

    std::array<wchar_t, MAX_PATH> path{};
    DWORD len = static_cast<DWORD>(path.size());
    std::wstring name = L"App Audio";
    if (QueryFullProcessImageNameW(proc, 0, path.data(), &len) && len > 0) {
        std::wstring full(path.data(), len);
        const size_t slash = full.find_last_of(L"\\/");
        std::wstring file = (slash != std::wstring::npos) ? full.substr(slash + 1) : full;
        const size_t dot = file.find_last_of(L'.');
        if (dot != std::wstring::npos) file = file.substr(0, dot);
        if (!file.empty()) {
            // Capitalize first letter cleanly.
            if (file[0] >= L'a' && file[0] <= L'z') file[0] = static_cast<wchar_t>(file[0] - L'a' + L'A');
            name = file;
        }
    }
    CloseHandle(proc);
    return name;
}

} // namespace

bool AudioMixer::get_master(float& out_vol, bool& out_muted, std::wstring& out_device_name) const {
    out_vol = 0.0f;
    out_muted = false;
    out_device_name = L"Speakers";

    ComPtr<IMMDevice> device = get_default_render_device();
    if (!device) return false;

    ComPtr<IAudioEndpointVolume> epv;
    if (FAILED(device->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(epv.GetAddressOf())))) {
        return false;
    }

    float vol = 0.0f;
    BOOL muted = FALSE;
    epv->GetMasterVolumeLevelScalar(&vol);
    epv->GetMute(&muted);
    out_vol = std::clamp(vol, 0.0f, 1.0f);
    out_muted = (muted != FALSE);

    ComPtr<IPropertyStore> props;
    if (SUCCEEDED(device->OpenPropertyStore(STGM_READ, &props))) {
        PROPVARIANT pv{};
        PropVariantInit(&pv);
        if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &pv)) && pv.vt == VT_LPWSTR && pv.pwszVal) {
            out_device_name = pv.pwszVal;
        }
        PropVariantClear(&pv);
    }
    return true;
}

bool AudioMixer::set_master_volume(float vol) const {
    ComPtr<IMMDevice> device = get_default_render_device();
    if (!device) return false;
    ComPtr<IAudioEndpointVolume> epv;
    if (FAILED(device->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(epv.GetAddressOf())))) {
        return false;
    }
    const float clamped = std::clamp(vol, 0.0f, 1.0f);
    const HRESULT hr = epv->SetMasterVolumeLevelScalar(clamped, nullptr);
    if (clamped > 0.005f) {
        epv->SetMute(FALSE, nullptr);
    }
    return SUCCEEDED(hr);
}

bool AudioMixer::set_master_muted(bool muted) const {
    ComPtr<IMMDevice> device = get_default_render_device();
    if (!device) return false;
    ComPtr<IAudioEndpointVolume> epv;
    if (FAILED(device->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(epv.GetAddressOf())))) {
        return false;
    }
    return SUCCEEDED(epv->SetMute(muted ? TRUE : FALSE, nullptr));
}

bool AudioMixer::toggle_master_mute() const {
    float vol = 0.0f;
    bool muted = false;
    std::wstring dev;
    if (!get_master(vol, muted, dev)) return false;
    return set_master_muted(!muted);
}

std::vector<AudioAppSession> AudioMixer::get_app_sessions() const {
    std::vector<AudioAppSession> result;
    ComPtr<IMMDevice> device = get_default_render_device();
    if (!device) return result;

    ComPtr<IAudioSessionManager2> mgr;
    if (FAILED(device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(mgr.GetAddressOf())))) {
        return result;
    }

    ComPtr<IAudioSessionEnumerator> enumerator;
    if (FAILED(mgr->GetSessionEnumerator(&enumerator)) || !enumerator) {
        return result;
    }

    int count = 0;
    if (FAILED(enumerator->GetCount(&count))) return result;

    for (int i = 0; i < count; ++i) {
        ComPtr<IAudioSessionControl> ctl;
        if (FAILED(enumerator->GetSession(i, &ctl)) || !ctl) continue;

        AudioSessionState state = AudioSessionStateExpired;
        if (FAILED(ctl->GetState(&state)) || state == AudioSessionStateExpired) continue;

        ComPtr<IAudioSessionControl2> ctl2;
        if (FAILED(ctl.As(&ctl2))) continue;

        DWORD pid = 0;
        ctl2->GetProcessId(&pid);
        const bool is_system = (ctl2->IsSystemSoundsSession() == S_OK);
        if (is_system && state != AudioSessionStateActive) continue;

        LPWSTR id_raw = nullptr;
        std::wstring sid;
        if (SUCCEEDED(ctl2->GetSessionInstanceIdentifier(&id_raw)) && id_raw) {
            sid = id_raw;
            CoTaskMemFree(id_raw);
        }

        LPWSTR disp_raw = nullptr;
        std::wstring disp;
        if (SUCCEEDED(ctl->GetDisplayName(&disp_raw)) && disp_raw) {
            disp = disp_raw;
            CoTaskMemFree(disp_raw);
        }

        ComPtr<ISimpleAudioVolume> sav;
        if (FAILED(ctl.As(&sav))) continue;

        float vol = 1.0f;
        BOOL muted = FALSE;
        sav->GetMasterVolume(&vol);
        sav->GetMute(&muted);

        AudioAppSession app{};
        app.id = sid;
        app.pid = pid;
        app.name = is_system ? L"System Sounds" : friendly_app_name(pid, disp);
        app.volume = std::clamp(vol, 0.0f, 1.0f);
        app.muted = (muted != FALSE);

        // Deduplicate inactive duplicate Chrome/Edge entries with identical name.
        bool dup = false;
        for (const auto& existing : result) {
            if (existing.id == app.id) {
                dup = true;
                break;
            }
        }
        if (!dup) {
            result.push_back(std::move(app));
        }
    }
    return result;
}

bool AudioMixer::set_app_volume(const std::wstring& session_id, float vol) const {
    ComPtr<IMMDevice> device = get_default_render_device();
    if (!device) return false;
    ComPtr<IAudioSessionManager2> mgr;
    if (FAILED(device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(mgr.GetAddressOf())))) {
        return false;
    }
    ComPtr<IAudioSessionEnumerator> enumerator;
    if (FAILED(mgr->GetSessionEnumerator(&enumerator)) || !enumerator) return false;

    int count = 0;
    if (FAILED(enumerator->GetCount(&count))) return false;
    const float clamped = std::clamp(vol, 0.0f, 1.0f);

    for (int i = 0; i < count; ++i) {
        ComPtr<IAudioSessionControl> ctl;
        if (FAILED(enumerator->GetSession(i, &ctl)) || !ctl) continue;
        ComPtr<IAudioSessionControl2> ctl2;
        if (FAILED(ctl.As(&ctl2))) continue;

        LPWSTR id_raw = nullptr;
        std::wstring sid;
        if (SUCCEEDED(ctl2->GetSessionInstanceIdentifier(&id_raw)) && id_raw) {
            sid = id_raw;
            CoTaskMemFree(id_raw);
        }
        if (sid != session_id) continue;

        ComPtr<ISimpleAudioVolume> sav;
        if (FAILED(ctl.As(&sav))) return false;
        const HRESULT hr = sav->SetMasterVolume(clamped, nullptr);
        if (clamped > 0.005f) sav->SetMute(FALSE, nullptr);
        return SUCCEEDED(hr);
    }
    return false;
}

bool AudioMixer::set_app_muted(const std::wstring& session_id, bool muted) const {
    ComPtr<IMMDevice> device = get_default_render_device();
    if (!device) return false;
    ComPtr<IAudioSessionManager2> mgr;
    if (FAILED(device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(mgr.GetAddressOf())))) {
        return false;
    }
    ComPtr<IAudioSessionEnumerator> enumerator;
    if (FAILED(mgr->GetSessionEnumerator(&enumerator)) || !enumerator) return false;

    int count = 0;
    if (FAILED(enumerator->GetCount(&count))) return false;

    for (int i = 0; i < count; ++i) {
        ComPtr<IAudioSessionControl> ctl;
        if (FAILED(enumerator->GetSession(i, &ctl)) || !ctl) continue;
        ComPtr<IAudioSessionControl2> ctl2;
        if (FAILED(ctl.As(&ctl2))) continue;

        LPWSTR id_raw = nullptr;
        std::wstring sid;
        if (SUCCEEDED(ctl2->GetSessionInstanceIdentifier(&id_raw)) && id_raw) {
            sid = id_raw;
            CoTaskMemFree(id_raw);
        }
        if (sid != session_id) continue;

        ComPtr<ISimpleAudioVolume> sav;
        if (FAILED(ctl.As(&sav))) return false;
        return SUCCEEDED(sav->SetMute(muted ? TRUE : FALSE, nullptr));
    }
    return false;
}

} // namespace dw
