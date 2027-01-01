#include "harness.h"
#include <algorithm>
#include <charconv>

namespace {
struct Options {
    std::string_view filter;
    unsigned shard = 1, shards = 1;   // run every `shards`-th test, starting with the `shard`-th one (1-based)
    bool times = false;
};

bool number(std::string_view text, unsigned& value) {
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    return error == std::errc{} && end == text.data() + text.size();
}

// `--shard I/N` splits the tests over N processes; `--times` prints how long each test took and the slowest ones.
bool parse(int argc, char** argv, Options& options) {
    for (int i = 1; i < argc; ++i) {
        const std::string_view argument = argv[i];
        if (argument == "--times") {
            options.times = true;
        } else if (argument == "--shard" && i + 1 < argc) {
            const std::string_view value = argv[++i];
            const auto slash = value.find('/');
            if (slash == value.npos || !number(value.substr(0, slash), options.shard) ||
                !number(value.substr(slash + 1), options.shards) || !options.shard || options.shard > options.shards ||
                options.shards > 64)
                return false;
        } else if (argument.starts_with("--") || !options.filter.empty()) {
            return false;
        } else {
            options.filter = argument;
        }
    }
    return true;
}
}

int main(int argc, char** argv) try {
    Options options;
    if (!parse(argc, argv, options)) {
        std::cerr << "usage: visual_core_tests [name-filter] [--shard I/N] [--times]\n";
        return 2;
    }
    auto com = wil::CoInitializeEx(COINIT_MULTITHREADED);
    auto list = tests::all();
    std::ranges::sort(list, {}, &std::pair<std::string_view, tests::Fn>::first);
    int ran = 0, failed = 0;
    size_t index = 0;
    std::vector<std::pair<double, std::string_view>> durations;
    for (const auto& [name, run] : list) {
        if (!options.filter.empty() && !name.contains(options.filter)) continue;
        if (index++ % options.shards != options.shard - 1) continue;
        ++ran;
        const auto start = std::chrono::steady_clock::now();
        const auto elapsed = [&] {
            return options.times ? std::format(" ({:.0f} ms)", std::chrono::duration<double, std::milli>(
                                                                   std::chrono::steady_clock::now() - start).count())
                                 : std::string();
        };
        try {
            run();
            std::cout << "[ OK ] " << name << elapsed() << std::endl;
        } catch (const std::exception& e) {
            ++failed;
            std::cerr << "[FAIL] " << name << elapsed() << ": " << e.what() << std::endl;
        } catch (...) {
            ++failed;
            std::cerr << "[FAIL] " << name << elapsed() << ": unknown exception" << std::endl;
        }
        durations.emplace_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count(), name);
    }
    if (options.times) {
        std::ranges::sort(durations, std::greater<>{});
        std::cout << "slowest:\n";
        for (const auto& [milliseconds, name] : std::span(durations).first(std::min<size_t>(durations.size(), 10)))
            std::cout << std::format("  {:8.0f} ms  {}\n", milliseconds, name);
    }
    std::cout << ran << " test(s), " << failed << " failed" << std::endl;
    return failed || !ran ? 1 : 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
