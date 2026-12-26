#include "core/weather_service.hpp"

#include <winhttp.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <sstream>

namespace dw {

namespace {

std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

std::string http_get(const wchar_t* host, const wchar_t* path, bool https) {
    std::string body;
    HINTERNET session = WinHttpOpen(L"winBar/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) return body;

    WinHttpSetTimeouts(session, 5000, 5000, 6000, 6000);
    const INTERNET_PORT port = https ? INTERNET_DEFAULT_HTTPS_PORT : INTERNET_DEFAULT_HTTP_PORT;
    HINTERNET connect = WinHttpConnect(session, host, port, 0);
    if (!connect) {
        WinHttpCloseHandle(session);
        return body;
    }

    const DWORD flags = https ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET req = WinHttpOpenRequest(connect, L"GET", path, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (req) {
        if (WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
            WinHttpReceiveResponse(req, nullptr)) {
            DWORD avail = 0;
            while (WinHttpQueryDataAvailable(req, &avail) && avail > 0) {
                if (body.size() > 262144) break; // safety cap 256 KB
                std::string chunk(avail, '\0');
                DWORD read = 0;
                if (WinHttpReadData(req, chunk.data(), avail, &read) && read > 0) {
                    body.append(chunk.data(), read);
                } else {
                    break;
                }
            }
        }
        WinHttpCloseHandle(req);
    }

    WinHttpCloseHandle(connect);
    WinHttpCloseHandle(session);
    return body;
}

// Tiny zero-dependency JSON field extractors (scoped cleanly inside an object substring).
std::string extract_object(const std::string& json, const char* key) {
    const std::string needle = std::string("\"") + key + "\"";
    size_t pos = json.find(needle);
    if (pos == std::string::npos) return {};
    pos = json.find('{', pos + needle.size());
    if (pos == std::string::npos) return {};
    int depth = 0;
    for (size_t i = pos; i < json.size(); ++i) {
        if (json[i] == '{') ++depth;
        else if (json[i] == '}') {
            --depth;
            if (depth == 0) return json.substr(pos, i - pos + 1);
        }
    }
    return {};
}

bool extract_number(const std::string& json, const char* key, double& out) {
    const std::string needle = std::string("\"") + key + "\"";
    size_t pos = json.find(needle);
    if (pos == std::string::npos) return false;
    pos = json.find(':', pos + needle.size());
    if (pos == std::string::npos) return false;
    ++pos;
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t' || json[pos] == '[')) {
        if (json[pos] == '[') { ++pos; break; }
        ++pos;
    }
    char* end = nullptr;
    const double val = std::strtod(json.c_str() + pos, &end);
    if (end == json.c_str() + pos) return false;
    out = val;
    return true;
}

bool extract_string(const std::string& json, const char* key, std::string& out) {
    const std::string needle = std::string("\"") + key + "\"";
    size_t pos = json.find(needle);
    if (pos == std::string::npos) return false;
    pos = json.find(':', pos + needle.size());
    if (pos == std::string::npos) return false;
    pos = json.find('"', pos + 1);
    if (pos == std::string::npos) return false;
    const size_t end = json.find('"', pos + 1);
    if (end == std::string::npos) return false;
    out = json.substr(pos + 1, end - pos - 1);
    return true;
}

std::vector<double> extract_number_array(const std::string& json, const char* key) {
    std::vector<double> out;
    const std::string needle = std::string("\"") + key + "\"";
    size_t pos = json.find(needle);
    if (pos == std::string::npos) return out;
    pos = json.find('[', pos + needle.size());
    if (pos == std::string::npos) return out;
    const size_t end = json.find(']', pos + 1);
    if (end == std::string::npos) return out;
    const std::string arr = json.substr(pos + 1, end - pos - 1);
    const char* p = arr.c_str();
    while (*p) {
        while (*p && (*p == ' ' || *p == ',' || *p == '\t' || *p == '\n' || *p == '\r')) ++p;
        if (!*p) break;
        char* next = nullptr;
        const double v = std::strtod(p, &next);
        if (next == p) break;
        out.push_back(v);
        p = next;
    }
    return out;
}

} // namespace

WeatherService::~WeatherService() {
    stop();
}

std::wstring WeatherService::condition_text(int wmo_code) {
    if (wmo_code == 0) return L"Clear sky";
    if (wmo_code == 1) return L"Mainly clear";
    if (wmo_code == 2) return L"Partly cloudy";
    if (wmo_code == 3) return L"Overcast";
    if (wmo_code == 45 || wmo_code == 48) return L"Foggy";
    if (wmo_code >= 51 && wmo_code <= 57) return L"Drizzle";
    if (wmo_code >= 61 && wmo_code <= 67) return L"Rain";
    if (wmo_code >= 71 && wmo_code <= 77) return L"Snow";
    if (wmo_code >= 80 && wmo_code <= 82) return L"Showers";
    if (wmo_code == 85 || wmo_code == 86) return L"Snow showers";
    if (wmo_code >= 95) return L"Thunderstorm";
    return L"Clear";
}

double WeatherService::format_temp(double temp_c, bool fahrenheit) {
    return fahrenheit ? (temp_c * 9.0 / 5.0 + 32.0) : temp_c;
}

void WeatherService::start(HWND notify_hwnd, UINT notify_msg) {
    notify_hwnd_.store(notify_hwnd);
    notify_msg_.store(notify_msg);
    if (worker_.joinable()) return;
    stop_.store(false);
    worker_ = std::thread([this]() { worker_loop(); });
}

void WeatherService::stop() {
    stop_.store(true);
    cv_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
}

void WeatherService::refresh_now() {
    refresh_req_.store(true);
    cv_.notify_one();
}

WeatherData WeatherService::snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return data_;
}

bool WeatherService::fetch_once(WeatherData& out) {
    // 1. Lightweight IP geolocation lookup (no API key).
    const std::string loc_json = http_get(L"ip-api.com", L"/json/?fields=status,city,lat,lon", false);
    if (loc_json.empty()) return false;

    std::string status;
    std::string city = "Local";
    double lat = 0.0, lon = 0.0;
    if (!extract_string(loc_json, "status", status) || status != "success") return false;
    extract_string(loc_json, "city", city);
    if (!extract_number(loc_json, "lat", lat) || !extract_number(loc_json, "lon", lon)) return false;

    // 2. Open-Meteo current + today's high/low + hourly forecast (free HTTPS, no API key).
    std::array<wchar_t, 512> path{};
    swprintf_s(path.data(), path.size(),
        L"/v1/forecast?latitude=%.4f&longitude=%.4f"
        L"&current=temperature_2m,apparent_temperature,relative_humidity_2m,wind_speed_10m,weather_code,is_day"
        L"&daily=temperature_2m_max,temperature_2m_min"
        L"&hourly=temperature_2m,weather_code&forecast_days=2&timezone=auto",
        lat, lon);

    const std::string wx_json = http_get(L"api.open-meteo.com", path.data(), true);
    if (wx_json.empty()) return false;

    const std::string cur = extract_object(wx_json, "current");
    const std::string daily = extract_object(wx_json, "daily");
    const std::string hourly = extract_object(wx_json, "hourly");
    if (cur.empty()) return false;

    WeatherData w{};
    w.valid = true;
    w.city = utf8_to_wide(city);

    double val = 0.0;
    if (extract_number(cur, "temperature_2m", val)) w.temp_c = val;
    if (extract_number(cur, "apparent_temperature", val)) w.feels_like_c = val;
    if (extract_number(cur, "relative_humidity_2m", val)) w.humidity = static_cast<int>(std::lround(val));
    if (extract_number(cur, "wind_speed_10m", val)) w.wind_kmh = val;
    if (extract_number(cur, "weather_code", val)) w.wmo_code = static_cast<int>(std::lround(val));
    if (extract_number(cur, "is_day", val)) w.is_day = (val > 0.5);

    if (!daily.empty()) {
        if (extract_number(daily, "temperature_2m_max", val)) w.high_c = val;
        if (extract_number(daily, "temperature_2m_min", val)) w.low_c = val;
    }

    if (!hourly.empty()) {
        const auto temps = extract_number_array(hourly, "temperature_2m");
        const auto codes = extract_number_array(hourly, "weather_code");
        SYSTEMTIME st{};
        GetLocalTime(&st);
        const size_t start_idx = static_cast<size_t>(st.wHour + 1);
        for (size_t i = 0; i < 5; ++i) {
            const size_t idx = start_idx + i;
            if (idx >= temps.size()) break;
            HourlyForecast hf{};
            hf.hour = static_cast<int>(idx % 24);
            hf.temp_c = temps[idx];
            hf.wmo_code = (idx < codes.size()) ? static_cast<int>(std::lround(codes[idx])) : w.wmo_code;
            w.hourly.push_back(hf);
        }
    }

    out = std::move(w);
    return true;
}

void WeatherService::worker_loop() {
    while (!stop_.load()) {
        refresh_req_.store(false);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            data_.fetching = true;
        }

        WeatherData fetched{};
        const bool ok = fetch_once(fetched);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (ok) {
                data_ = std::move(fetched);
                data_.fetching = false;
                data_.error = false;
            } else {
                data_.fetching = false;
                data_.error = true;
            }
        }

        HWND target = notify_hwnd_.load();
        UINT msg = notify_msg_.load();
        if (target && msg != 0) {
            PostMessageW(target, msg, 0, 0);
        }

        // Retry in 60s if offline; otherwise refresh calmly every 30 minutes.
        const auto wait_dur = ok ? std::chrono::minutes(30) : std::chrono::seconds(60);
        std::unique_lock<std::mutex> lock(mutex_);
        cv_.wait_for(lock, wait_dur, [this]() {
            return stop_.load() || refresh_req_.load();
        });
    }
}

} // namespace dw
