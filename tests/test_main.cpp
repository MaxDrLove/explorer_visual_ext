#include "harness.h"
#include <algorithm>

int main(int argc, char** argv) try {
    auto com = wil::CoInitializeEx(COINIT_MULTITHREADED);
    const std::string_view filter = argc > 1 ? argv[1] : "";
    auto list = tests::all();
    std::ranges::sort(list, {}, &std::pair<std::string_view, tests::Fn>::first);
    int ran = 0, failed = 0;
    for (const auto& [name, run] : list) {
        if (!filter.empty() && !name.contains(filter)) continue;
        ++ran;
        try {
            run();
            std::cout << "[ OK ] " << name << std::endl;
        } catch (const std::exception& e) {
            ++failed;
            std::cerr << "[FAIL] " << name << ": " << e.what() << std::endl;
        } catch (...) {
            ++failed;
            std::cerr << "[FAIL] " << name << ": unknown exception" << std::endl;
        }
    }
    std::cout << ran << " test(s), " << failed << " failed" << std::endl;
    return failed || !ran ? 1 : 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
