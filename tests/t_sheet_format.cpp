#include "harness.h"
#include "sheet_format.h"
#include <cmath>
#include <limits>

// Excel number formats: every row of a table is a value, a format code and what Excel shows for it. A test collects all
// of its mismatches into one message so that one run tells what is wrong.
namespace {
using namespace tests;
using namespace eve;
using namespace eve::sheet;

struct Case {
    double value;
    const wchar_t* code;
    const wchar_t* expected;
};
const Locale english{};
const Locale french{L',', L'\u00a0', true};

std::string escaped(std::wstring_view text) {
    std::string out;
    for (const wchar_t c : text)
        out += c >= 0x20 && c < 0x7f ? std::string(1, static_cast<char>(c)) : std::format("\\u{:04x}", static_cast<unsigned>(c));
    return out;
}
void expectAll(std::initializer_list<Case> cases, const Locale& locale = english, bool date1904 = false) {
    std::string failures;
    for (const Case& c : cases) {
        const auto got = formatNumber(c.value, c.code, locale, date1904).text;
        if (got != c.expected)
            failures += std::format("\n  {} with [{}] gave [{}], expected [{}]", c.value, escaped(c.code), escaped(got), escaped(c.expected));
    }
    if (!failures.empty()) throw std::runtime_error("number format mismatches:" + failures);
}
// The built-in format `id` applied to a value, as a cell that refers to it by number would show it.
std::wstring viaId(double value, uint32_t id, const Locale& locale) {
    return formatNumber(value, builtinFormat(id, locale), locale, false).text;
}
void expectIds(std::initializer_list<std::tuple<uint32_t, double, const wchar_t*>> cases, const Locale& locale) {
    std::string failures;
    for (const auto& [id, value, expected] : cases) {
        const auto got = viaId(value, id, locale);
        if (got != expected)
            failures += std::format("\n  id {} of {} gave [{}], expected [{}]", id, value, escaped(got), escaped(expected));
    }
    if (!failures.empty()) throw std::runtime_error("built-in format mismatches:" + failures);
}
}

EVE_TEST(sheet_format_general) {
    expectAll({
        {0, L"General", L"0"},
        {7, L"General", L"7"},
        {-7.5, L"General", L"-7.5"},
        {1234.5678, L"General", L"1234.5678"},
        {0.1 + 0.2, L"General", L"0.3"},
        {1.0 / 3, L"General", L"0.333333333"},
        {2.0 / 3, L"General", L"0.666666667"},
        {12345678901.0, L"General", L"12345678901"},
        {123456789012.0, L"General", L"1.23457E+11"},
        {0.0001234, L"General", L"0.0001234"},
        {0.00001234, L"General", L"1.234E-05"},
        {1e-10, L"General", L"1E-10"},
        {1e21, L"General", L"1E+21"},
        {-0.5, L"General", L"-0.5"},
        {100000, L"", L"100000"},
    });
    expectAll({{1234.5, L"General", L"1234,5"}, {-0.25, L"", L"-0,25"}, {1e-7, L"General", L"1E-07"}}, french);
    CHECK(generalNumber(123456.789, 6, english) == L"123457");
    CHECK(generalNumber(0.000123456, 6, english) == L"0.0001");
    CHECK(generalNumber(123456789, 8, english) == L"1.23E+08");
    CHECK(generalNumber(1234.5678, 6, english) == L"1234.6");
    CHECK(generalNumber(1234.5678, 5, english) == L"1235");
}

EVE_TEST(sheet_format_builtin_numbers) {
    expectIds({
        {1, 1234.56, L"1235"},
        {2, 1234.5, L"1234.50"},
        {3, 1234567.4, L"1,234,567"},
        {4, 1234.567, L"1,234.57"},
        {9, 0.256, L"26%"},
        {10, 0.12345, L"12.35%"},
        {11, 12345.6789, L"1.23E+04"},
        {12, 1.5, L"1 1/2"},
        {37, 1234, L"1,234 "},
        {37, -1234, L"(1,234)"},
        {38, -1234, L"(1,234)"},
        {39, -1234.5, L"(1,234.50)"},
        {48, 12345, L"12.3E+3"},
        {49, 1234.5, L"1234.5"},
        {5, 1234.5, L"$1,235 "},
        {7, -1234.5, L"($1,234.50)"},
    }, english);
    expectIds({
        {1, 1234.56, L"1235"},
        {4, 1234.5, L"1\u00a0234,50"},
        {3, 1234567.4, L"1\u00a0234\u00a0567"},
        {10, 0.12345, L"12,35%"},
        {5, 1234.5, L"1\u00a0235 \u20ac"},
        {7, 1234.5, L"1\u00a0234,50 \u20ac"},
        {8, -1234.5, L"-1\u00a0234,50 \u20ac"},
    }, french);
    CHECK(builtinFormat(0, english) == L"General");
    CHECK(builtinFormat(49, english) == L"@");
    CHECK(builtinFormat(164, english).empty() && builtinFormat(1000, english).empty());
}

