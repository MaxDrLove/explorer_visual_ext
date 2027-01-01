#include "binfo_pe.h"
#include <dbghelp.h>
#include <mutex>

namespace eve::binfo::detail {
namespace {
constexpr size_t maxCalls = 4000, maxNameLength = 1023, outputSize = 2048;
constexpr ULONGLONG maxMilliseconds = 300;
// Short names: no "public:", "__cdecl", return type, "static"/"virtual" or "this" qualifiers; the arguments stay, so
// overloads remain apart.
constexpr DWORD readableFlags = UNDNAME_NO_MS_KEYWORDS | UNDNAME_NO_FUNCTION_RETURNS | UNDNAME_NO_ALLOCATION_MODEL |
                                UNDNAME_NO_ALLOCATION_LANGUAGE | UNDNAME_NO_THISTYPE | UNDNAME_NO_ACCESS_SPECIFIERS |
                                UNDNAME_NO_MEMBER_TYPE | UNDNAME_NO_RETURN_UDT_MODEL;

using UnDecorateFunction = DWORD(WINAPI*)(PCSTR, PSTR, DWORD, DWORD);

struct Library {
    UnDecorateFunction function{};
};

// DbgHelp is single-threaded: this lock serializes loading and every call, whichever report makes it.
std::mutex& lock() {
    static std::mutex instance;
    return instance;
}

// Loaded once and never freed; without the DLL (or the function) nothing is undecorated.
Library& library() {
    static Library instance = [] {
        Library loaded;
        if (const HMODULE module = LoadLibraryExW(L"dbghelp.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32))
            loaded.function = reinterpret_cast<UnDecorateFunction>(reinterpret_cast<void*>(GetProcAddress(module, "UnDecorateSymbolName")));
        return loaded;
    }();
    return instance;
}

// Kept free of objects with destructors so that a fault inside DbgHelp on a malformed name can be caught here.
DWORD callGuarded(UnDecorateFunction function, const char* name, char* output, DWORD size, bool* faulted) noexcept {
    __try {
        return function(name, output, size, readableFlags);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *faulted = true;
        return 0;
    }
}
}

std::wstring Undecorator::operator()(std::string_view decorated) {
    if (decorated.size() < 2 || decorated.size() > maxNameLength || decorated[0] != '?' || calls_ >= maxCalls) return {};
    const ULONGLONG now = GetTickCount64();
    if (!calls_) started_ = now;
    if (now - started_ > maxMilliseconds) {
        calls_ = maxCalls;
        return {};
    }
    ++calls_;

    const std::string name(decorated);
    std::array<char, outputSize> output{};
    DWORD length = 0;
    {
        const std::scoped_lock guard(lock());
        auto& dbghelp = library();
        if (!dbghelp.function) {
            calls_ = maxCalls;
            return {};
        }
        bool faulted = false;
        length = callGuarded(dbghelp.function, name.c_str(), output.data(), static_cast<DWORD>(output.size()), &faulted);
        if (faulted) {
            dbghelp.function = nullptr;
            calls_ = maxCalls;
            return {};
        }
    }
    if (!length || length >= output.size()) return {};
    auto readable = ansi(std::string_view(output.data(), length));
    // What DbgHelp cannot make sense of comes back as "?? name" or with its marks left in: that is no readable name.
    if (readable.contains(L'?')) return {};
    return readable;
}
}
