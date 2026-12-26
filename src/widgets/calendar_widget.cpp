#include "widgets/calendar_widget.hpp"

#include <shlobj.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <fstream>
#include <sstream>

namespace dw {

namespace {

std::wstring sanitize_task_text(const std::wstring& raw) {
    std::wstring out;
    out.reserve(raw.size());
    for (wchar_t ch : raw) {
        if (ch == L'\t' || ch == L'\r' || ch == L'\n') {
            out.push_back(L' ');
        } else {
            out.push_back(ch);
        }
    }
    const size_t first = out.find_first_not_of(L" ");
    if (first == std::wstring::npos) return {};
    const size_t last = out.find_last_not_of(L" ");
    return out.substr(first, last - first + 1);
}

std::string to_utf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::wstring from_utf8(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

bool parse_date_key(const std::string& s, CalendarDateKey& out) {
    int y = 0, m = 0, d = 0;
    if (sscanf_s(s.c_str(), "%d-%d-%d", &y, &m, &d) != 3) return false;
    if (y < 1970 || y > 2200 || m < 1 || m > 12 || d < 1 || d > 31) return false;
    out = { y, m, d };
    return true;
}

} // namespace

std::wstring CalendarDateKey::to_string() const {
    std::array<wchar_t, 16> buf{};
    swprintf_s(buf.data(), buf.size(), L"%04d-%02d-%02d", year, month, day);
    return buf.data();
}

int CalendarWidget::days_in_month(int year, int month) {
    static constexpr int kDays[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if (month < 1 || month > 12) return 30;
    if (month == 2) {
        const bool leap = (year % 4 == 0 && year % 100 != 0) || (year % 400 == 0);
        return leap ? 29 : 28;
    }
    return kDays[month - 1];
}

int CalendarWidget::first_weekday_of_month(int year, int month) {
    // Sakamoto's algorithm -> 0=Sun, 1=Mon, ..., 6=Sat.
    static constexpr int t[12] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };
    int y = year;
    if (month < 3) --y;
    return (y + y / 4 - y / 100 + y / 400 + t[month - 1] + 1) % 7;
}

const wchar_t* CalendarWidget::month_name(int month) {
    static constexpr const wchar_t* kNames[12] = {
        L"January", L"February", L"March", L"April", L"May", L"June",
        L"July", L"August", L"September", L"October", L"November", L"December"
    };
    if (month < 1 || month > 12) return L"";
    return kNames[month - 1];
}

void CalendarWidget::refresh_today() {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    today_ = { st.wYear, st.wMonth, st.wDay };
}

void CalendarWidget::on_init(const WidgetContext& ctx) {
    refresh_today();
    selected_ = today_;
    view_year_ = today_.year;
    view_month_ = today_.month;

    PWSTR appdata = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &appdata)) && appdata) {
        std::wstring dir = std::wstring(appdata) + L"\\DeskWidgets";
        CoTaskMemFree(appdata);
        CreateDirectoryW(dir.c_str(), nullptr);
        tasks_path_ = dir + L"\\tasks.txt";
    }
    load_tasks();

    if (ctx.graphics) {
        title_fmt_ = ctx.graphics->create_text_format(
            nullptr, 15.0f, DWRITE_FONT_WEIGHT_BOLD,
            DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        day_fmt_ = ctx.graphics->create_text_format(
            nullptr, 11.0f, DWRITE_FONT_WEIGHT_MEDIUM,
            DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    }
}

bool CalendarWidget::tick() {
    const CalendarDateKey old_today = today_;
    refresh_today();
    return !(today_ == old_today);
}

void CalendarWidget::prev_month() {
    --view_month_;
    if (view_month_ < 1) {
        view_month_ = 12;
        --view_year_;
    }
}

void CalendarWidget::next_month() {
    ++view_month_;
    if (view_month_ > 12) {
        view_month_ = 1;
        ++view_year_;
    }
}

void CalendarWidget::go_to_today() {
    refresh_today();
    selected_ = today_;
    view_year_ = today_.year;
    view_month_ = today_.month;
}

void CalendarWidget::select_date(const CalendarDateKey& date) {
    selected_ = date;
    view_year_ = date.year;
    view_month_ = date.month;
}

const std::vector<CalendarTask>* CalendarWidget::tasks_for(const CalendarDateKey& date) const {
    auto it = tasks_.find(date);
    return (it != tasks_.end()) ? &it->second : nullptr;
}

int CalendarWidget::pending_count_for(const CalendarDateKey& date) const {
    auto it = tasks_.find(date);
    if (it == tasks_.end()) return 0;
    int count = 0;
    for (const auto& t : it->second) {
        if (!t.done) ++count;
    }
    return count;
}

bool CalendarWidget::has_tasks_for(const CalendarDateKey& date) const {
    auto it = tasks_.find(date);
    return it != tasks_.end() && !it->second.empty();
}

void CalendarWidget::add_task(const CalendarDateKey& date, const std::wstring& text) {
    const std::wstring clean = sanitize_task_text(text);
    if (clean.empty()) return;
    tasks_[date].push_back({ clean, false });
    save_tasks();
}

void CalendarWidget::toggle_task(const CalendarDateKey& date, size_t index) {
    auto it = tasks_.find(date);
    if (it == tasks_.end() || index >= it->second.size()) return;
    it->second[index].done = !it->second[index].done;
    save_tasks();
}

void CalendarWidget::delete_task(const CalendarDateKey& date, size_t index) {
    auto it = tasks_.find(date);
    if (it == tasks_.end() || index >= it->second.size()) return;
    it->second.erase(it->second.begin() + static_cast<ptrdiff_t>(index));
    if (it->second.empty()) {
        tasks_.erase(it);
    }
    save_tasks();
}

void CalendarWidget::load_tasks() {
    tasks_.clear();
    if (tasks_path_.empty()) return;

    std::ifstream in(tasks_path_, std::ios::binary);
    if (!in.is_open()) return;

    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const size_t t1 = line.find('\t');
        if (t1 == std::string::npos) continue;
        const size_t t2 = line.find('\t', t1 + 1);
        if (t2 == std::string::npos) continue;

        CalendarDateKey key{};
        if (!parse_date_key(line.substr(0, t1), key)) continue;
        const bool done = (line.substr(t1 + 1, t2 - t1 - 1) == "1");
        const std::wstring text = sanitize_task_text(from_utf8(line.substr(t2 + 1)));
        if (!text.empty()) {
            tasks_[key].push_back({ text, done });
        }
    }
}

