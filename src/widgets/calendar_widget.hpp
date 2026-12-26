#pragma once

#include "core/widget.hpp"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace dw {

struct CalendarTask {
    std::wstring text;
    bool done = false;
};

struct CalendarDateKey {
    int year = 2026;
    int month = 1; // 1..12
    int day = 1;   // 1..31

    bool operator==(const CalendarDateKey& o) const {
        return year == o.year && month == o.month && day == o.day;
    }

    std::wstring to_string() const;
};

struct CalendarDateKeyHash {
    size_t operator()(const CalendarDateKey& k) const {
        return (static_cast<size_t>(k.year) * 10000u) +
               (static_cast<size_t>(k.month) * 100u) +
               static_cast<size_t>(k.day);
    }
};

// iOS-inspired Calendar + Per-Day Tasks data store (reused by both Top Bar notch drawer and registry).
// Persists tasks as plain UTF-8 lines in %APPDATA%\DeskWidgets\tasks.txt.
class CalendarWidget final : public IWidget {
public:
    std::wstring id() const override { return L"calendar"; }
    std::wstring display_name() const override { return L"Calendar"; }
    WidgetSize logical_size() const override { return { 292.0f, 224.0f }; }

    void on_init(const WidgetContext& ctx) override;
    UINT next_tick_delay_ms() const override { return 60000u; }
    bool tick() override;
    void render(ID2D1RenderTarget* rt, const WidgetContext& ctx) override;

    // Calendar navigation & date helpers.
    int view_year() const { return view_year_; }
    int view_month() const { return view_month_; }
    CalendarDateKey today() const { return today_; }
    CalendarDateKey selected_date() const { return selected_; }

    void prev_month();
    void next_month();
    void go_to_today();
    void select_date(const CalendarDateKey& date);

    // Per-day task operations (saved automatically to tasks.txt).
    const std::vector<CalendarTask>* tasks_for(const CalendarDateKey& date) const;
    int pending_count_for(const CalendarDateKey& date) const;
    bool has_tasks_for(const CalendarDateKey& date) const;
    void add_task(const CalendarDateKey& date, const std::wstring& text);
    void toggle_task(const CalendarDateKey& date, size_t index);
    void delete_task(const CalendarDateKey& date, size_t index);

    static int days_in_month(int year, int month);
    static int first_weekday_of_month(int year, int month); // 0=Sun..6=Sat
    static const wchar_t* month_name(int month);

private:
    void load_tasks();
    void save_tasks() const;
    void refresh_today();

    std::wstring tasks_path_;
    CalendarDateKey today_{};
    CalendarDateKey selected_{};
    int view_year_ = 2026;
    int view_month_ = 12;

    std::unordered_map<CalendarDateKey, std::vector<CalendarTask>, CalendarDateKeyHash> tasks_;

    // Cached text formats for standalone offscreen render/self-test.
    ComPtr<IDWriteTextFormat> title_fmt_;
    ComPtr<IDWriteTextFormat> day_fmt_;
};

} // namespace dw
