// Copyright 2026 Dao Browser Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef DAO_BROWSER_UI_WEBUI_DAO_SIDEBAR_UI_H_
#define DAO_BROWSER_UI_WEBUI_DAO_SIDEBAR_UI_H_

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "base/callback_list.h"
#include "base/files/file_path.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/timer/timer.h"
#include "base/values.h"
#include "chrome/browser/ui/tabs/tab_strip_model_observer.h"
#include "components/download/content/public/all_download_item_notifier.h"
#include "content/public/browser/media_player_id.h"
#include "content/public/browser/media_session.h"
#include "content/public/browser/web_contents_observer.h"
#include "content/public/browser/web_ui_controller.h"
#include "content/public/browser/web_ui_message_handler.h"
#include "content/public/browser/webui_config.h"
#include "dao/browser/updater/dao_updater_service.h"
#include "dao/browser/performance/dao_resource_usage_monitor.h"
#include "dao/browser/ui/webui/dao_pinned_tab_model.h"
#include "mojo/public/cpp/bindings/receiver_set.h"
#include "services/media_session/public/mojom/media_session.mojom.h"
#include "ui/gfx/geometry/point.h"
#include "ui/menus/simple_menu_model.h"

class BrowserWindowInterface;
class Profile;

namespace content {
class DownloadManager;
class WebContents;
}  // namespace content

namespace download {
class DownloadItem;
}  // namespace download

namespace sessions::tab_restore {
struct Tab;
}  // namespace sessions::tab_restore

namespace views {
class MenuRunner;
class Widget;
}  // namespace views

namespace tabs {
class TabInterface;
}  // namespace tabs

namespace dao {

class DaoAgentSpacesHandler;
class DaoSidebarUI;
class DaoSplitView;
struct DaoMcpServiceStatus;

// WebUI config for dao://sidebar
class DaoSidebarUIConfig : public content::WebUIConfig {
 public:
  DaoSidebarUIConfig();