EVE_TEST(sheet_format_builtin_dates_and_times) {
    expectIds({
        {14, 45000, L"3/15/2023"},
        {15, 45000, L"15-Mar-23"},
        {16, 45000, L"15-Mar"},
        {17, 45000, L"Mar-23"},
        {18, 0.75, L"6:00 PM"},
        {19, 0.5 + 1.0 / 86400, L"12:00:01 PM"},
        {20, 0.75, L"18:00"},
        {21, 0.75, L"18:00:00"},
        {22, 45000.75, L"3/15/2023 18:00"},
        {45, 0.0007, L"01:00"},
        {46, 1.5, L"36:00:00"},
        {47, 0.0007, L"01:00.5"},
        {27, 45000, L"3/15/2023"},
    }, english);
    expectIds({
        {14, 45000, L"15/03/2023"},
        {15, 45000, L"15-mars-23"},
        {17, 45000, L"mars-23"},
        {22, 45000.75, L"15/03/2023 18:00"},
        {20, 0.25, L"6:00"},
    }, french);
}

EVE_TEST(sheet_format_custom_numbers) {
    expectAll({
        {1234.567, L"#,##0.00", L"1,234.57"},
        {0, L"#,##0", L"0"},
        {999.5, L"#,##0", L"1,000"},
        {-1234.5, L"#,##0", L"-1,235"},
        {1234567.891, L"#,##0", L"1,234,568"},
        {0.5, L"#.##", L".5"},
        {2, L"#.##", L"2."},
        {0.5, L"0.0", L"0.5"},
        {0.05, L"0.0", L"0.1"},
        {2.675, L"0.00", L"2.68"},
        {-0.04, L"0.0", L"-0.0"},
        {0.5, L"0", L"1"},
        {1.5, L"0", L"2"},
        {2.5, L"0", L"3"},
        {-1234.5, L"0", L"-1235"},
        {123456789.123, L"0.000", L"123456789.123"},
        {42, L"00000", L"00042"},
        {1234, L"00000", L"01234"},
        {123456789, L"000-00-0000", L"123-45-6789"},
        {5551234567.0, L"(###) ###-####", L"(555) 123-4567"},
        {1234.5, L"\"$\"#,##0.00", L"$1,234.50"},
        {1234.5, L"\\$#,##0.00", L"$1,234.50"},
        {1234.5, L"[$\u20ac-407] #,##0.00", L"\u20ac 1,234.50"},
        {1234.5, L"#,##0.00 [$\u20ac-40C]", L"1,234.50 \u20ac"},
        {1234.5, L"[$-409]#,##0.00", L"1,234.50"},
        {0.0534, L"0.0%", L"5.3%"},
        {0.0005, L"0.0%", L"0.1%"},
        {0.256, L"0%", L"26%"},
        {12, L"0\" units\"", L"12 units"},
        {1e15, L"0", L"1000000000000000"},
    });
}

EVE_TEST(sheet_format_sections_and_conditions) {
    expectAll({
        {5, L"0.00;[Red]-0.00", L"5.00"},
        {-5, L"0.00;[Red]-0.00", L"-5.00"},
        {1234, L"#,##0;(#,##0)", L"1,234"},
        {-1234, L"#,##0;(#,##0)", L"(1,234)"},
        {0, L"0;-0;\"zero\"", L"zero"},
        {-3, L"0;-0;\"zero\"", L"-3"},
        {3, L"0;-0;\"zero\"", L"3"},
        {5, L";;;", L""},
        {-5, L";;;", L""},
        {0, L"0.0;-0.0;;@", L""},
        {100, L"[>=100]\"big\";\"small\"", L"big"},
        {5, L"[>=100]\"big\";\"small\"", L"small"},
        {150, L"[>100]0.0\" large\";0.00", L"150.0 large"},
        {5.555, L"[>100]0.0\" large\";0.00", L"5.56"},
        {1234567, L"#,##0,", L"1,235"},
        {1234567, L"#,##0,\"K\"", L"1,235K"},
        {1234567, L"0.0,,\"M\"", L"1.2M"},
    });
    const auto red = formatNumber(-5, L"0.00;[Red]-0.00", english, false);
    CHECK(red.color && *red.color != 0);
    CHECK(!formatNumber(5, L"0.00;[Red]-0.00", english, false).color);
    const auto colored = formatNumber(1, L"[Blue]0", english, false);
    CHECK(colored.color && *colored.color != *red.color);
}

