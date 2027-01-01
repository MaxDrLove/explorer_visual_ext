#include "server.h"
#include <roapi.h>
#include <winstring.h>
#include <windows.foundation.h>
#include <windows.system.h>
#include <wil/com.h>

namespace eve::shell {
namespace {
template<size_t N>
HRESULT reference(const wchar_t (&text)[N], HSTRING_HEADER& header, HSTRING& out) noexcept {
    return WindowsCreateStringReference(text, static_cast<UINT32>(N - 1), &header, &out);
}
}

HRESULT launchUri(PCWSTR url) noexcept {
    using namespace ABI::Windows::Foundation;
    using namespace ABI::Windows::System;
    RETURN_HR_IF(E_POINTER, !url);
    const size_t length = wcslen(url);
    RETURN_HR_IF(E_INVALIDARG, length == 0 || length > 4096);
    HSTRING_HEADER uriClassHeader{}, launcherClassHeader{}, textHeader{};
    HSTRING uriClass{}, launcherClass{}, text{};
    RETURN_IF_FAILED(reference(RuntimeClass_Windows_Foundation_Uri, uriClassHeader, uriClass));
    RETURN_IF_FAILED(reference(RuntimeClass_Windows_System_Launcher, launcherClassHeader, launcherClass));
    RETURN_IF_FAILED(WindowsCreateStringReference(url, static_cast<UINT32>(length), &textHeader, &text));
    wil::com_ptr<IUriRuntimeClassFactory> uris;
    RETURN_IF_FAILED(RoGetActivationFactory(uriClass, IID_PPV_ARGS(uris.put())));
    wil::com_ptr<IUriRuntimeClass> uri;
    RETURN_IF_FAILED(uris->CreateUri(text, uri.put()));
    wil::com_ptr<ILauncherStatics> launcher;
    RETURN_IF_FAILED(RoGetActivationFactory(launcherClass, IID_PPV_ARGS(launcher.put())));
    // The launch goes on after the operation is released; its outcome is not awaited.
    wil::com_ptr<IAsyncOperation<bool>> operation;
    RETURN_IF_FAILED(launcher->LaunchUriAsync(uri.get(), operation.put()));
    return S_OK;
}
}