void CalendarWidget::save_tasks() const {
    if (tasks_path_.empty()) return;

    std::ofstream out(tasks_path_, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) return;

    for (const auto& [key, list] : tasks_) {
        const std::string dstr = to_utf8(key.to_string());
        for (const auto& t : list) {
            out << dstr << '\t' << (t.done ? '1' : '0') << '\t' << to_utf8(t.text) << '\n';
        }
    }
}

void CalendarWidget::render(ID2D1RenderTarget* rt, const WidgetContext& ctx) {
    // Compact standalone preview renderer (used by --self-test; rich interactive view lives in TopBar notch).
    const WidgetSize sz = logical_size();
    const AccentPalette accent = get_accent_palette(ctx.accent);
    GraphicsContext::draw_card_background(rt, sz.width, sz.height, 26.0f, accent.primary, ctx.hovered);

    ComPtr<ID2D1SolidColorBrush> text_pri, ios_red;
    rt->CreateSolidColorBrush(D2D1::ColorF(0.98f, 0.98f, 0.99f, 1.0f), &text_pri);
    rt->CreateSolidColorBrush(D2D1::ColorF(1.00f, 0.27f, 0.23f, 1.0f), &ios_red);

    const std::wstring header = std::wstring(month_name(view_month_)) + L" " + std::to_wstring(view_year_);
    if (title_fmt_ && text_pri) {
        rt->DrawText(header.c_str(), static_cast<UINT32>(header.size()), title_fmt_.Get(),
            D2D1::RectF(18.0f, 14.0f, sz.width - 18.0f, 38.0f), text_pri.Get());
    }
    if (day_fmt_ && ios_red) {
        const int dim = days_in_month(view_year_, view_month_);
        const int first = first_weekday_of_month(view_year_, view_month_);
        const float cell_w = (sz.width - 36.0f) / 7.0f;
        const float cell_h = 26.0f;
        for (int d = 1; d <= dim; ++d) {
            const int idx = first + d - 1;
            const int row = idx / 7;
            const int col = idx % 7;
            const float x = 18.0f + col * cell_w;
            const float y = 46.0f + row * cell_h;
            const bool is_today = (view_year_ == today_.year && view_month_ == today_.month && d == today_.day);
            if (is_today) {
                rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x + cell_w * 0.5f, y + cell_h * 0.5f), 11.0f, 11.0f), ios_red.Get());
            }
            const std::wstring s = std::to_wstring(d);
            rt->DrawText(s.c_str(), static_cast<UINT32>(s.size()), day_fmt_.Get(),
                D2D1::RectF(x, y, x + cell_w, y + cell_h), text_pri.Get());
        }
    }
}

} // namespace dw
