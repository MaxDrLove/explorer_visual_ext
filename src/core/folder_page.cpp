#include "folder_page.h"

// Placeholder, to be replaced by the real folder listing.
namespace eve {
Result<PreviewPage> folderPage(std::wstring_view, Language, UINT, Viewport, size_t) {
    return fail("Folder preview is not implemented yet", E_NOTIMPL);
}
}
