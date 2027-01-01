#include "harness.h"
#include <filesystem>
#include <fstream>

// config.json keys that concern the whole product: "theme", "folders" and the per-extension switches that the
// native blocklist used to forbid (.html/.htm now have a handler, so they can be switched off like any other).
namespace {
using namespace tests;
namespace fs = std::filesystem;

// Runs `configured()` against a private LOCALAPPDATA that holds `json`, and puts the process state back.
// `light` receives the process-wide theme as `configured()` left it.
Result<HandlerRegistry> configuredWith(std::string_view json, bool* light = nullptr) {
    const auto root = fs::temp_directory_path() / std::format("eve-config-test-{}", GetCurrentProcessId());
    fs::create_directories(root / "ExplorerVisualExt");
    {
        std::ofstream file(root / "ExplorerVisualExt" / "config.json", std::ios::binary);
        file << json;
    }
    wchar_t previous[MAX_PATH * 4]{};
    const bool had = GetEnvironmentVariableW(L"LOCALAPPDATA", previous, ARRAYSIZE(previous)) != 0;
    SetEnvironmentVariableW(L"LOCALAPPDATA", root.c_str());
    auto result = HandlerRegistry::configured();
    if (light) *light = lightTheme();
    SetEnvironmentVariableW(L"LOCALAPPDATA", had ? previous : nullptr);
    setTheme(Theme::light);
    std::error_code ignored;
    fs::remove_all(root, ignored);
    return result;
}
}

EVE_TEST(config_defaults_are_a_light_theme_with_folder_previews) {
    bool light = false;
    const auto registry = take(configuredWith("{}", &light));
    CHECK(registry.theme == Theme::light && registry.folders && light);
}

EVE_TEST(config_theme_and_folders_keys) {
    bool light = true;
    const auto dark = take(configuredWith(R"({"theme": "dark", "folders": false})", &light));
    CHECK(dark.theme == Theme::dark && !dark.folders);
    CHECK(!light);   // reading the configuration applies the theme for the rest of the process
    CHECK(take(configuredWith(R"({"theme": "auto"})")).theme == Theme::automatic);
    CHECK(take(configuredWith(R"({"theme": "light", "folders": true})", &light)).folders && light);
    CHECK(lightTheme());   // configuredWith() puts the default back

    for (const auto* bad : {R"({"theme": "neon"})", R"({"theme": 1})", R"({"folders": "yes"})", R"({"folders": 0})"}) {
        const auto result = configuredWith(bad);
        CHECK(!result && result.error().hr == E_INVALIDARG);
    }
}

EVE_TEST(config_can_switch_off_html_and_markdown) {
    const auto registry = take(configuredWith(R"({".html": false, ".md": true})"));
    CHECK(!registry.lookup(".html") && registry.lookup(".htm") && registry.lookup(".md"));
    // Still refused: a format Windows renders itself.
    CHECK(!configuredWith(R"({".pdf": true})"));
    CHECK(!configuredWith(R"({".jpg": false})"));
}
