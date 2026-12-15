#include "core/transport/retry.hpp"

#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

#include "webaiprovider/transport.h"

namespace wp::core::transport {

namespace {

std::string_view trim_ws(std::string_view s) noexcept {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
    return s;
}

int parse_month(std::string_view m) noexcept {
    static constexpr const char *kMonths[] = {
        "jan", "feb", "mar", "apr", "may", "jun",
        "jul", "aug", "sep", "oct", "nov", "dec",
    };
    if (m.size() != 3) return -1;
    char low[3] = {
        static_cast<char>(std::tolower(static_cast<unsigned char>(m[0]))),
        static_cast<char>(std::tolower(static_cast<unsigned char>(m[1]))),
        static_cast<char>(std::tolower(static_cast<unsigned char>(m[2]))),
    };
    for (int i = 0; i < 12; ++i) {
        if (std::memcmp(low, kMonths[i], 3) == 0) return i + 1;
    }
    return -1;
}

// Howard Hinnant's civil-to-days algorithm (Gregorian calendar, UTC).
std::int64_t days_from_civil(std::int64_t y, unsigned m, unsigned d) noexcept {
    y -= (m <= 2);
    const std::int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + static_cast<std::int64_t>(doe) - 719468;
}

bool valid_hms(int hh, int mm, int ss) noexcept {
    return hh >= 0 && hh <= 23 && mm >= 0 && mm <= 59 && ss >= 0 && ss <= 60;
}

bool valid_ymd(std::int64_t y, int m, int d) noexcept {
    if (m < 1 || m > 12 || d < 1 || d > 31 || y < 1970 || y > 9999) return false;
    static constexpr int kDays[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    int dim = kDays[m - 1];
    if (m == 2 && ((y % 4 == 0 && y % 100 != 0) || (y % 400 == 0))) {
        dim = 29;
    }
    return d <= dim;
}

std::optional<std::int64_t> parse_http_date_unix(std::string_view sv) noexcept {
    std::string s(sv);
    int day = 0;
    char mon_buf[4] = {};
    int year = 0;
    int hh = 0;
    int mm = 0;
    int ss = 0;
    char tz_buf[8] = {};

    // RFC 7231 IMF-fixdate: "Wed, 21 Oct 2026 07:28:00 GMT"
    size_t comma = s.find(',');
    std::string_view body = comma == std::string_view::npos
                                ? std::string_view(s)
                                : trim_ws(std::string_view(s).substr(comma + 1));
    std::string body_str(body);

    if (std::sscanf(
            body_str.c_str(),
            "%d %3[A-Za-z] %d %d:%d:%d %7s",
            &day, mon_buf, &year, &hh, &mm, &ss, tz_buf
        ) == 7) {
        int month = parse_month(mon_buf);
        if (month < 0 || !valid_ymd(year, month, day) || !valid_hms(hh, mm, ss)) {
            return std::nullopt;
        }
        std::int64_t days = days_from_civil(year, static_cast<unsigned>(month), static_cast<unsigned>(day));
        return days * 86400 + hh * 3600 + mm * 60 + ss;
    }

    // RFC 850: "Sunday, 06-Nov-94 08:49:37 GMT"
    if (std::sscanf(
            body_str.c_str(),
            "%d-%3[A-Za-z]-%d %d:%d:%d %7s",
            &day, mon_buf, &year, &hh, &mm, &ss, tz_buf
        ) == 7) {
        if (year < 70) year += 2000;
        else if (year < 100) year += 1900;
        int month = parse_month(mon_buf);
        if (month < 0 || !valid_ymd(year, month, day) || !valid_hms(hh, mm, ss)) {
            return std::nullopt;
        }
        std::int64_t days = days_from_civil(year, static_cast<unsigned>(month), static_cast<unsigned>(day));
        return days * 86400 + hh * 3600 + mm * 60 + ss;
    }

    // ANSI C asctime: "Sun Nov  6 08:49:37 1994"
    char dow[8] = {};
    if (std::sscanf(
            s.c_str(),
            "%7[A-Za-z] %3[A-Za-z] %d %d:%d:%d %d",
            dow, mon_buf, &day, &hh, &mm, &ss, &year
        ) == 7) {
        int month = parse_month(mon_buf);
        if (month < 0 || !valid_ymd(year, month, day) || !valid_hms(hh, mm, ss)) {
            return std::nullopt;
        }
        std::int64_t days = days_from_civil(year, static_cast<unsigned>(month), static_cast<unsigned>(day));
        return days * 86400 + hh * 3600 + mm * 60 + ss;
    }

    return std::nullopt;
}

// Locale-independent ASCII decimal/float parser so macOS deployment targets
// without floating-point std::from_chars compile cleanly everywhere.
bool parse_nonneg_seconds(std::string_view sv, double &out) noexcept {
    if (sv.empty()) return false;
    size_t pos = 0;
    if (sv[pos] == '+') ++pos;
    if (pos >= sv.size()) return false;

    double value = 0.0;
    bool has_digits = false;
    while (pos < sv.size() && sv[pos] >= '0' && sv[pos] <= '9') {
        has_digits = true;
        value = value * 10.0 + static_cast<double>(sv[pos] - '0');
        if (value > 1e13) return false;
        ++pos;
    }
    if (pos < sv.size() && sv[pos] == '.') {
        ++pos;
        double scale = 0.1;
        while (pos < sv.size() && sv[pos] >= '0' && sv[pos] <= '9') {
            has_digits = true;
            if (scale >= 1e-12) {
                value += static_cast<double>(sv[pos] - '0') * scale;
                scale *= 0.1;
            }
            ++pos;
        }
    }
    if (!has_digits) return false;

    if (pos < sv.size() && (sv[pos] == 'e' || sv[pos] == 'E')) {
        ++pos;
        if (pos >= sv.size()) return false;
        bool neg_exp = false;
        if (sv[pos] == '+' || sv[pos] == '-') {
            neg_exp = (sv[pos] == '-');
            ++pos;
        }
        if (pos >= sv.size() || sv[pos] < '0' || sv[pos] > '9') return false;
        int exp = 0;
        while (pos < sv.size() && sv[pos] >= '0' && sv[pos] <= '9') {
            if (exp < 1000) exp = exp * 10 + (sv[pos] - '0');
            ++pos;
        }
        if (neg_exp) exp = -exp;
        if (exp > 30 || exp < -30) {
            value = (value == 0.0 || exp < 0) ? 0.0 : HUGE_VAL;
        } else if (exp != 0) {
            value *= std::pow(10.0, exp);
        }
    }
    if (pos != sv.size() || !std::isfinite(value)) return false;
    out = value;
    return true;
}

}  // namespace

std::optional<std::int64_t> parse_retry_after_ms(
    std::string_view value,
    std::optional<std::int64_t> now_unix_sec
) noexcept {
    std::string_view stripped = trim_ws(value);
    if (stripped.empty()) return std::nullopt;

    // Numeric seconds (integer or floating-point).
    {
        double sec = 0.0;
        if (parse_nonneg_seconds(stripped, sec)) {
            if (!std::isfinite(sec) || sec < 0.0 || sec > 1e12) {
                return std::nullopt;
            }
            return static_cast<std::int64_t>(std::llround(sec * 1000.0));
        }
    }

    auto target_sec = parse_http_date_unix(stripped);
    if (!target_sec.has_value()) {
        return std::nullopt;
    }
    std::int64_t now = now_unix_sec.value_or(
        std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch()
        ).count()
    );
    std::int64_t delta_sec = *target_sec - now;
    if (delta_sec <= 0) return 0;
    if (delta_sec > 1'000'000'000) return std::nullopt;
    return delta_sec * 1000;
}

}  // namespace wp::core::transport

extern "C" {

wp_status_t wp_retry_after_parse(
    wp_str_view_t value,
    int64_t now_unix_sec,
    int64_t *out_delay_ms
) {
    if (out_delay_ms == nullptr) return WP_ERR_INVALID_ARG;
    *out_delay_ms = -1;
    std::string_view sv =
        (value.data != nullptr && value.len > 0) ? std::string_view(value.data, value.len) : std::string_view{};
    std::optional<int64_t> now_opt = now_unix_sec >= 0 ? std::optional<int64_t>(now_unix_sec) : std::nullopt;
    auto parsed = wp::core::transport::parse_retry_after_ms(sv, now_opt);
    if (!parsed.has_value()) {
        return WP_ERR_INVALID_ARG;
    }
    *out_delay_ms = *parsed;
    return WP_OK;
}

}  // extern "C"