EVE_TEST(sheet_format_scientific) {
    expectAll({
        {0.000001234, L"0.00E+00", L"1.23E-06"},
        {12345.6789, L"0.00E+00", L"1.23E+04"},
        {12345.6789, L"0.0E+0", L"1.2E+4"},
        {0, L"0.00E+00", L"0.00E+00"},
        {9.999, L"0.00E+00", L"1.00E+01"},
        {12345, L"##0.0E+0", L"12.3E+3"},
        {0.00012345, L"##0.0E+0", L"123.5E-6"},
        {-1500, L"0.0E+00", L"-1.5E+03"},
        {1500, L"0.0E-00", L"1.5E03"},
    });
    expectAll({{1234.5, L"0.00E+00", L"1,23E+03"}}, french);
}

EVE_TEST(sheet_format_fractions) {
    expectAll({
        {0.3333333, L"# ?/?", L" 1/3"},
        {1.5, L"# ?/?", L"1 1/2"},
        {2, L"# ?/?", L"2    "},
        {3.14159, L"# ??/??", L"3 14/99"},
        {1.5, L"?/?", L"3/2"},
        {0.375, L"?/8", L"3/8"},
        {1.25, L"# ?/4", L"1 1/4"},
    });
}

EVE_TEST(sheet_format_dates) {
    expectAll({
        {45000, L"yyyy-mm-dd", L"2023-03-15"},
        {45000.5, L"yyyy-mm-dd hh:mm", L"2023-03-15 12:00"},
        {45000.75, L"yyyy-mm-dd hh:mm:ss", L"2023-03-15 18:00:00"},
        {45000, L"dddd, mmmm d, yyyy", L"Wednesday, March 15, 2023"},
        {45000, L"ddd dd/mm/yy", L"Wed 15/03/23"},
        {45000, L"mmmmm", L"M"},
        {44927, L"d mmm yyyy", L"1 Jan 2023"},
        {44927, L"dddd", L"Sunday"},
        {45000.0625, L"m/d/yyyy h:mm", L"3/15/2023 1:30"},
        {45000.0625, L"mm/dd/yyyy hh:mm AM/PM", L"03/15/2023 01:30 AM"},
        {45000.75, L"[$-409]mmmm d, yyyy;@", L"March 15, 2023"},
        {45000.75, L"mmm d yyyy \"at\" h:mm", L"Mar 15 2023 at 18:00"},
        {0.75, L"h:mm AM/PM", L"6:00 PM"},
        {0.5, L"hh:mm AM/PM", L"12:00 PM"},
        {0, L"h:mm AM/PM", L"12:00 AM"},
        {0.0208333333, L"h:mm AM/PM", L"12:30 AM"},
        {0.75, L"h:mm a/p", L"6:00 p"},
        {0.999988426, L"hh:mm:ss", L"23:59:59"},
        {0.99999999, L"hh:mm:ss", L"00:00:00"},
        {0.5 + 29.0 / 86400, L"h:mm", L"12:00"},
        {0.5 + 0.00001 / 86400 + 0.25 / 86400, L"h:mm:ss.00", L"12:00:00.25"},
        {1.5, L"[h]:mm", L"36:00"},
        {1.5, L"[hh]:mm:ss", L"36:00:00"},
        {1.0 / 24, L"[m]", L"60"},
        {2, L"[s]", L"172800"},
        {59, L"m/d/yyyy", L"2/28/1900"},
        {60, L"m/d/yyyy", L"2/29/1900"},
        {61, L"m/d/yyyy", L"3/1/1900"},
        {1, L"m/d/yyyy", L"1/1/1900"},
        {0, L"m/d/yyyy", L"1/0/1900"},
        {2958465, L"yyyy-mm-dd", L"9999-12-31"},
    });
    expectAll({
        {0, L"yyyy-mm-dd", L"1904-01-01"},
        {1462, L"yyyy-mm-dd", L"1908-01-02"},
        {43000, L"yyyy-mm-dd", L"2021-09-23"},
        {0, L"dddd", L"Friday"},
    }, english, true);
}

EVE_TEST(sheet_format_dates_out_of_range_show_hashes) {
    for (const double value : {-1.0, -0.5, 2958466.0, 1e9, 1e300}) {
        const auto text = formatNumber(value, L"yyyy-mm-dd", english, false).text;
        CHECK(!text.empty() && std::ranges::all_of(text, [](wchar_t c) { return c == L'#'; }));
    }
}

EVE_TEST(sheet_format_french_names_and_separators) {
    expectAll({
        {1234.5, L"#,##0.00", L"1\u00a0234,50"},
        {0.256, L"0.0%", L"25,6%"},
        {45000, L"dddd d mmmm yyyy", L"mercredi 15 mars 2023"},
        {44927, L"ddd d mmm yyyy", L"dim. 1 janv. 2023"},
        {45000, L"mmm", L"mars"},
        {45000.5, L"dd/mm/yyyy hh:mm", L"15/03/2023 12:00"},
        {0.5 + 0.2 / 86400, L"h:mm:ss.0", L"12:00:00,2"},
    }, french);
}

