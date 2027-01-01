#include "graphics.h"
#include <fcntl.h>
#include <io.h>
#include <iostream>
#include <nlohmann/json.hpp>

namespace {
using namespace eve;
std::wstring wide(std::string_view value) {
    if (value.empty()) return {};
    const auto n = static_cast<int>(value.size());
    const int length = MultiByteToWideChar(CP_UTF8, 0, value.data(), n, nullptr, 0);
    THROW_LAST_ERROR_IF(!length);
    std::wstring result(length, L'\0');
    THROW_LAST_ERROR_IF(!MultiByteToWideChar(CP_UTF8, 0, value.data(), n, result.data(), length));
    return result;
}
int error(Language language, const ExtError& e) {
    const auto message = wide(e.message);
    const auto detail = message.find(L": ");
    const auto key = std::wstring_view(message).substr(0, detail);
    std::wcerr << language.text(key);
    if (detail != message.npos) std::wcerr << message.substr(detail);
    std::wcerr << std::format(L" (0x{:08X})\n", static_cast<unsigned>(e.hr));
    return 1;
}
int windowsError(Language ui, HRESULT hr) {
    wchar_t buffer[1024]{};
    const DWORD flags = FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS;
    const LANGID fallback = ui.french() ? MAKELANGID(LANG_FRENCH, SUBLANG_FRENCH)
                                        : MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US);
    const DWORD code = HRESULT_FACILITY(hr) == FACILITY_WIN32 ? HRESULT_CODE(hr) : static_cast<DWORD>(hr);
    if (FormatMessageW(flags, nullptr, code, ui.id, buffer, ARRAYSIZE(buffer), nullptr) ||
        FormatMessageW(flags, nullptr, code, fallback, buffer, ARRAYSIZE(buffer), nullptr)) {
        const std::wstring_view message(buffer);
        std::wcerr << message.substr(0, message.find_first_of(L"\r\n"));
    } else {
        std::wcerr << ui.text(L"Windows error");
    }
    std::wcerr << std::format(L" (0x{:08X})\n", static_cast<unsigned>(hr));
    return 1;
}
int help(Language ui, int code) {
    auto& out = code ? std::wcerr : std::wcout;
    out << ui.text(L"Usage") << L": eve-cli [--lang auto|en|fr] <command>\n"
        << L"  status                             " << ui.text(L"Show configuration and active formats") << L'\n'
        << L"  list-handlers [--json]             " << ui.text(L"List eligible and excluded extensions") << L'\n'
        << L"  info <file>                        " << ui.text(L"Show file properties") << L'\n'
        << L"  thumb <file> <out.png> [1-2048]    " << ui.text(L"Export a thumbnail") << L'\n'
        << L"  preview <file> <out.png> [1-2048]  " << ui.text(L"Export the preview pane image") << L'\n';
    return code;
}
void list(const HandlerRegistry& registry, bool json, bool status) {
    const auto ui = registry.language;
    nlohmann::json handlers = nlohmann::json::object();
    std::vector<std::string_view> disabled;
    size_t active{};
    for (auto h : HandlerRegistry::handlers()) {
        std::vector<std::string_view> extensions;
        for (auto ext : h->extensions()) {
            if (registry.lookup(ext)) extensions.push_back(ext);
            else disabled.push_back(ext);
        }
        active += extensions.size();
        if (json) handlers[h->name()] = extensions;
        else if (!status) {
            std::wcout << wide(h->name()) << L':';
            for (auto ext : extensions) std::wcout << L' ' << wide(ext);
            std::wcout << L'\n';
        }
    }
    const auto& blocked = HandlerRegistry::kWindowsNativeBlocklist;
    const auto reserved = HandlerRegistry::reserved();
    if (json) {
        const nlohmann::json result{{"handlers", handlers}, {"blocked", blocked},
                                    {"disabled", disabled}, {"reserved", reserved}};
        std::wcout << wide(result.dump()) << L'\n';
        return;
    }
    if (status) {
        std::wcout << ui.text(L"Windows display language") << L": " << Language{}.locale() << L'\n'
                   << ui.text(L"Interface language") << L": " << (ui.french() ? L"fr" : L"en") << L'\n'
                   << ui.text(L"Configuration") << L": " << appDirectory() << L"\\config.json\n"
                   << ui.text(L"Enabled") << L": " << active << L'\n'
                   << ui.text(L"Disabled") << L": " << disabled.size() << L'\n'
                   << ui.text(L"Blocked") << L": " << std::size(blocked) << L'\n';
        return;
    }
    auto row = [&](std::wstring_view name, auto& entries) {
        std::wcout << ui.text(name) << L':';
        for (auto ext : entries) std::wcout << L' ' << wide(ext);
        std::wcout << L'\n';
    };
    row(L"Blocked", blocked);
    if (!disabled.empty()) row(L"Disabled", disabled);
    if (!reserved.empty()) row(L"Stubs (not registered)", reserved);
}
int run(int argc, wchar_t** argv, Language& ui) {
    const bool overrideLanguage = argc > 1 && std::wstring_view(argv[1]) == L"--lang";
    if (overrideLanguage) {
        char name[5]{};
        if (argc < 3 || !WideCharToMultiByte(CP_UTF8, 0, argv[2], -1, name, sizeof(name), nullptr, nullptr))
            return error(ui, {E_INVALIDARG, "Expected language auto, en or fr"});
        auto language = Language::parse(name);
        if (!language) return error(ui, language.error());
        ui = *language;
        argc -= 2;
        argv += 2;
    }
    const std::wstring_view command = argc > 1 ? argv[1] : L"";
    const bool showHelp = argc == 2 && (command == L"help" || command == L"--help" || command == L"-h");
    auto registry = HandlerRegistry::configured();
    if (!registry) {
        if (showHelp) return help(ui, 0);
        return error(ui, registry.error());
    }
    if (overrideLanguage) registry->language = ui;
    else ui = registry->language;
    if (showHelp) return help(ui, 0);
    const bool json = argc == 3 && std::wstring_view(argv[2]) == L"--json";
    if ((command == L"list-handlers" && (argc == 2 || json)) || (command == L"status" && argc == 2)) {
        list(*registry, json, command == L"status");
        return 0;
    }
    const bool preview = command == L"preview";
    if (!((command == L"info" && argc == 3) || ((command == L"thumb" || preview) && (argc == 4 || argc == 5))))
        return help(ui, 2);
    auto ext = HandlerRegistry::extensionOf(argv[2]);
    if (!registry->lookup(ext)) return error(ui, {E_INVALIDARG, "Unsupported, blocked or disabled extension"});
    auto input = IByteStream::fromFile(argv[2]);
    if (!input) return error(ui, input.error());
    auto doc = registry->open(ext, std::move(*input));
    if (!doc) return error(ui, doc.error());
    if (command == L"info") {
        auto p = doc->handler->read_properties(*doc);
        if (!p) return error(ui, p.error());
        std::wcout << ui.text(L"Handler") << L": " << wide(doc->handler->name()) << L'\n';
        std::wcout << ui.text(L"Comment") << L": " << p->comment << L'\n';
        if (p->width && p->height) std::wcout << L"Dimensions: " << p->width << L" x " << p->height << L'\n';
        if (p->channels) std::wcout << ui.text(L"Channels") << L": " << p->channels << L'\n';
        if (p->lines) std::wcout << ui.text(L"Lines") << L": " << p->lines << L'\n'
                                 << ui.text(L"Encoding") << L": " << p->encoding << L'\n';
        if (p->columns) std::wcout << ui.text(L"Columns") << L": " << p->columns << L'\n';
        return 0;
    }
    wchar_t* end{};
    const auto size = argc == 5 ? wcstoul(argv[4], &end, 10) : (preview ? 1024ul : 256ul);
    if (!size || size > maxSide || (end && *end) || HandlerRegistry::extensionOf(argv[3]) != ".png")
        return error(ui, {E_INVALIDARG, "Expected PNG output and a size between 1 and 2048"});
    auto bitmap = preview ? doc->handler->render_preview(*doc, size) : doc->handler->render_thumbnail(*doc, size);
    if (!bitmap) return error(ui, bitmap.error());
    writePng(*bitmap, argv[3]);
    return 0;
}
}
int wmain(int argc, wchar_t** argv) {
    if (_setmode(_fileno(stdout), _O_U8TEXT) == -1 || _setmode(_fileno(stderr), _O_U8TEXT) == -1) {
        std::fputs("Cannot enable UTF-8 output\n", stderr);
        return 1;
    }
    Language ui;
    try {
        auto com = wil::CoInitializeEx(COINIT_MULTITHREADED);
        return run(argc, argv, ui);
    } catch (const wil::ResultException& e) {
        log(e.what());
        return windowsError(ui, e.GetErrorCode());
    } catch (const std::exception& e) {
        return error(ui, {E_FAIL, e.what()});
    }
}
