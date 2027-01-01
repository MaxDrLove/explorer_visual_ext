#include "server.h"
#include <filesystem>
#include <optional>
#include <shlobj.h>
#include <shlwapi.h>

extern "C" IMAGE_DOS_HEADER __ImageBase;

namespace eve::shell {
namespace {
constexpr auto thumbSlot = L"{e357fccd-a995-4576-b01f-234630154e96}";
constexpr auto previewSlot = L"{8895b1c6-b41f-4c1c-a562-0d564250836f}";
constexpr auto prevhost = L"{6d2b5079-2f0b-48dd-ab7f-97cec514d30b}";
constexpr auto marker = L"ExplorerVisualExt.Created";
// Windows' built-in plain-text previewer: a generic fallback that a per-extension previewer may replace.
constexpr auto genericTextPreview = L"{1531d583-8375-4d3f-b5fb-d23bbd169f22}";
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
// A string value, or nullopt when it does not exist. Unreadable values report "?" so callers treat them as foreign.
std::optional<std::wstring> stringValue(HKEY root, const std::wstring& path, const wchar_t* name = nullptr) {
    wchar_t data[2048]{};
    DWORD bytes = sizeof(data) - sizeof(wchar_t);
    const auto rc = RegGetValueW(root, path.c_str(), name, RRF_RT_REG_SZ, nullptr, data, &bytes);
    if (missing(rc)) return std::nullopt;
    if (rc != ERROR_SUCCESS) return std::wstring(L"?");
    return std::wstring(data);
}
bool generic(std::wstring_view icon) {
    constexpr std::wstring_view tail = L"shell32.dll,0";
    return icon.size() >= tail.size() && _wcsicmp(icon.substr(icon.size() - tail.size()).data(), tail.data()) == 0;
}
// The CLSIDs are ours, so a server registered by this DLL from another folder (the checkout was moved) is stale rather
// than foreign; only a different file name is a real conflict.
bool sameFile(const std::wstring& registered, const std::wstring& dll) {
    return _wcsicmp(std::filesystem::path(registered).filename().c_str(),
                    std::filesystem::path(dll).filename().c_str()) == 0;
}
struct Registration {
    struct Addition { std::wstring path; const wchar_t* name; bool key; };
    // A per-user value of another product that this run overwrote (takeover); an aborted install puts it back.
    struct Replacement { std::wstring path, previous; };
    // A key of the lookup order that carries a preview handler of someone else.
    struct Rival { std::wstring owner, value; };
    std::vector<Addition> additions;
    std::vector<Replacement> replaced;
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
        for (auto& r : replaced | std::views::reverse) setDefault(r.path, r.previous);
    }
    void setDefault(const std::wstring& path, const std::wstring& data) const noexcept {
        LOG_IF_WIN32_ERROR(RegSetKeyValueW(root.get(), path.c_str(), nullptr, REG_SZ, data.c_str(),
            static_cast<DWORD>((data.size() + 1) * sizeof(wchar_t))));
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
    // True for a key this product created (see `open(..., true)`).
    [[nodiscard]] bool marked(const std::wstring& path) const {
        return RegGetValueW(root.get(), path.c_str(), marker, RRF_RT_REG_DWORD, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
    }
    // Points an entry of ours that was written from another folder at this one, so that `value` treats it as ours.
    void repoint(const std::wstring& path, const std::wstring& data) {
        THROW_IF_WIN32_ERROR(RegSetKeyValueW(root.get(), path.c_str(), nullptr, REG_SZ, data.c_str(),
            static_cast<DWORD>((data.size() + 1) * sizeof(wchar_t))));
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
        if (const auto registered = stringValue(root.get(), sub);
            registered && _wcsicmp(registered->c_str(), dll.c_str()) != 0) {
            if (!sameFile(*registered, dll)) {
                // Another product's server: installing refuses it, uninstalling leaves it alone.
                THROW_HR_IF(HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS), install);
                return;
            }
            repoint(sub, dll);
        }
        value(path, nullptr, label);
        if (preview) value(path, L"AppID", prevhost);
        value(sub, nullptr, dll);
        value(sub, L"ThreadingModel", L"Apartment");
        prune(sub);
        prune(path);
    }
    // Every key of the lookup order that carries a handler of `slot` other than `id`: the extension itself, its system
    // association, its ProgID and the ProgID the user picked. Windows reads a ProgID before the extension, so a handler
    // registered there beats one registered for the extension. Perceived-type keys (text, image, ...) are not owners:
    // they only provide a generic fallback, which a per-extension entry legitimately replaces.
    static std::vector<Rival> rivals(const std::wstring& ext, const wchar_t* slot, const std::wstring& id) {
        std::vector<std::wstring> owners{ext, L"SystemFileAssociations\\" + ext};
        const auto add = [&](std::optional<std::wstring> progid) {
            // A ProgID with a separator would address a deeper key, so it is no owner.
            if (!progid || progid->empty() || progid->size() > 255 || progid->find_first_of(L"\\/") != progid->npos) return;
            if (std::ranges::none_of(owners, [&](const std::wstring& o) { return _wcsicmp(o.c_str(), progid->c_str()) == 0; }))
                owners.push_back(std::move(*progid));
        };
        add(stringValue(HKEY_CLASSES_ROOT, ext));
        add(stringValue(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\FileExts\\" +
                                               ext + L"\\UserChoice", L"ProgId"));
        std::vector<Rival> found;
        for (auto& owner : owners) {
            const auto current = stringValue(HKEY_CLASSES_ROOT, owner + L"\\ShellEx\\" + slot);
            if (current && _wcsicmp(current->c_str(), id.c_str()) != 0) found.push_back({std::move(owner), *current});
        }
        return found;
    }
    // Deletes the empty keys of `path` that this product created, from the innermost one outwards.
    void pruneChain(std::wstring path) {
        for (;;) {
            prune(path, true);
            const auto cut = path.rfind(L'\\');
            if (cut == path.npos) return;
            path.resize(cut);
        }
    }
    // The journal of takeovers (value name: the owner key; data: the handler that was there before, empty for none).
    // It is written once per owner by the run that first replaces the value, and unregistering reads it.
    std::wstring journal;
    void remember(const std::wstring& owner, const std::wstring& previous) {
        const auto key = open(journal);
        if (!key || RegQueryValueExW(key.get(), owner.c_str(), nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS) return;
        THROW_IF_WIN32_ERROR(RegSetValueExW(key.get(), owner.c_str(), 0, REG_SZ,
            reinterpret_cast<const BYTE*>(previous.c_str()), static_cast<DWORD>((previous.size() + 1) * sizeof(wchar_t))));
    }
    // Makes `id` the handler of `slot` at `owner` in the per-user hive, whatever was there, and journals what it replaced.
    void shadow(const std::wstring& owner, const wchar_t* slot, const std::wstring& id) {
        const auto shell = owner + L"\\ShellEx";
        const auto path = shell + L"\\" + slot;
        const auto own = stringValue(root.get(), path);
        if (own && (*own == L"?" || _wcsicmp(own->c_str(), id.c_str()) == 0)) return;
        for (auto cut = owner.find(L'\\'); cut != owner.npos; cut = owner.find(L'\\', cut + 1)) open(owner.substr(0, cut), true);
        open(owner, true);
        open(shell, true);
        open(path, true);
        remember(owner, own.value_or(L""));
        if (own) replaced.push_back({path, *own});
        else additions.push_back({path, nullptr, false});
        setDefault(path, id);
    }
    // Uninstall: puts back the handlers that a takeover replaced and removes the ones that were only added. Returns the
    // owners whose keys may be empty now; the caller prunes them once everything else of ours is gone from them.
    std::vector<std::wstring> restore(const wchar_t* slot, const std::wstring& id) {
        std::vector<std::wstring> owners;
        auto key = open(journal);
        if (!key) return owners;
        std::vector<std::pair<std::wstring, std::wstring>> entries;
        for (DWORD i = 0;; ++i) {
            wchar_t name[512]{}, data[2048]{};
            DWORD nameLength = ARRAYSIZE(name), bytes = sizeof(data) - sizeof(wchar_t), type{};
            const auto rc = RegEnumValueW(key.get(), i, name, &nameLength, nullptr, &type, reinterpret_cast<BYTE*>(data), &bytes);
            if (rc == ERROR_NO_MORE_ITEMS) break;
            if (rc == ERROR_SUCCESS && type == REG_SZ) entries.emplace_back(name, data);
            else if (rc != ERROR_SUCCESS && rc != ERROR_MORE_DATA) THROW_WIN32(rc);
        }
        for (const auto& [owner, previous] : entries) {
            const auto path = owner + L"\\ShellEx\\" + slot;
            // A value somebody else changed after us is theirs now.
            if (const auto current = stringValue(root.get(), path); current && _wcsicmp(current->c_str(), id.c_str()) == 0) {
                if (!previous.empty()) {
                    setDefault(path, previous);
                } else {
                    const auto rc = RegDeleteKeyValueW(root.get(), path.c_str(), nullptr);
                    if (!missing(rc)) THROW_IF_WIN32_ERROR(rc);
                    prune(path, true);
                }
            }
            THROW_IF_WIN32_ERROR(RegDeleteValueW(key.get(), owner.c_str()));
            owners.push_back(owner);
        }
        key.reset();
        prune(journal);
        return owners;
    }
    // An HKCU value of another product (or a generic text previewer a user set up by hand) is never overwritten,
    // except for an extension that `takeover` names, which replaces whatever holds the preview slot. Windows' generic
    // text previewer is only a fallback, so a real preview handler always replaces it.
    // `force` also replaces a provider that another registration supplies for this extension, but only inside HKCU.
    void associate(const std::wstring& ext, const wchar_t* slot, const std::wstring& id, bool force = false,
                   bool takeover = false) {
        const auto shell = ext + L"\\ShellEx";
        const auto path = shell + L"\\" + slot;
        if (install) {
            const bool preview = _wcsicmp(slot, previewSlot) == 0;
            const auto others = rivals(ext, slot, id);
            const auto fallback = [](const Rival& r) { return _wcsicmp(r.value.c_str(), genericTextPreview) == 0; };
            if (preview && (takeover || (!others.empty() && std::ranges::all_of(others, fallback)))) {
                shadow(ext, slot, id);
                for (const auto& rival : others)
                    if (_wcsicmp(rival.owner.c_str(), ext.c_str()) != 0) shadow(rival.owner, slot, id);
                return;
            }
            const auto own = stringValue(root.get(), path);
            if (own && _wcsicmp(own->c_str(), id.c_str()) != 0) return;
            if (!force && std::ranges::any_of(others, [&](const Rival& r) { return !(preview && fallback(r)); })) return;
            open(ext, true);
            open(shell, true);
            open(path, true);
        }
        value(path, nullptr, id);
        prune(path, true);
    }
    // Gives a generic-looking extension its labeled type icon. Real icons (including ProgID ones) are never replaced,
    // but an icon this product wrote from another folder is stale and follows the checkout.
    void icon(const std::wstring& ext, const std::filesystem::path& folder) {
        const auto file = (folder / L"icons" / (ext.substr(1) + L".ico")).wstring();
        const auto path = ext + L"\\DefaultIcon";
        const auto own = stringValue(root.get(), path);
        const bool differs = own && _wcsicmp(own->c_str(), file.c_str()) != 0;
        if (install) {
            std::error_code ignored;
            if (!std::filesystem::is_regular_file(file, ignored)) return;
            const bool stale = differs && marked(path);
            if (!stale) {
                wchar_t existing[2048]{};
                DWORD length = ARRAYSIZE(existing);
                if (SUCCEEDED(AssocQueryStringW(ASSOCF_NONE, ASSOCSTR_DEFAULTICON, ext.c_str(), nullptr, existing, &length)) &&
                    !generic(existing) && _wcsicmp(existing, file.c_str()) != 0)
                    return;
                if (differs) return;
            }
            open(ext, true);
            open(path, true);
            if (stale) repoint(path, file);
        } else if (differs && marked(path)) {
            repoint(path, file);
        }
        value(path, nullptr, file);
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
    const auto thumb = guid(__uuidof(Thumbnail)), preview = guid(__uuidof(Preview)), directory = guid(__uuidof(FolderPreview));
    Registration reg(install);
    reg.journal = L"CLSID\\" + preview + L"\\Takeover";
    // The journal lives under the preview server's key, so what a takeover replaced comes back before that key is pruned.
    std::vector<std::wstring> restored;
    if (!install) restored = reg.restore(previewSlot, preview);
    reg.server(thumb, L"Explorer Visual Thumbnail");
    reg.server(preview, L"Explorer Visual Preview", true);
    reg.server(guid(__uuidof(PropertyStore)), L"Explorer Visual Properties");
    const auto folder = std::filesystem::path(module()).parent_path();
    for (auto handler : HandlerRegistry::handlers()) for (auto ext : handler->extensions()) {
        if (HandlerRegistry::blocked(ext)) return E_ACCESSDENIED;
        if (!registry.lookup(ext)) continue;
        const std::wstring suffix(ext.begin(), ext.end());
        // Native archives keep Windows' thumbnails and icons; only the preview pane lists their contents.
        const bool native = HandlerRegistry::previewOnly(ext);
        if (!native) reg.associate(suffix, thumbSlot, thumb, HandlerRegistry::overrides(ext));
        reg.associate(suffix, previewSlot, preview, false, HandlerRegistry::takesOverPreview(ext));
        // Icon files are previewed as themselves; every other extension may get a labeled type icon.
        if (!native && suffix != L".ico" && suffix != L".cur") reg.icon(suffix, folder);
        reg.prune(suffix + L"\\ShellEx", true);
        reg.prune(suffix, true);
    }
    // Explorer reads Directory\ShellEx for every folder, so this is what fills the Preview pane of a folder.
    if (!install || registry.folders) {
        reg.server(directory, L"Explorer Visual Folder Preview", true);
        reg.associate(L"Directory", previewSlot, directory);
        reg.prune(L"Directory\\ShellEx", true);
        reg.prune(L"Directory", true);
    }
    // Keys that only held a takeover are empty now; the owners of other products' handlers are pruned like any other.
    for (const auto& owner : restored) reg.pruneChain(owner + L"\\ShellEx");
    reg.additions.clear();
    reg.replaced.clear();
    if (install && !registry.folders) {
        // Folder previews were turned off after an earlier registration: take that registration out again.
        try {
            Registration off(false);
            off.server(directory, L"Explorer Visual Folder Preview", true);
            off.associate(L"Directory", previewSlot, directory);
            off.prune(L"Directory\\ShellEx", true);
            off.prune(L"Directory", true);
        } catch (...) { LOG_CAUGHT_EXCEPTION(); }
    }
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