EVE_TEST(sheet_format_text_section) {
    CHECK(formatText(L"abc", L"@").text == L"abc");
    CHECK(formatText(L"abc", L"\"[\"@\"]\"").text == L"[abc]");
    CHECK(formatText(L"abc", L"0.00").text == L"abc");
    CHECK(formatText(L"abc", L"General").text == L"abc");
    CHECK(formatText(L"x", L"0;-0;0;\"<\"@\">\"").text == L"<x>");
    CHECK(formatText(L"x", L"").text == L"x");
    const auto colored = formatText(L"x", L"0;-0;0;[Red]@");
    CHECK(colored.text == L"x" && colored.color);
    // Numbers under an @-only format are shown the General way.
    CHECK(formatNumber(1234.5, L"@", english, false).text == L"1234.5");
}

EVE_TEST(sheet_format_date_serials) {
    Date date;
    CHECK(dateOf(45000, false, date) && date.year == 2023 && date.month == 3 && date.day == 15 && date.weekday == 3);
    CHECK(dateOf(0, true, date) && date.year == 1904 && date.month == 1 && date.day == 1 && date.weekday == 5);
    CHECK(dateOf(60, false, date) && date.year == 1900 && date.month == 2 && date.day == 29);
    CHECK(!dateOf(-1, false, date) && !dateOf(3'000'000, false, date));
    CHECK(serialOf("2023-03-15", false) == 45000.0);
    CHECK(serialOf("2023-03-15T18:00:00Z", false) == 45000.75);
    CHECK(serialOf("2023-03-15 06:00", false) == 45000.25);
    CHECK(serialOf("1900-02-28", false) == 59.0 && serialOf("1900-03-01", false) == 61.0);
    CHECK(serialOf("1904-01-01", true) == 0.0);
    CHECK(serialOf("2024-05-01", true) == *serialOf("2024-05-01", false) - 1462);
    for (const char* bad : {"", "hello", "2023-13-01", "2023-00-10", "2023-03-32", "2023/03/15", "2023-03-15T25:00:00", "20230315"})
        CHECK(!serialOf(bad, false));
    // A date that is shown and read back again is the same date in either date system.
    for (const bool system1904 : {false, true})
        for (const char* iso : {"1999-12-31", "2000-02-29", "2024-05-01", "2100-03-01", "1904-06-15"}) {
            const auto serial = serialOf(iso, system1904);
            CHECK(serial);
            CHECK(formatNumber(*serial, L"yyyy-mm-dd", english, system1904).text == widen(iso));
        }
}

EVE_TEST(sheet_format_hostile_codes_and_values_never_fail) {
    const std::wstring longCode(20000, L'0');
    std::vector<std::wstring> codes{
        L"\"", L"[", L"[$", L"[$-", L"\\", L"_", L"*", L"0.0.0", L"E+", L"0E+", L"#/#", L"/", L"0/", L"/0", L"#/", L";;;;;;", L"[>", L"[<=",
        L"[h", L"[hhhhhhhhhh]", L"yyyyyyyyyyyy", L"mmmmmmmmm", L"0,,,,,,,,,", L"?/?/?", L"0.00.00", L"[Red][Blue]0", L"AM/PM", L"a/p",
        L"h:mm:ss.0000000", L"[>=1e999]0", L"0%%%%%", L"#,#,#,#", L"\"unterminated", L"@@@", L"General General", L"0E+0E+0", L"??/??/??",
        L"0000000000000000000000000000000000000000", L"#,##0.00000000000000000000", longCode};
    const double values[]{0, -0.0, 0.5, -1, 1, 59.99999, 1e-300, 1e300, 5e-324, std::numeric_limits<double>::max(),
                          std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity(),
                          -std::numeric_limits<double>::infinity(), 45000.123456789, 2958465.99999999};
    const auto start = std::chrono::steady_clock::now();
    for (const auto& code : codes) {
        CHECK(formatText(L"text", code).text.size() < 100'000);
        for (const double value : values)
            for (const Locale* locale : {&english, &french}) CHECK(formatNumber(value, code, *locale, value > 1e5).text.size() < 100'000);
    }
    for (const size_t width : {size_t{0}, size_t{1}, size_t{2}, size_t{3}, size_t{5}, size_t{8}, size_t{11}, size_t{40}})
        for (const double value : values) CHECK(generalNumber(value, width, english).size() < 400);
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(3));
    CHECK(formatNumber(5, longCode, english, false).text == L"5");
    CHECK(formatText(L"text", L"@" + longCode).text == L"text");
    CHECK(formatNumber(std::numeric_limits<double>::quiet_NaN(), L"0.00", english, false).text == L"#NUM!");
}
