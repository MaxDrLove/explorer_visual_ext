#pragma once
#include "core.h"
#include <unknwn.h>

namespace eve::shell {
struct __declspec(uuid("b459dbb1-9434-4830-b508-0ba628a167a9")) Thumbnail;
struct __declspec(uuid("df07c70c-fe85-4c71-95bc-26a3657a2b03")) Preview;
struct __declspec(uuid("f51b31d6-1bd2-445c-a89a-d5689f271e29")) FolderPreview;
struct __declspec(uuid("f14ccf22-b648-4daf-ab30-ea02bad08946")) PropertyStore;

// What a Preview pane does for the reader beyond drawing: open a link, put text on the clipboard. A site that answers
// QueryService(__uuidof(IPreviewActions), ...) takes both over, so tests can watch them without starting a browser or
// touching the clipboard; Explorer does not, and the pane then does them itself.
struct __declspec(uuid("05c27d3c-25ca-46ab-bb81-27b3c7a1fa9c")) IPreviewActions : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE OpenLink(PCWSTR url) noexcept = 0;
    virtual HRESULT STDMETHODCALLTYPE CopyText(PCWSTR text) noexcept = 0;
};

// Hands `url` to the user's default handler for its scheme (browser, mail client). The preview host runs at low
// integrity, and ShellExecute from there would start the handler at low integrity too; the Windows.System.Launcher
// broker starts it as the user's normal process instead.
[[nodiscard]] HRESULT launchUri(PCWSTR url) noexcept;
}
