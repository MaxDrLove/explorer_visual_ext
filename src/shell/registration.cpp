#include "server.h"
#include <shlobj.h>
#include <shlwapi.h>

extern "C" IMAGE_DOS_HEADER __ImageBase;

namespace eve::shell {
namespace {
constexpr auto thumbSlot = L"{e357fccd-a995-4576-b01f-234630154e96}";
constexpr auto previewSlot = L"{8895b1c6-b41f-4c1c-a562-0d564250836f}";
constexpr auto prevhost = L"{6d2b5079-2f0b-48dd-ab7f-97cec514d30b}";
constexpr auto marker = L"ExplorerVisualExt.Created";
std::wstring guid(REFCLSID id) {
    wchar_t text[39]{};
    THROW_HR_IF(E_UNEXPECTED, !StringFromGUID2(id, text, ARRAYSIZE(text)));
    return text;
}
std::wstring module() {
    wchar_t path[32768];
    DWORD n = GetModuleFileNameW(reinterpret_cast<HMODULE>(&__ImageBase), path, ARRAYSIZE(path));
    THROW_LAST_ERROR_IF(!n || n == ARRAYSIZE(path));
    return {path, n};
}
bool missing(LSTATUS rc) { return rc == ERROR_FILE_NOT_FOUND || rc == ERROR_PATH_NOT_FOUND; }
struct Registration {
    struct Addition { std::wstring path; const wchar_t* name; bool key; };
    std::vector<Addition> additions;
    wil::unique_hkey root;
    bool install;
    explicit Registration(bool add) : install(add) {
        THROW_IF_WIN32_ERROR(RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Classes", 0,
            KEY_READ | KEY_WRITE, root.put()));
    }
    ~Registration() noexcept {
        for (auto& a : additions | std::views::reverse) {
            if (a.key) LOG_IF_WIN32_ERROR(RegDeleteKeyW(root.get(), a.path.c_str()));
            else LOG_IF_WIN32_ERROR(RegDeleteKeyValueW(root.get(), a.path.c_str(), a.name));
        }
    }
    wil::unique_hkey open(const std::wstring& path, bool track = false) {
        wil::unique_hkey key;
        if (install) {
            DWORD disposition{};
            THROW_IF_WIN32_ERROR(RegCreateKeyExW(root.get(), path.c_str(), 0, nullptr, 0,
                KEY_READ | KEY_WRITE, nullptr, key.put(), &disposition));
            if (disposition == REG_CREATED_NEW_KEY) additions.push_back({path, nullptr, true});
            if (track && disposition == REG_CREATED_NEW_KEY) {
                const DWORD one = 1;
                THROW_IF_WIN32_ERROR(RegSetValueExW(key.get(), marker, 0, REG_DWORD,
                    reinterpret_cast<const BYTE*>(&one), sizeof(one)));
            }
        } else {
            auto rc = RegOpenKeyExW(root.get(), path.c_str(), 0, KEY_READ | KEY_WRITE, key.put());
            if (!missing(rc)) THROW_IF_WIN32_ERROR(rc);
        }
        return key;
    }
    void prune(const std::wstring& path, bool tracked = false) {
        if (install) return;
        auto key = open(path);
        if (!key) return;
        if (tracked) {
            const auto rc = RegDeleteValueW(key.get(), marker);
            if (missing(rc)) return;
            THROW_IF_WIN32_ERROR(rc);
        }
        DWORD children{}, values{};
        THROW_IF_WIN32_ERROR(RegQueryInfoKeyW(key.get(), nullptr, nullptr, nullptr, &children, nullptr,
            nullptr, &values, nullptr, nullptr, nullptr, nullptr));
        key.reset();
        if (!values && !children)
            THROW_IF_WIN32_ERROR(RegDeleteKeyW(root.get(), path.c_str()));
    }
    void value(const std::wstring& path, const wchar_t* name, const std::wstring& data) {
        auto key = open(path);
        if (!key) return;
        wchar_t previous[32768]{};
        DWORD size = sizeof(previous);
        auto rc = RegGetValueW(key.get(), nullptr, name, RRF_RT_REG_SZ, nullptr, previous, &size);
        if (!missing(rc)) {
            THROW_IF_WIN32_ERROR(rc);
            if (_wcsicmp(data.c_str(), previous) != 0) {
                if (install) THROW_HR(HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS));
                return;
            }
            if (!install) THROW_IF_WIN32_ERROR(RegDeleteValueW(key.get(), name));
        } else if (install) {
            THROW_IF_WIN32_ERROR(RegSetValueExW(key.get(), name, 0, REG_SZ,
                reinterpret_cast<const BYTE*>(data.c_str()), static_cast<DWORD>((data.size()+1)*sizeof(wchar_t))));
            additions.push_back({path, name, false});
        }
    }
    void server(const std::wstring& id, const wchar_t* label, bool preview = false) {
        const auto path = L"CLSID\\" + id;
        const auto sub = path + L"\\InprocServer32";
        const auto dll = module();
        if (!install) {
            auto key = open(sub);
            if (!key) return;
            wchar_t current[32768]{};
            DWORD bytes = sizeof(current);
            THROW_IF_WIN32_ERROR(RegGetValueW(key.get(), nullptr, nullptr, RRF_RT_REG_SZ, nullptr, current, &bytes));
            THROW_HR_IF(HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS), _wcsicmp(current, dll.c_str()) != 0);
        }
        value(path, nullptr, label);
        if (preview) value(path, L"AppID", prevhost);
        value(sub, nullptr, dll);
        value(sub, L"ThreadingModel", L"Apartment");
        prune(sub);
        prune(path);
    }
    void associate(const std::wstring& ext, const wchar_t* slot, const std::wstring& id) {
        const auto shell = ext + L"\\ShellEx";
        const auto path = shell + L"\\" + slot;
        if (install) {
            wchar_t existing[128]{};
            DWORD length = ARRAYSIZE(existing);
            if (SUCCEEDED(AssocQueryStringW(ASSOCF_NONE, ASSOCSTR_SHELLEXTENSION, ext.c_str(), slot,
                                            existing, &length)) && _wcsicmp(existing, id.c_str()) != 0)
                return;
            DWORD bytes = sizeof(existing);
            const auto rc = RegGetValueW(HKEY_CLASSES_ROOT, path.c_str(), nullptr, RRF_RT_REG_SZ,
                                         nullptr, existing, &bytes);
            if (!missing(rc) && (rc != ERROR_SUCCESS || _wcsicmp(existing, id.c_str()) != 0)) return;
            open(ext, true);
            open(shell, true);
            open(path, true);
        }
        value(path, nullptr, id);
        prune(path, true);
    }
};
HRESULT change(bool install) {
    HandlerRegistry registry;
    if (install) {
        auto config = HandlerRegistry::configured();
        if (!config) { log(config.error().message.c_str()); return config.error().hr; }
        registry = std::move(*config);
    }
    const auto thumb = guid(__uuidof(Thumbnail)), preview = guid(__uuidof(Preview));
    Registration reg(install);
    reg.server(thumb, L"Explorer Visual Thumbnail");
    reg.server(preview, L"Explorer Visual Preview", true);
    reg.server(guid(__uuidof(PropertyStore)), L"Explorer Visual Properties");
    for (auto handler : HandlerRegistry::handlers()) for (auto ext : handler->extensions()) {
        if (HandlerRegistry::blocked(ext)) return E_ACCESSDENIED;
        if (!registry.lookup(ext)) continue;
        const std::wstring suffix(ext.begin(), ext.end());
        reg.associate(suffix, thumbSlot, thumb);
        reg.associate(suffix, previewSlot, preview);
        reg.prune(suffix + L"\\ShellEx", true);
        reg.prune(suffix, true);
    }
    reg.additions.clear();
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return S_OK;
}
}
}
extern "C" HRESULT __stdcall DllRegisterServer() noexcept try {
    return eve::shell::change(true);
} CATCH_RETURN()
extern "C" HRESULT __stdcall DllUnregisterServer() noexcept try {
    return eve::shell::change(false);
} CATCH_RETURN()
