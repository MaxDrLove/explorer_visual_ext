#pragma once
#include "core.h"

namespace eve {
// Preview of a real folder in Explorer's preview pane (FolderPreview in the shell DLL, `eve-cli preview <folder>`).
// `path` is the folder's file system path. The page lists the sub-folders first and then the files, with their type,
// size and modification date; the header shows the folder name and its counts. Only the directory is enumerated:
// no file is opened or read. `first` is the index of the first listed entry; PreviewPage::total counts the entries.
// The page fills `view` (the pane) when it is not empty, otherwise it is a `side` square.
[[nodiscard]] Result<PreviewPage> folderPage(std::wstring_view path, Language language, UINT side, Viewport view,
                                             size_t first);
}