  // content::WebUIConfig:
  std::unique_ptr<content::WebUIController> CreateWebUIController(
      content::WebUI* web_ui,
      const GURL& url) override;
};

// Message handler for the sidebar WebUI.
class DaoSidebarUIHandler : public content::WebUIMessageHandler,
                            public TabStripModelObserver,
                            public download::AllDownloadItemNotifier::Observer,
                            public ui::SimpleMenuModel::Delegate,
                            public media_session::mojom::MediaSessionObserver,
                            public DaoUpdaterServiceObserver,
                            public DaoResourceUsageMonitor::Observer {
 public:
  DaoSidebarUIHandler();
  ~DaoSidebarUIHandler() override;

  // Set the browser this handler operates on.
  void SetBrowser(BrowserWindowInterface* browser);

  // Refreshes folder data in all sidebar windows of `profile` after a
  // profile-level writer updates dao_folders.json. A promoted folder should
  // also precede loose tabs that are only known to the live sidebar.
  static void NotifyFolderDataChanged(Profile* profile,
                                      const std::string& top_folder_id = {});
  static void UpdateFolderTabIdsCache(Profile* profile,
                                      const std::string& json);
  static std::optional<std::string> ReadFolderData(Profile* profile);
  static bool UpdateFolderData(Profile* profile,
                               const std::string& base_json,
                               const std::string& json);
  // Moves an existing open tab to the top of `target_browser` (migrating it
  // across normal same-profile windows when needed, preserving pinned state
  // and folder membership) and activates it.
  static bool MoveOpenTabToTopAndActivate(
      BrowserWindowInterface* target_browser,
      tabs::TabInterface* tab);

  // content::WebUIMessageHandler:
  void RegisterMessages() override;
  void OnJavascriptAllowed() override;
  void OnJavascriptDisallowed() override;

  // TabStripModelObserver:
  void OnTabStripModelChanged(
      TabStripModel* tab_strip_model,
      const TabStripModelChange& change,
      const TabStripSelectionChange& selection) override;
  void OnTabChangedAt(tabs::TabInterface* tab,
                      TabChangeType change_type) override;
  void OnTabPinnedStateChanged(tabs::TabInterface* tab, int index) override;

  // download::AllDownloadItemNotifier::Observer:
  void OnManagerInitialized(content::DownloadManager* manager) override;
  void OnDownloadCreated(content::DownloadManager* manager,
                         download::DownloadItem* item) override;
  void OnDownloadUpdated(content::DownloadManager* manager,
                         download::DownloadItem* item) override;
  void OnDownloadRemoved(content::DownloadManager* manager,
                         download::DownloadItem* item) override;

  // ui::SimpleMenuModel::Delegate:
  bool IsCommandIdEnabled(int command_id) const override;
  bool GetAcceleratorForCommandId(
      int command_id,
      ui::Accelerator* accelerator) const override;
  void ExecuteCommand(int command_id, int event_flags) override;
  void MenuClosed(ui::SimpleMenuModel* source) override;

  // media_session::mojom::MediaSessionObserver:
  void MediaSessionInfoChanged(
      media_session::mojom::MediaSessionInfoPtr session_info) override;
  void MediaSessionMetadataChanged(
      const std::optional<media_session::MediaMetadata>& metadata) override {}
  void MediaSessionActionsChanged(
      const std::vector<media_session::mojom::MediaSessionAction>& actions)
      override;
  void MediaSessionImagesChanged(
      const base::flat_map<media_session::mojom::MediaSessionImageType,
                           std::vector<media_session::MediaImage>>& images)
      override {}
  void MediaSessionPositionChanged(
      const std::optional<media_session::MediaPosition>& position) override;

  // DaoUpdaterServiceObserver:
  void OnDaoUpdateStatusChanged(const DaoUpdateStatus& status) override;
  void OnResourceUsageChanged(content::WebContents* contents) override;
  bool IsResourceAlertMediaPlaying(content::WebContents* contents) const override;

  base::ListValue GetPinnedItemsForTesting();
  base::DictValue GetSidebarStateForTesting();
  base::DictValue GetTabUpdateForTesting(int index);
  base::DictValue GetUpdateStateForTesting();
  void PinTabForTesting(int index, int pinned_target_index = -1);
  void UnpinPinnedItemForTesting(const std::string& id,
                                 int target_index = -1);
  void ActivateOrOpenPinnedItemForTesting(const std::string& id);
  void ClosePinnedItemTabForTesting(const std::string& id);
  bool LoadPinnedItemsForTesting(const std::string& json);
  void SetSessionRestoreCompletedForTesting(bool completed);
  void SetStaleTabIdsForTesting(std::set<std::string> tab_ids);
  void LoadFoldersForTesting(const std::string& callback_id);
  void SaveFoldersForTesting(const std::string& json,
                              const std::string& base_json = {});
  static void WaitForFolderFileTasksForTesting();
  int CloseTabsByIdForTesting(const base::ListValue& tab_ids);
  views::Widget* ShowDeleteFolderDialogForTesting(
      const std::string& folder_id);
  int CloseDuplicateTabsForTesting();

 private:
  friend class DaoSidebarContextMenuTestApi;
  friend class DaoSidebarMediaTestApi;

  // Returns the split view for this browser, or nullptr.
  DaoSplitView* GetSplitView() const;

  // Whether |contents| belongs to any split group with 2+ members.
  bool IsInAnySplitGroup(content::WebContents* contents) const;

  // Move group members around |anchor|, preserving their relative order
  // as given by |group_ordered|.
  void PlaceGroupAroundAnchor(
      const std::vector<content::WebContents*>& group_ordered,
      content::WebContents* anchor);

  void PushFullState();
  void RefreshResourceReminder();
  base::DictValue BuildSidebarState();
  base::ListValue BuildPinnedItems();
  bool ReconcilePinnedItems(bool restore_complete);
  std::pair<BrowserWindowInterface*, int> FindOpenPinnedTabForItem(
      const DaoPinnedTabItem& item) const;
  void PersistBackingIdentity(content::WebContents* contents);
  void RecordPinnedActivationResult(const DaoPinnedTabItem& item,
                                    DaoPinnedTabState prior_state,
                                    const char* match_method,
                                    int tab_count_before,
                                    const char* result);
  void OnSessionRestoreDone(Profile* profile, int num_tabs_restored);
  bool IsPinnedSessionRestoreComplete() const;
  void RegisterPinnedItemsProfileHandler();
  void UnregisterPinnedItemsProfileHandler();
  bool AdoptPinnedItemsFromProfileState();
  void PublishPinnedItemsToProfileHandlers();
  void SchedulePinnedItemsProfileRefresh();
  void LoadPinnedItemsThenPushFullState();
  void SelectNonStaleTab(std::string expected_stale_tab_id);
  void SavePinnedItems();
  void PinTabAtIndex(int index, int pinned_target_index = -1);
  void UnpinPinnedItemById(std::string id, int target_index = -1);
  void ActivateOrOpenPinnedItem(const std::string& id);
  void ClosePinnedItemTab(std::string id);
  void MovePinnedItem(const std::string& id, int to_index);
  base::DictValue BuildTabUpdate(int index);
  void PushTabUpdate(int index);
  std::string GetInsertedActiveTabIdForScroll(
      const TabStripModelChange& change,
      const TabStripSelectionChange& selection) const;
  void OnSplitStateChanged();
  void ConsolidateSplitGroupTabs();
  void PushDownloadState();
  void PushActiveDownloads();
  void PushUpdateState();
  base::DictValue BuildUpdateState();
  static std::string UpdateStateToString(DaoUpdateState state);
  void OnMcpServiceStatusChanged(const DaoMcpServiceStatus& status);

  // Media playback widget.
  struct MediaTabState;
  class MediaPlaybackObserver : public content::WebContentsObserver {
   public:
    MediaPlaybackObserver(DaoSidebarUIHandler* handler, MediaTabState* tab);
    ~MediaPlaybackObserver() override;
    bool HasPlayingPlayers() const { return !playing_players_.empty(); }

    void DidUpdateAudioMutingState(bool muted) override;
    void MediaStartedPlaying(const MediaPlayerInfo& info,
                             const content::MediaPlayerId& id) override;
    void MediaStoppedPlaying(const MediaPlayerInfo& info,
                             const content::MediaPlayerId& id,
                             MediaStoppedReason reason) override;
    void MediaDestroyed(const content::MediaPlayerId& id) override;
    void PrimaryPageChanged(content::Page& page) override;

   private:
    const raw_ptr<DaoSidebarUIHandler> handler_;
    const raw_ptr<MediaTabState> tab_;
    std::set<content::MediaPlayerId> players_;
    std::set<content::MediaPlayerId> playing_players_;
  };
  struct MediaTabState {
    base::WeakPtr<content::WebContents> contents;
    std::unique_ptr<MediaPlaybackObserver> playback_observer;
    mojo::ReceiverId receiver_id = 0;
    media_session::mojom::MediaSessionInfoPtr info;
    std::optional<media_session::mojom::MediaPlaybackState> muted_playback;
    base::TimeTicks playing_since;
    bool ended = false;
    bool dismissed = false;
    bool has_prev = false;
    bool has_next = false;
  };
  void PushMediaPlaybackState();
  void SyncMediaSessionObservers();
  void ResetMediaSessionObservers();
  void UpdateMediaSessionInfo(
      MediaTabState& tab,
      media_session::mojom::MediaSessionInfoPtr info);
  void UpdateMediaSessionPosition(
      MediaTabState& tab,
      const std::optional<media_session::MediaPosition>& position);
  base::ListValue BuildActiveDownloadList();

  // JS message handlers
  void HandleGetInitialState(const base::ListValue& args);
  void HandleActivateTab(const base::ListValue& args);
  void HandleCloseTab(const base::ListValue& args);
  void HandleCloseTabsById(const base::ListValue& args);
  void HandleToggleMute(const base::ListValue& args);
  void HandleMoveTab(const base::ListValue& args);
  void HandleShowCommandBarForNewTab(const base::ListValue& args);
  void HandleFileDrop(const base::ListValue& args);
  void HandleSetDropInsertIndex(const base::ListValue& args);
  void HandleRequestDownloadState(const base::ListValue& args);
  void HandleShowDownloadStartedAnimation(const base::ListValue& args);
  void ShowDownloadStartedFeedback(download::DownloadItem* item);
  void OnDownloadAnimationFinished();
  void HandleRequestUpdateState(const base::ListValue& args);
  void HandleApplyReadyUpdate(const base::ListValue& args);
  void HandleOpenDownloadsFolder(const base::ListValue& args);
  void HandleOpenRecentFile(const base::ListValue& args);
  void HandleOpenDownload(const base::ListValue& args);
  void HandleCancelDownload(const base::ListValue& args);
  void HandleStartFileDrag(const base::ListValue& args);
  void HandleStartDownloadDrag(const base::ListValue& args);
  void HandleTabDragActive(const base::ListValue& args);
  void OnTabDragEnded(std::string tab_id, const gfx::Point& screen_point);
  void HandleMoveTabCrossWindow(const base::ListValue& args);
  void HandleDetachTabToNewWindow(const base::ListValue& args);
  bool IsClassificationTabEligible(const std::string& tab_id,
                                   const std::string& url) const;
  void HandleClassifyTabs(const base::ListValue& args);
  void HandleSaveClassifiedFolders(const base::ListValue& args);
  void HandleShowClassificationToast(const base::ListValue& args);
  void HandleLoadFolders(const base::ListValue& args);
  void HandleSaveFolders(const base::ListValue& args);
  void HandleSetStaleTabIds(const base::ListValue& args);
  void HandleShowTabContextMenu(const base::ListValue& args);
  void HandlePinTab(const base::ListValue& args);
  void HandleUnpinPinnedItem(const base::ListValue& args);
  void HandleActivateOrOpenPinnedItem(const base::ListValue& args);
  void HandleClosePinnedItemTab(const base::ListValue& args);
  void HandleMovePinnedItem(const base::ListValue& args);
  void HandleShowPinnedItemContextMenu(const base::ListValue& args);
  void HandleShowFolderContextMenu(const base::ListValue& args);
  void HandleShowDeleteFolderDialog(const base::ListValue& args);
  void HandleShowTabTooltip(const base::ListValue& args);
  void HandleShowTabPreview(const base::ListValue& args);
  void HandleShowDownloadTooltip(const base::ListValue& args);
  void HandleHideTabTooltip(const base::ListValue& args);

  // Media playback control handlers.
  void HandleMediaPlayPause(const base::ListValue& args);
  void HandleMediaPrevious(const base::ListValue& args);
  void HandleMediaNext(const base::ListValue& args);
  void HandleMediaDismiss(const base::ListValue& args);
  void HandleMediaPictureInPicture(const base::ListValue& args);
  void HandleMediaActivateTab(const base::ListValue& args);
  void OnMediaDocumentPipResult(int tab_index, bool success);

  // Sidebar context menu handler.
  void HandleShowSidebarContextMenu(const base::ListValue& args);

  // Context menu helpers.
  int FindVisualPosition(int tab_index) const;
  void CloseTabsInVisualRange(int from, int to);
  int CloseTabsById(const base::ListValue& tab_ids);
  views::Widget* ShowDeleteFolderDialog(const std::string& folder_id);
  void OnDeleteFolderDialogAccepted(std::string folder_id);
  int CountDuplicateTabsToClose() const;
  int CloseDuplicateTabs();
  int CloseTabsWithUndo(std::vector<int> indices, int message_id);
  void OnBatchTabsClosed(
      int message_id,
      std::string active_tab_id,
      std::vector<std::unique_ptr<sessions::tab_restore::Tab>> closed);
  void UndoBatchTabClose(
      std::string active_tab_id,
      std::vector<std::unique_ptr<sessions::tab_restore::Tab>> closed);
  void ClearContextMenuState();

  void OnScanResultReady(base::ListValue file_entries,
                         std::vector<base::FilePath> paths);
  static std::string FormatSpeed(int64_t bytes_per_sec);

  // Tab context menu command IDs.
  enum TabContextMenuCommand {
    kDuplicateTab = 0,
    kCopyLink,
    kCopyTabId,
    kToggleMute,
    kCloseTab,
    kCloseOtherTabs,
    kCloseTabsAbove,
    kCloseTabsBelow,
    kInspectSidebar,
    kPinTab,
    kMoveStaleTabsToFolder,
    kCloseDuplicateTabs,
    kPinnedOpen,
    kPinnedUnpin,
    kPinnedCloseTab,
    kPinnedCopyLink,
    kFolderRename,
    kFolderUnfolder,
    kFolderDelete,
    kMoveTabToNewWindow,
    kMoveTabToTop,
    kClassifyTabs,
    kClassifyTabsBelow,
    kOrganizeTabs,
    kCloseMultipleTabs,
  };

  bool classification_in_progress_ = false;
  uint64_t classification_generation_ = 0;
  std::map<std::string, std::string> classification_tab_urls_;
  raw_ptr<BrowserWindowInterface> browser_ = nullptr;

  class BatchTabCloseObserver;
  std::vector<std::unique_ptr<BatchTabCloseObserver>> batch_tab_close_observers_;

  // Media widget state.
  int media_widget_tab_index_ = -1;
  std::string media_widget_tab_id_;
  base::TimeTicks media_inactive_since_;
  base::OneShotTimer media_widget_timer_;
  bool has_prev_action_ = false;
  bool has_next_action_ = false;
  std::map<std::string, MediaTabState> media_tabs_;
  mojo::ReceiverSet<media_session::mojom::MediaSessionObserver, std::string>
      media_session_observers_;
  std::unique_ptr<download::AllDownloadItemNotifier> download_notifier_;
  std::set<uint32_t> in_progress_download_ids_;
  std::optional<std::pair<int, gfx::Point>> pending_download_animation_;
  std::vector<base::FilePath> recent_file_paths_;
  std::set<std::string> stale_tab_ids_;
  DaoPinnedTabModel pinned_tab_model_;
  bool pinned_items_loaded_ = false;
  bool pinned_items_load_pending_ = false;
  bool pinned_items_auto_save_enabled_ = true;
  bool pinned_items_profile_refresh_pending_ = false;
  bool initial_pinned_reconciliation_pending_ = false;
  bool session_restore_completed_ = false;
  bool saw_web_contents_replacement_ = false;
  std::set<std::string> reopening_pinned_item_ids_;
  std::map<int, std::string> persisted_tab_identities_;
  base::CallbackListSubscription session_restored_subscription_;
  base::CallbackListSubscription mcp_service_subscription_;
  std::string pending_scroll_target_tab_id_;

  // Context menu state.
  int context_menu_tab_index_ = -1;
  std::string context_menu_tab_id_;
  base::ListValue context_menu_classification_tab_ids_;
  std::string context_menu_pinned_item_id_;
  std::string context_menu_folder_id_;
  std::set<int> folder_tab_indices_;
  std::vector<int>
      visual_tab_order_;  // Tab model indices in visual order (top to bottom)
  std::unique_ptr<ui::SimpleMenuModel> organize_tabs_menu_model_;
  std::unique_ptr<ui::SimpleMenuModel> close_multiple_tabs_menu_model_;
  std::unique_ptr<ui::SimpleMenuModel> tab_context_menu_model_;
  std::unique_ptr<views::MenuRunner> tab_context_menu_runner_;

  base::WeakPtrFactory<DaoSidebarUIHandler> weak_factory_{this};
};

// WebUI controller for dao://sidebar
class DaoSidebarUI : public content::WebUIController {
 public:
  explicit DaoSidebarUI(content::WebUI* web_ui);
  ~DaoSidebarUI() override;

  void SetBrowser(BrowserWindowInterface* browser);
  DaoSidebarUIHandler* handler_for_testing() { return handler_; }

 private:
  raw_ptr<DaoSidebarUIHandler> handler_ = nullptr;
  raw_ptr<DaoAgentSpacesHandler> agent_spaces_handler_ = nullptr;
};

}  // namespace dao

#endif  // DAO_BROWSER_UI_WEBUI_DAO_SIDEBAR_UI_H_
