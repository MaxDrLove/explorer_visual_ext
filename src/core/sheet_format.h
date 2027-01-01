#pragma once
#include "core.h"
#include <optional>
#include <string>

// Excel number formats: the built-in table, custom codes (sections, conditions, dates, fractions, scientific), and the
// "General" format. Pure functions so that every case can be tested without a workbook.
namespace eve::sheet {
// The separators and names a reader's language uses. Codes in files are always written the English way.
struct Locale {
    wchar_t decimal = L'.';
    wchar_t group = L',';
    bool french = false;
    [[nodiscard]] static Locale of(const Language& language) noexcept {
        return language.french() ? Locale{L',', L'\u00a0', true} : Locale{};
    }
};
struct Formatted {
    std::wstring text;
    std::optional<uint32_t> color;   // from a [Red] tag, 0xRRGGBB
};
// The code of built-in number format `id` (0-49 and the locale-dependent dates); empty for unknown ids.
[[nodiscard]] std::wstring builtinFormat(uint32_t id, const Locale& locale);
// Formats a number with an Excel number format code; an empty code or "General" is the General format.
[[nodiscard]] Formatted formatNumber(double value, std::wstring_view code, const Locale& locale, bool date1904);
// Formats a text value with the text section of a code (`@`), or returns it unchanged when the code has none.
[[nodiscard]] Formatted formatText(std::wstring_view text, std::wstring_view code);
// Excel's General format: at most `maxChars` characters, scientific when it cannot be written plainly.
[[nodiscard]] std::wstring generalNumber(double value, size_t maxChars, const Locale& locale);
// Gregorian date of a serial number (1900 or 1904 system); false when it is negative or beyond year 9999.
struct Date {
    int year{}, month{}, day{}, weekday{};   // weekday 0 = Sunday
};
[[nodiscard]] bool dateOf(double serial, bool date1904, Date& date);
// The serial number of an ISO 8601 date or date-time ("2024-05-01", "2024-05-01T10:11:12Z"); nullopt when malformed.
[[nodiscard]] std::optional<double> serialOf(std::string_view iso, bool date1904);
}
