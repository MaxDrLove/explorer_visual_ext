#include "server.h"
#include <shobjidl.h>
#include <thumbcache.h>
#include <propkey.h>
#include <bit>
#include <iostream>

namespace {
using namespace eve;
using GetClass = HRESULT (WINAPI*)(REFCLSID, REFIID, void**);
using Status = HRESULT (WINAPI*)();
template<class T> T entry(HMODULE dll, const char* name) {
    auto p = GetProcAddress(dll, name);
    THROW_LAST_ERROR_IF(!p);
    return std::bit_cast<T>(p);
}
wil::com_ptr<IInitializeWithStream> create(GetClass getClass, REFCLSID id, IStream* stream) {
    wil::com_ptr<IClassFactory> factory;
    THROW_IF_FAILED(getClass(id, IID_PPV_ARGS(factory.put())));
    wil::com_ptr<IInitializeWithStream> provider;
    THROW_IF_FAILED(factory->CreateInstance(nullptr, IID_PPV_ARGS(provider.put())));
    THROW_IF_FAILED(provider->Initialize(stream, STGM_READ));
    THROW_HR_IF(E_FAIL, provider->Initialize(stream, STGM_READ) != HRESULT_FROM_WIN32(ERROR_ALREADY_INITIALIZED));
    return provider;
}
void providers(HMODULE dll, const wchar_t* file) {
    const auto getClass = entry<GetClass>(dll, "DllGetClassObject");
    const auto canUnload = entry<Status>(dll, "DllCanUnloadNow");
    THROW_HR_IF(E_FAIL, canUnload() != S_OK);
    auto input = IByteStream::fromFile(file);
    if (!input) THROW_HR(input.error().hr);
    auto stream = (*input)->rewind();
    {
        auto p = create(getClass, __uuidof(shell::Thumbnail), stream.get()).query<IThumbnailProvider>();
        THROW_HR_IF(E_FAIL, canUnload() != S_FALSE);
        wil::unique_hbitmap bitmap;
        WTS_ALPHATYPE alpha{};
        THROW_IF_FAILED(p->GetThumbnail(128, bitmap.put(), &alpha));
        THROW_HR_IF(E_FAIL, !bitmap || alpha != WTSAT_ARGB);
    }
    {
        auto store = create(getClass, __uuidof(shell::PropertyStore), stream.get()).query<IPropertyStore>();
        DWORD count{};
        THROW_IF_FAILED(store->GetCount(&count));
        THROW_HR_IF(E_FAIL, count != 1 || SUCCEEDED(store->Commit()));
        PROPVARIANT value{};
        THROW_IF_FAILED(store->GetValue(PKEY_Comment, &value));
        auto cleanup = wil::scope_exit([&] { PropVariantClear(&value); });
        THROW_HR_IF(E_FAIL, value.vt != VT_LPWSTR || !wcsstr(value.pwszVal, L" lignes | UTF-8"));
    }
    {
        auto preview = create(getClass, __uuidof(shell::Preview), stream.get()).query<IPreviewHandler>();
        auto window = preview.query<IOleWindow>();
        auto site = preview.query<IObjectWithSite>();
        wil::unique_hwnd parent(CreateWindowExW(0, L"STATIC", L"", WS_POPUP,
            0, 0, 256, 256, nullptr, nullptr, nullptr, nullptr));
        THROW_LAST_ERROR_IF(!parent);
        RECT r{0, 0, 256, 256};
        THROW_IF_FAILED(preview->SetWindow(parent.get(), &r));
        THROW_IF_FAILED(preview->DoPreview());
        HWND child{};
        THROW_IF_FAILED(window->GetWindow(&child));
        THROW_HR_IF(E_FAIL, !IsChild(parent.get(), child));
        SendMessageW(child, WM_PAINT, 0, 0);
        THROW_IF_FAILED(preview->Unload());
        THROW_HR_IF(E_FAIL, IsWindow(child) != FALSE);
    }
    THROW_HR_IF(E_FAIL, canUnload() != S_OK);
}
void registration(HMODULE dll, const wchar_t* filename) {
    auto config = HandlerRegistry::configured();
    THROW_HR_IF(E_FAIL, !config || config->lookup(".RS") || !config->lookup(".md") || !config->lookup(".cpp"));
    wil::unique_hkey hive, classes;
    THROW_IF_WIN32_ERROR(RegLoadAppKeyW(filename, hive.put(), KEY_ALL_ACCESS, REG_PROCESS_APPKEY, 0));
    THROW_IF_WIN32_ERROR(RegCreateKeyExW(hive.get(), L"Software\\Classes", 0, nullptr, 0,
        KEY_ALL_ACCESS, nullptr, classes.put(), nullptr));
    THROW_IF_WIN32_ERROR(RegOverridePredefKey(HKEY_CURRENT_USER, hive.get()));
    auto restoreUser = wil::scope_exit([] { LOG_IF_WIN32_ERROR(RegOverridePredefKey(HKEY_CURRENT_USER, nullptr)); });
    THROW_IF_WIN32_ERROR(RegOverridePredefKey(HKEY_CLASSES_ROOT, classes.get()));
    auto restoreClasses = wil::scope_exit([] { LOG_IF_WIN32_ERROR(RegOverridePredefKey(HKEY_CLASSES_ROOT, nullptr)); });
    constexpr auto foreign = L".md\\ShellEx\\{e357fccd-a995-4576-b01f-234630154e96}";
    constexpr auto expected = L".qoi\\ShellEx\\{e357fccd-a995-4576-b01f-234630154e96}";
    const wchar_t other[] = L"{00000000-0000-0000-0000-000000000001}";
    THROW_IF_WIN32_ERROR(RegSetKeyValueW(classes.get(), foreign, nullptr, REG_SZ, other, sizeof(other)));
    auto value = [&](const wchar_t* path) {
        wchar_t buf[128]{};
        DWORD n = sizeof(buf);
        auto rc = RegGetValueW(classes.get(), path, nullptr, RRF_RT_REG_SZ, nullptr, buf, &n);
        if (rc != ERROR_FILE_NOT_FOUND && rc != ERROR_PATH_NOT_FOUND) THROW_IF_WIN32_ERROR(rc);
        return std::wstring(buf);
    };
    const auto add = entry<Status>(dll, "DllRegisterServer");
    const auto remove = entry<Status>(dll, "DllUnregisterServer");
    THROW_IF_FAILED(add());
    THROW_IF_FAILED(add());
    THROW_HR_IF(E_FAIL, value(expected).empty() || value(foreign) != other);
    THROW_HR_IF(E_FAIL, !value(L".rs\\ShellEx\\{e357fccd-a995-4576-b01f-234630154e96}").empty());
    for (const auto ext : HandlerRegistry::kWindowsNativeBlocklist) {
        const std::wstring suffix(ext.begin(), ext.end());
        wil::unique_hkey key;
        THROW_HR_IF(E_FAIL, RegOpenKeyExW(classes.get(), suffix.c_str(), 0, KEY_READ, key.put()) == ERROR_SUCCESS);
    }
    THROW_IF_FAILED(remove());
    THROW_IF_FAILED(remove());
    THROW_HR_IF(E_FAIL, !value(expected).empty() || value(foreign) != other);
    wil::unique_hkey leftover;
    THROW_HR_IF(E_FAIL, RegOpenKeyExW(classes.get(), L".qoi", 0, KEY_READ, leftover.put()) == ERROR_SUCCESS);
}
}
int wmain(int argc, wchar_t** argv) try {
    if (argc != 4) return 2;
    auto com = wil::CoInitializeEx(COINIT_APARTMENTTHREADED);
    wil::unique_hmodule dll(LoadLibraryExW(argv[1], nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32));
    THROW_LAST_ERROR_IF(!dll);
    providers(dll.get(), argv[2]);
    std::cout << "COM: thumbnail, read-only properties, preview and unload OK\n";
    registration(dll.get(), argv[3]);
    std::cout << "Private hive: registration, exclusions and removal OK\n";
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
