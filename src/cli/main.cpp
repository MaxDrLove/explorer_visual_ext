#include "graphics.h"
#include "folder_page.h"
#include <atomic>
#include <chrono>
#include <cmath>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <io.h>
#include <iomanip>
#include <iostream>
#include <thread>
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
    const auto row = [&](std::wstring_view usage, std::wstring_view text) {
        out << L"  " << std::left << std::setw(46) << usage << L' ' << ui.text(text) << L'\n';
    };
    out << ui.text(L"Usage") << L": eve-cli [--lang auto|en|fr] <command>\n";
    row(L"status", L"Show configuration and active formats");
    row(L"list-handlers [--json]", L"List eligible and excluded extensions");
    row(L"info <file>", L"Show file properties");
    row(L"thumb <file> <out.png> [1-2048]", L"Export a thumbnail");
    row(L"preview <file|folder> <out.png> [1-2048]", L"Export the preview pane image");
    row(L"    --first N", L"Start the preview at row N");
    row(L"    --view WxH [--dpi N]", L"Draw the page for a pane of that size");
    row(L"icons <folder>", L"Write the file-type icons");
    row(L"bench <file>... [--runs N]", L"Time the thumbnail and the preview of each file");
    row(L"--version", L"Show the version");
    return code;
}
int writeIcons(const HandlerRegistry& registry, const wchar_t* directory, Language ui) {
    std::error_code ec;
    std::filesystem::create_directories(directory, ec);
    if (ec) return windowsError(ui, HRESULT_FROM_WIN32(static_cast<DWORD>(ec.value())));
    struct Job { std::string_view extension; UINT color; };
    std::vector<Job> jobs;
    for (auto h : HandlerRegistry::handlers()) for (auto ext : h->extensions())
        if (registry.lookup(ext) && !HandlerRegistry::previewOnly(ext)) jobs.push_back({ext, iconColor(h->name(), ext)});
    // Rendering 7 frames per extension is CPU-bound; a small pool keeps the whole set to a few seconds.
    std::atomic<size_t> next{};
    std::atomic<HRESULT> failure{S_OK};
    const auto fail = [&](HRESULT hr) {
        auto expected = S_OK;
        failure.compare_exchange_strong(expected, hr);
    };
    const auto work = [&] {
        try {
            auto com = wil::CoInitializeEx(COINIT_MULTITHREADED);
            for (size_t i; (i = next.fetch_add(1)) < jobs.size() && SUCCEEDED(failure.load());) {
                const auto& [ext, color] = jobs[i];
                const auto ico = icoFile(iconLabel(ext), color);
                std::ofstream file(std::filesystem::path(directory) / (wide(ext.substr(1)) + L".ico"),
                                   std::ios::binary | std::ios::trunc);
                file.write(reinterpret_cast<const char*>(ico.data()), static_cast<std::streamsize>(ico.size()));
                if (!file) return fail(HRESULT_FROM_WIN32(ERROR_WRITE_FAULT));
            }
        } catch (...) {
            fail(wil::ResultFromCaughtException());
        }
    };
    {
        std::vector<std::jthread> pool;
        const auto workers = std::clamp(std::thread::hardware_concurrency(), 1u, 8u);
        for (unsigned i = 0; i < workers; ++i) pool.emplace_back(work);
    }
    if (FAILED(failure.load())) return windowsError(ui, failure.load());
    std::wcout << jobs.size() << L" -> " << directory << L'\n';
    return 0;
}
// What the Shell does for each new selection: read the file, parse it, draw it. One sample times exactly that.
Result<double> sample(const HandlerRegistry& registry, const wchar_t* path, const std::string& extension, bool preview, UINT side) {
    const auto start = std::chrono::steady_clock::now();
    auto input = IByteStream::fromFile(path);
    if (!input) return std::unexpected(input.error());
    auto doc = registry.open(extension, std::move(*input));
    if (!doc) return std::unexpected(doc.error());
    auto bitmap = preview ? doc->handler->render_preview(*doc, side) : doc->handler->render_thumbnail(*doc, side);
    if (!bitmap) return std::unexpected(bitmap.error());
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}
double nearestRank(const std::vector<double>& sorted, double fraction) {
    const auto rank = static_cast<size_t>(std::ceil(fraction * static_cast<double>(sorted.size())));
    return sorted[std::clamp<size_t>(rank, 1, sorted.size()) - 1];
}
// Times a 256 px thumbnail and a 1024 px preview of every file in this one process. The first sample carries the
// process's one-time costs (fonts, Direct2D, the decoders); the others are what a running Explorer sees.
int bench(const HandlerRegistry& registry, std::span<wchar_t* const> files, unsigned runs, Language ui) {
    const auto line = [](std::wstring_view file, std::wstring_view handler, std::wstring_view output, std::wstring_view first,
                         std::wstring_view median, std::wstring_view high, std::wstring_view worst) {
        std::wcout << std::format(L"{:<28.28} {:<20.20} {:<10} {:>9} {:>9} {:>9} {:>9}\n", file, handler, output, first, median, high, worst);
    };
    line(L"file", L"handler", L"output", L"first ms", L"p50 ms", L"p95 ms", L"max ms");
    int status = 0;
    for (const wchar_t* path : files) {
        const auto extension = HandlerRegistry::extensionOf(path);
        const auto* handler = registry.lookup(extension);
        const auto name = std::filesystem::path(path).filename().wstring();
        if (!handler) {
            std::wcerr << name << L": ";
            status = error(ui, {E_INVALIDARG, "Unsupported, blocked or disabled extension"});
            continue;
        }
        const auto handlerName = wide(handler->name());
        for (const bool preview : {false, true}) {
            std::vector<double> times;
            for (unsigned i = 0; i < runs; ++i) {
                auto elapsed = sample(registry, path, extension, preview, preview ? 1024u : 256u);
                if (!elapsed) {
                    std::wcerr << name << L": ";
                    status = error(ui, elapsed.error());
                    times.clear();
                    break;
                }
                times.push_back(*elapsed);
            }
            if (times.empty()) break;
            const auto number = [](double value) { return std::format(L"{:.2f}", value); };
            std::vector<double> warm(times.begin() + 1, times.end());
            std::ranges::sort(warm);
            const std::wstring median = warm.empty() ? L"-" : number(nearestRank(warm, 0.5));
            const std::wstring high = warm.empty() ? L"-" : number(nearestRank(warm, 0.95));
            const std::wstring worst = warm.empty() ? L"-" : number(warm.back());
            line(name, handlerName, preview ? L"preview" : L"thumbnail", number(times.front()), median, high, worst);
        }
    }
    return status;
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
        const nlohmann::json result{{"handlers", handlers}, {"blocked", blocked}, {"disabled", disabled},
                                    {"reserved", reserved}, {"folders", registry.folders}};
        std::wcout << wide(result.dump()) << L'\n';
        return;
    }
    if (status) {
        std::wcout << ui.text(L"Version") << L": " << wide(EVE_VERSION) << L'\n'
                   << ui.text(L"Windows display language") << L": " << Language{}.locale() << L'\n'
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
    // Answered before the configuration is read, so that a broken config.json never hides which build this is.
    if (argc == 2 && (command == L"--version" || command == L"version")) {
        std::wcout << L"eve-cli " << wide(EVE_VERSION) << L'\n';
        return 0;
    }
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
    if (command == L"bench") {
        unsigned runs = 20;
        auto files = argc - 2;
        if (files >= 2 && std::wstring_view(argv[argc - 2]) == L"--runs") {
            wchar_t* stop{};
            const auto count = wcstoul(argv[argc - 1], &stop, 10);
            if (!*argv[argc - 1] || *stop || !count || count > 1000)
                return error(ui, {E_INVALIDARG, "Expected a number of runs between 1 and 1000 after --runs"});
            runs = count;
            files -= 2;
        }
        if (files < 1) return help(ui, 2);
        return bench(*registry, {argv + 2, static_cast<size_t>(files)}, runs, ui);
    }
    const bool preview = command == L"preview";
    // Trailing options of `preview`: `--first N` starts a scrollable preview at row N, `--view WxH` draws the page for a
    // pane of that size (pages that use the whole pane fill it), `--dpi N` gives that pane's DPI.
    std::optional<size_t> firstRow;
    Viewport view;
    while (preview && argc >= 6) {
        const std::wstring_view option = argv[argc - 2];
        wchar_t* stop{};
        if (option == L"--first") {
            const auto row = wcstoull(argv[argc - 1], &stop, 10);
            if (!*argv[argc - 1] || *stop) return error(ui, {E_INVALIDARG, "Expected a row number after --first"});
            firstRow = static_cast<size_t>(row);
        } else if (option == L"--view") {
            const auto width = wcstoul(argv[argc - 1], &stop, 10);
            const auto height = *stop == L'x' ? wcstoul(stop + 1, &stop, 10) : 0;
            if (!width || !height || *stop || width > maxSide || height > maxSide)
                return error(ui, {E_INVALIDARG, "Expected a pane size like 800x600 after --view"});
            view.width = width;
            view.height = height;
        } else if (option == L"--dpi") {
            const auto dpi = wcstoul(argv[argc - 1], &stop, 10);
            if (!*argv[argc - 1] || *stop || dpi < 48 || dpi > 480)
                return error(ui, {E_INVALIDARG, "Expected a DPI between 48 and 480 after --dpi"});
            view.dpi = dpi;
        } else {
            break;
        }
        argc -= 2;
    }
    if (command == L"icons" && argc == 3) return writeIcons(*registry, argv[2], ui);
    if (!((command == L"info" && argc == 3) || ((command == L"thumb" || preview) && (argc == 4 || argc == 5))))
        return help(ui, 2);
    const auto output = [&](const PreviewPage& page) {
        writePng(page.bitmap, argv[3]);
        if (page.total)
            std::wcout << ui.text(L"Visible rows") << L": " << page.first + 1 << L'-' << page.first + page.visible
                       << L" / " << page.total << L'\n';
    };
    const auto pngSize = [&]() -> std::optional<unsigned long> {
        wchar_t* stop{};
        const auto size = argc == 5 ? wcstoul(argv[4], &stop, 10) : (preview ? 1024ul : 256ul);
        if (!size || size > maxSide || (argc == 5 && *stop) || HandlerRegistry::extensionOf(argv[3]) != ".png")
            return std::nullopt;
        return size;
    };
    // A folder has no handler and no thumbnail: its preview is a listing of what it contains.
    if (preview) {
        const auto attributes = GetFileAttributesW(argv[2]);
        if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY)) {
            if (!registry->folders) return error(ui, {E_ACCESSDENIED, "Folder previews are disabled in config.json"});
            const auto size = pngSize();
            if (!size) return error(ui, {E_INVALIDARG, "Expected PNG output and a size between 1 and 2048"});
            auto page = folderPage(argv[2], ui, *size, view, firstRow.value_or(0));
            if (!page) return error(ui, page.error());
            output(*page);
            return 0;
        }
    }
    auto ext = HandlerRegistry::extensionOf(argv[2]);
    if (!registry->lookup(ext)) return error(ui, {E_INVALIDARG, "Unsupported, blocked or disabled extension"});
    auto input = IByteStream::fromFile(argv[2]);
    if (!input) return error(ui, input.error());
    auto doc = registry->open(ext, std::move(*input));
    if (!doc) return error(ui, doc.error());
    doc->view = view;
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
        if (p->files || p->folders)
            std::wcout << ui.text(L"Files") << L": " << p->files << L'\n'
                       << ui.text(L"Folders") << L": " << p->folders << L'\n'
                       << ui.text(L"Uncompressed size") << L": " << p->bytes << L" B\n";
        for (const auto& [key, value] : p->details) std::wcout << ui.text(key) << L": " << value << L'\n';
        return 0;
    }
    const auto size = pngSize();
    if (!size) return error(ui, {E_INVALIDARG, "Expected PNG output and a size between 1 and 2048"});
    if (preview && (firstRow || view.width)) {
        auto page = doc->handler->render_preview_page(*doc, *size, firstRow.value_or(0));
        if (!page) return error(ui, page.error());
        output(*page);
        return 0;
    }
    auto bitmap = preview ? doc->handler->render_preview(*doc, *size) : doc->handler->render_thumbnail(*doc, *size);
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
