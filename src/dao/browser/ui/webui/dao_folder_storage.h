// Copyright 2026 Dao Browser Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef DAO_BROWSER_UI_WEBUI_DAO_FOLDER_STORAGE_H_
#define DAO_BROWSER_UI_WEBUI_DAO_FOLDER_STORAGE_H_

#include <optional>
#include <set>
#include <string>

#include "base/files/file_path.h"
#include "base/memory/scoped_refptr.h"
#include "base/values.h"

namespace base {
class SequencedTaskRunner;
}

namespace dao {

scoped_refptr<base::SequencedTaskRunner> GetFolderFileTaskRunner();
std::optional<std::string> MergeFolderData(const std::string& base_json,
                                          const std::string& json,
                                          const std::string& current_json);
enum class FolderEdit { kAdd, kRename, kRemove };
// Settings edit the actual profile folders; removal releases every child tab.
// Names are trimmed, unique ignoring case, and limited to 100 codepoints.
std::optional<std::string> EditFolderData(const std::string& json,
                                          FolderEdit edit,
                                          const std::string& id,
                                          const std::string& name);
// Validates and edits the latest file under the shared storage lock.
std::optional<std::string> EditFolderFile(const base::FilePath& path,
                                          FolderEdit edit,
                                          const std::string& id,
                                          const std::string& name);
std::optional<std::string> ReadFolderFile(const base::FilePath& path);
// Apply only the changes from base_json to json to the latest profile file.
// Invalid/unreadable data fails closed, preserving the previous file.
bool UpdateFolderFile(const base::FilePath& path,
                      const std::string& base_json,
                      const std::string& json);
std::optional<std::string> UpdateFolderFileReturningJson(
    const base::FilePath& path,
    const std::string& base_json,
    const std::string& json);

// Moves `folder_id` to the top and appends `tabs` (tabId, url and title).
// Creates the folder as `folder_name` only when there are tabs to add.
// Returns true if the folder is now first, including when already there.
bool AddTabsToFolderFile(const base::FilePath& path,
                         const std::string& folder_id,
                         const std::string& folder_name,
                         const base::ListValue& tabs);

// Classification commits only if the latest normalized snapshot matches base.
bool UpdateFolderFileIfUnchanged(const base::FilePath& path,
                                 const std::string& base_json,
                                 const std::string& json);

// Extracts the set of stable tabIds currently stored inside folder children.
std::optional<std::set<std::string>> ExtractFolderTabIds(
    const std::string& json);

struct MoveTabsToTopResult {
  std::string json;
  bool changed = false;
  bool in_folder = false;
};

// Moves `tabs` (ordered tab items with tabId, url, and title) to the top of
// top-level items, or—if `primary_tab_id` belongs to a folder—moves
// `primary_tab_id` to the top of that folder's children and expands the folder
// without changing membership. Empty folder data is left unchanged.
std::optional<MoveTabsToTopResult> MoveTabsToTopInFolderData(
    const std::string& json,
    const base::ListValue& tabs,
    const std::string& primary_tab_id);

std::optional<MoveTabsToTopResult> MoveTabsToTopInFolderFile(
    const base::FilePath& path,
    const base::ListValue& tabs,
    const std::string& primary_tab_id);

}  // namespace dao

#endif  // DAO_BROWSER_UI_WEBUI_DAO_FOLDER_STORAGE_H_
