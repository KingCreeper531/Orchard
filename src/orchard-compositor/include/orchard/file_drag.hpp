#pragma once
// The Windows half of dragging files out of a Mac window (drag_out.hpp): the data object handed
// to DoDragDrop for files that already exist on Windows.
#include <windows.h>
#include <objidl.h>

#include <string>
#include <vector>

namespace orchard::compositor {

// The shell's own data object for `paths` (what File Explorer itself offers: CF_HDROP, shell ID
// lists, file names), with "Preferred DropEffect" set to copy. Falls back to make_hdrop_data_object
// when the shell can't make one. COM must be initialised on the calling thread.
HRESULT create_file_data_object(const std::vector<std::wstring>& paths, IDataObject** out);

// A minimal data object: CF_HDROP for `paths` and "Preferred DropEffect" = copy. It keeps
// whatever HGLOBAL formats a drop target or the drag image helper sets on it.
HRESULT make_hdrop_data_object(const std::vector<std::wstring>& paths, IDataObject** out);

// A WM_DROPFILES that is our own drag out coming back (OLE posts it, so it can arrive after the
// drag ended): every dropped path was offered (case-insensitive) and the drag ended at most 10 s
// ago (`ended_ms_ago`).
bool drop_is_own_drag(const std::vector<std::wstring>& dropped, const std::vector<std::wstring>& offered,
                      unsigned long long ended_ms_ago);

} // namespace orchard::compositor
