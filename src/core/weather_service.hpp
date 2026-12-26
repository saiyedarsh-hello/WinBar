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

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace dw {

struct HourlyForecast {
    int hour = 0;          // 0..23
    double temp_c = 0.0;
    int wmo_code = 0;
};

struct WeatherData {
    bool valid = false;
    bool fetching = false;
    bool error = false;
    std::wstring city;
    double temp_c = 0.0;
    double feels_like_c = 0.0;
    double high_c = 0.0;
    double low_c = 0.0;
    int humidity = 0;
    double wind_kmh = 0.0;
    int wmo_code = 0;
    bool is_day = true;
    std::vector<HourlyForecast> hourly;
};

// Lightweight zero-dependency background WinHTTP weather fetcher.
// Uses ip-api.com (city/lat/lon) + Open-Meteo (free, no API key required).
// Refreshes on startup, every 30 minutes, or when refresh_now() is called.
class WeatherService {
public:
    WeatherService() = default;
    ~WeatherService();

    void start(HWND notify_hwnd, UINT notify_msg);
    void stop();
    void refresh_now();
    WeatherData snapshot() const;

    static std::wstring condition_text(int wmo_code);
    static double format_temp(double temp_c, bool fahrenheit);

private:
    void worker_loop();
    bool fetch_once(WeatherData& out);

    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::atomic<bool> stop_{ false };
    std::atomic<bool> refresh_req_{ false };
    std::atomic<HWND> notify_hwnd_{ nullptr };
    std::atomic<UINT> notify_msg_{ 0 };
    WeatherData data_;
    std::thread worker_;
};

} // namespace dw
