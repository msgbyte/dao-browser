// Copyright 2026 Dao Browser Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "dao/browser/ui/webui/dao_sidebar_ui.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "base/barrier_callback.h"
#include "base/base64.h"
#include "base/files/file_enumerator.h"
#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/json/json_writer.h"
#include "base/logging.h"
#include "base/no_destructor.h"
#include "base/run_loop.h"
#include "base/strings/utf_string_conversions.h"
#include "base/supports_user_data.h"
#include "base/task/bind_post_task.h"
#include "base/task/sequenced_task_runner.h"
#include "base/task/single_thread_task_runner.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"
#include "chrome/app/chrome_command_ids.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/devtools/devtools_window.h"
#include "chrome/browser/download/download_prefs.h"
#include "chrome/browser/platform_util.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/sessions/session_restore.h"
#include "chrome/browser/sessions/session_service_factory.h"
#include "chrome/browser/tab_list/tab_removed_reason.h"
#include "chrome/browser/ui/accelerator_utils.h"
#include "chrome/browser/ui/browser_commands.h"
#include "chrome/browser/ui/browser_tabrestore.h"
#include "chrome/browser/ui/browser_window.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/browser_window/public/desktop_browser_window_capabilities.h"
#include "chrome/browser/ui/browser_window/public/profile_browser_collection.h"
#include "chrome/browser/ui/navigator/browser_navigator.h"
#include "chrome/browser/ui/navigator/browser_navigator_params.h"
#include "chrome/browser/ui/recently_audible_helper.h"
#include "chrome/browser/ui/tabs/tab_enums.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/thumbnails/thumbnail_tab_helper.h"
#include "chrome/browser/ui/views/download/download_started_animation_views.h"
#include "chrome/browser/ui/views/frame/browser_view.h"
#include "chrome/common/webui_url_constants.h"
#include "chrome/grit/dao_sidebar_resources.h"
#include "chrome/grit/dao_sidebar_resources_map.h"
#include "chrome/grit/generated_resources.h"
#include "components/constrained_window/constrained_window_views.h"
#include "components/download/public/common/download_item.h"
#include "components/favicon/content/content_favicon_util.h"
#include "components/prefs/pref_service.h"
#include "components/sessions/content/content_live_tab.h"
#include "components/sessions/content/content_platform_specific_tab_data.h"
#include "components/sessions/content/session_tab_helper.h"
#include "components/sessions/core/tab_restore_types.h"
#include "components/tabs/public/tab_interface.h"
#include "content/public/browser/download_item_utils.h"
#include "content/public/browser/download_manager.h"
#include "content/public/browser/media_player_id.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/visibility.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_contents_observer.h"
#include "content/public/browser/web_ui_data_source.h"
#include "content/public/common/url_constants.h"
#include "dao/browser/agent/dao_agent_lock_tab_helper.h"
#include "dao/browser/agent/dao_agent_settings_handler.h"
#include "dao/browser/agent_space/dao_agent_space_service.h"
#include "dao/browser/dao_pref_names.h"
#include "dao/browser/mcp/dao_mcp_service.h"
#include "dao/browser/pip/dao_pip_interceptor.h"
#include "dao/browser/strings/grit/dao_strings.h"
#include "dao/browser/ui/views/dao_colors.h"
#include "dao/browser/ui/views/dao_command_bar_view.h"
#include "dao/browser/ui/views/dao_cross_window_drag.h"
#include "dao/browser/ui/views/dao_lucide_icons.h"
#include "dao/browser/ui/views/dao_native_util_mac.h"
#include "dao/browser/ui/views/dao_system_dialog.h"
#include "dao/browser/ui/views/dao_tab_commands.h"
#include "dao/browser/ui/views/dao_tab_identity.h"
#include "dao/browser/ui/views/dao_toast_view.h"
#include "dao/browser/ui/views/sidebar/dao_download_hover_details.h"
#include "dao/browser/ui/views/sidebar/dao_file_icon_util_mac.h"
#include "dao/browser/ui/views/sidebar/dao_sidebar_view.h"
#include "dao/browser/ui/views/sidebar/dao_tab_tooltip_view.h"
#include "dao/browser/ui/views/split/dao_split_view.h"
#include "dao/browser/ui/webui/dao_agent_spaces_handler.h"
#include "dao/browser/ui/webui/dao_folder_settings_handler.h"
#include "dao/browser/ui/webui/dao_folder_storage.h"
#include "dao/browser/ui/webui/dao_pinned_tab_storage.h"
#include "dao/browser/updater/dao_updater_service.h"
#include "services/network/public/mojom/content_security_policy.mojom.h"
#include "ui/base/accelerators/accelerator.h"
#include "ui/base/base_window.h"
#include "ui/base/clipboard/scoped_clipboard_writer.h"
#include "ui/base/l10n/l10n_util.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/base/mojom/dialog_button.mojom.h"
#include "ui/base/mojom/menu_source_type.mojom-shared.h"
#include "ui/base/mojom/ui_base_types.mojom-shared.h"
#include "ui/base/page_transition_types.h"
#include "ui/base/webui/web_ui_util.h"
#include "ui/base/window_open_disposition.h"
#include "ui/display/screen.h"
#include "ui/gfx/codec/jpeg_codec.h"
#include "ui/gfx/codec/png_codec.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/image/image.h"
#include "ui/gfx/image/image_skia.h"
#include "ui/gfx/image/image_skia_operations.h"
#include "ui/gfx/image/image_skia_rep.h"
#include "ui/gfx/text_constants.h"
#include "ui/views/controls/label.h"
#include "ui/views/controls/menu/menu_runner.h"
#include "ui/views/widget/widget.h"
#include "ui/views/window/dialog_delegate.h"
#include "url/url_constants.h"

namespace dao {

class DaoSidebarUIHandler::BatchTabCloseObserver
    : public content::WebContentsObserver {
 public:
  BatchTabCloseObserver(
      content::WebContents* contents,
      int index,
      bool pinned,
      base::OnceCallback<void(std::unique_ptr<sessions::tab_restore::Tab>)>
          callback)
      : content::WebContentsObserver(contents),
        tab_(std::make_unique<sessions::tab_restore::Tab>()),
        callback_(std::move(callback)) {
    auto* live_tab = sessions::ContentLiveTab::GetOrCreateForWebContents(contents);
    if (!live_tab->IsInitialBlankNavigation()) {
      for (int i = 0; i < live_tab->GetEntryCount(); ++i) {
        tab_->navigations.push_back(live_tab->GetEntryAtIndex(i));
      }
    }
    if (tab_->navigations.empty() && contents->GetController().GetPendingEntry()) {
      tab_->navigations.push_back(live_tab->GetPendingEntry());
    }
    tab_->current_navigation_index = live_tab->GetCurrentEntryIndex();
    tab_->tabstrip_index = index;
    tab_->pinned = pinned;
    tab_->platform_data = live_tab->GetPlatformSpecificTabData();
    tab_->user_agent_override = live_tab->GetUserAgentOverride();
    PopulateSidebarTabIdentityExtraData(contents, &tab_->extra_data);
  }

  void WebContentsDestroyed() override { Finish(true); }

  void BeforeUnloadFired(bool proceed) override {
    if (!proceed) {
      Finish(false);
    }
  }

  void BeforeUnloadDialogCancelled() override { Finish(false); }

 private:
  void Finish(bool closed) {
    Observe(nullptr);
    std::move(callback_).Run(closed ? std::move(tab_) : nullptr);
  }

  std::unique_ptr<sessions::tab_restore::Tab> tab_;
  base::OnceCallback<void(std::unique_ptr<sessions::tab_restore::Tab>)> callback_;
};

DaoSidebarUIHandler::MediaPlaybackObserver::MediaPlaybackObserver(
    DaoSidebarUIHandler* handler,
    MediaTabState* tab)
    : content::WebContentsObserver(tab->contents.get()),
      handler_(handler),
      tab_(tab) {}

DaoSidebarUIHandler::MediaPlaybackObserver::~MediaPlaybackObserver() = default;

void DaoSidebarUIHandler::MediaPlaybackObserver::DidUpdateAudioMutingState(
    bool muted) {
  // Tab muting removes players from MediaSession without stopping playback.
  if (muted && tab_->info && tab_->info->is_controllable && !tab_->ended &&
      tab_->info->state !=
          media_session::mojom::MediaSessionInfo::SessionState::kInactive) {
    tab_->muted_playback = tab_->info->playback_state;
  } else if (!muted) {
    tab_->muted_playback.reset();
  }
  handler_->PushMediaPlaybackState();
}

void DaoSidebarUIHandler::MediaPlaybackObserver::MediaStartedPlaying(
    const MediaPlayerInfo& info,
    const content::MediaPlayerId& id) {
  players_.insert(id);
  playing_players_.insert(id);
  tab_->ended = false;
  if (tab_->muted_playback) {
    tab_->muted_playback = media_session::mojom::MediaPlaybackState::kPlaying;
  }
  handler_->UpdateMediaSessionInfo(*tab_, std::move(tab_->info));
  handler_->PushMediaPlaybackState();
}

void DaoSidebarUIHandler::MediaPlaybackObserver::MediaStoppedPlaying(
    const MediaPlayerInfo& info,
    const content::MediaPlayerId& id,
    MediaStoppedReason reason) {
  players_.insert(id);
  playing_players_.erase(id);
  if (playing_players_.empty()) {
    if (tab_->muted_playback) {
      tab_->muted_playback = media_session::mojom::MediaPlaybackState::kPaused;
    }
    if (reason == MediaStoppedReason::kReachedEndOfStream) {
      tab_->ended = true;
      tab_->playing_since = base::TimeTicks();
      tab_->dismissed = false;
    }
    handler_->PushMediaPlaybackState();
  }
}

void DaoSidebarUIHandler::MediaPlaybackObserver::MediaDestroyed(
    const content::MediaPlayerId& id) {
  players_.erase(id);
  playing_players_.erase(id);
  if (players_.empty() && tab_->muted_playback) {
    tab_->muted_playback.reset();
    tab_->playing_since = base::TimeTicks();
    tab_->ended = true;
    tab_->dismissed = false;
    handler_->PushMediaPlaybackState();
  }
}

void DaoSidebarUIHandler::MediaPlaybackObserver::PrimaryPageChanged(
    content::Page& page) {
  players_.clear();
  playing_players_.clear();
  tab_->muted_playback.reset();
  tab_->info.reset();
  tab_->playing_since = base::TimeTicks();
  tab_->ended = true;
  tab_->dismissed = false;
  handler_->PushMediaPlaybackState();
}

class DeleteFolderDialog : public views::DialogDelegate {
 public:
  explicit DeleteFolderDialog(base::OnceClosure accept_callback) {
    SetOwnedByWidget(OwnedByWidgetPassKey());
    SetModalType(ui::mojom::ModalType::kWindow);
    SetShowCloseButton(false);
    SetTitle(l10n_util::GetStringUTF16(IDS_DAO_DELETE_FOLDER_DIALOG_TITLE));
    SetButtonLabel(
        ui::mojom::DialogButton::kOk,
        l10n_util::GetStringUTF16(IDS_DAO_DELETE_FOLDER_DIALOG_CONFIRM));
    SetButtonLabel(
        ui::mojom::DialogButton::kCancel,
        l10n_util::GetStringUTF16(IDS_DAO_DELETE_FOLDER_DIALOG_CANCEL));
    SetButtonStyle(ui::mojom::DialogButton::kOk,
                   ui::ButtonStyle::kProminent);
    SetAcceptCallback(std::move(accept_callback));

    auto description = std::make_unique<views::Label>(l10n_util::GetStringUTF16(
        IDS_DAO_DELETE_FOLDER_DIALOG_DESCRIPTION));
    description->SetMultiLine(true);
    description->SetHorizontalAlignment(gfx::ALIGN_LEFT);
    description->SetMaximumWidth(360);
    SetContentsView(std::move(description));
    ConfigureDaoSystemDialog(this);
  }

  DeleteFolderDialog(const DeleteFolderDialog&) = delete;
  DeleteFolderDialog& operator=(const DeleteFolderDialog&) = delete;

  ~DeleteFolderDialog() override = default;
};

namespace {

constexpr char kDaoWelcomeHost[] = "welcome";
constexpr char kDaoWelcomeURL[] = "dao://welcome/";

// Reuse Chromium's non-interactive, self-deleting native popup so the icon
// can travel across the page and sidebar WebContents without clipping.
class DaoDownloadStartedAnimation : public DownloadStartedAnimationViews {
  METADATA_HEADER(DaoDownloadStartedAnimation, DownloadStartedAnimationViews)

 public:
  DaoDownloadStartedAnimation(content::WebContents* contents,
                              const gfx::Point& start,
                              const gfx::Point& end,
                              const gfx::Rect& window_bounds,
                              base::OnceClosure landed)
      : DownloadStartedAnimationViews(
            contents, base::Milliseconds(560),
            ui::ImageModel::FromImageSkia(
                gfx::ImageSkiaOperations::CreateImageWithCircleBackground(
                    18, SpaceActive(),
                    CreateLucideImageSkia(LucideIcon::kDownload, 20,
                                         SK_ColorWHITE)))),
        start_(start),
        end_(end),
        control_(
            std::clamp(start.x() + 80, window_bounds.x() + 18,
                       window_bounds.right() - 18),
            std::max(window_bounds.y() + 18,
                     std::min(start.y(), end.y()) - 160)),
        landed_(std::move(landed)) {}

  ~DaoDownloadStartedAnimation() override {
    if (GetCurrentValue() >= 1.0) {
      std::move(landed_).Run();
    }
  }

 private:
  int Coordinate(int start, int control, int end) const {
    const double t = GetCurrentValue();
    const double u = 1.0 - t;
    // A quadratic Bezier: initially throw upward, then fall into the button.
    return std::lround(u * u * start + 2 * u * t * control + t * t * end);
  }

  int GetX() const override {
    return Coordinate(start_.x(), control_.x(), end_.x()) - GetWidth() / 2;
  }
  int GetY() const override {
    return Coordinate(start_.y(), control_.y(), end_.y()) - GetHeight() / 2;
  }
  int GetWidth() const override {
    const double t = GetCurrentValue();
    return std::lround(t < 0.15 ? 28 + 8 * t / 0.15
                              : 36 - 20 * (t - 0.15) / 0.85);
  }
  int GetHeight() const override { return GetWidth(); }
  float GetOpacity() const override {
    const double t = GetCurrentValue();
    return std::min({1.0, t / 0.08, (1.0 - t) / 0.18});
  }
  void OnBoundsChanged(const gfx::Rect& previous_bounds) override {
    SetImageSize(size());
    DownloadStartedAnimationViews::OnBoundsChanged(previous_bounds);
  }

  const gfx::Point start_;
  const gfx::Point end_;
  const gfx::Point control_;
  base::OnceClosure landed_;
};

BEGIN_METADATA(DaoDownloadStartedAnimation)
END_METADATA

const char kPrivateFolderDataKey = 0;

struct PrivateFolderData : base::SupportsUserData::Data {
  std::string json;
};

PrivateFolderData& GetPrivateFolderData(Profile* profile) {
  auto* data = static_cast<PrivateFolderData*>(
      profile->GetUserData(&kPrivateFolderDataKey));
  if (!data) {
    auto owned = std::make_unique<PrivateFolderData>();
    data = owned.get();
    profile->SetUserData(&kPrivateFolderDataKey, std::move(owned));
  }
  return *data;
}

const char kProfileFolderCacheKey = 0;

struct ProfileFolderCache : base::SupportsUserData::Data {
  std::string json;
  std::set<std::string> folder_tab_ids;
  uint64_t generation = 0;
};

ProfileFolderCache& GetProfileFolderCache(Profile* profile) {
  auto* data = static_cast<ProfileFolderCache*>(
      profile->GetUserData(&kProfileFolderCacheKey));
  if (!data) {
    auto owned = std::make_unique<ProfileFolderCache>();
    data = owned.get();
    profile->SetUserData(&kProfileFolderCacheKey, std::move(owned));
  }
  return *data;
}

bool IsTabInCachedFolder(Profile* profile, const std::string& tab_id) {
  if (!profile || tab_id.empty()) {
    return false;
  }
  auto* data = static_cast<ProfileFolderCache*>(
      profile->GetUserData(&kProfileFolderCacheKey));
  return data && data->folder_tab_ids.contains(tab_id);
}

struct PinnedItemsProfileState {
  std::set<DaoSidebarUIHandler*> handlers;
  DaoPinnedTabModel model;
  bool initialized = false;
};

std::map<Profile*, PinnedItemsProfileState>& GetPinnedItemsProfileStates() {
  static base::NoDestructor<std::map<Profile*, PinnedItemsProfileState>> states;
  return *states;
}

bool IsReplaceableFirstRunWelcomeURL(const GURL& url) {
  if (url.is_empty() || url == GURL(url::kAboutBlankURL) ||
      url == GURL(chrome::kChromeUINewTabURL) ||
      url == GURL(chrome::kChromeUINewTabPageURL)) {
    return true;
  }

  if (!url.SchemeIs(content::kChromeUIScheme)) {
    return false;
  }

  const auto host = url.host();
  return host == chrome::kChromeUINewTabHost ||
         host == chrome::kChromeUINewTabPageHost || host == kDaoWelcomeHost;
}

// Check if a tab is audible, matching Chrome's own detection logic.
// Uses RecentlyAudibleHelper (persists for 2s after audio stops) when
// available, falling back to IsCurrentlyAudible().
bool IsTabAudible(content::WebContents* contents) {
  auto* helper = RecentlyAudibleHelper::FromWebContents(contents);
  if (helper) {
    return helper->WasRecentlyAudible();
  }
  return contents->IsCurrentlyAudible();
}

double GetLastActiveTimeMs(content::WebContents* contents) {
  base::Time last_active_time = contents->GetLastActiveTime();
  if (last_active_time.is_null()) {
    last_active_time = base::Time::Now();
  }
  return last_active_time.InMillisecondsFSinceUnixEpoch();
}

content::WebContents* GetWebContentsAt(BrowserWindowInterface* browser,
                                       int tab_index) {
  if (!browser || tab_index < 0) {
    return nullptr;
  }
  TabStripModel* model = browser->tab_strip_model();
  if (tab_index >= model->count()) {
    return nullptr;
  }
  return model->GetWebContentsAt(tab_index);
}

void EnterMediaPictureInPicture(content::WebContents* contents) {
  if (!contents) {
    return;
  }
  content::MediaSession::Get(contents)->EnterPictureInPicture();
}

base::Time GetLastActiveTimeForDuplicateSelection(
    content::WebContents* contents) {
  base::Time last_active_time = contents->GetLastActiveTime();
  return last_active_time.is_null() ? base::Time() : last_active_time;
}

bool ShouldPreferDuplicateTab(content::WebContents* candidate,
                              int candidate_index,
                              content::WebContents* incumbent,
                              int incumbent_index,
                              int active_index) {
  const base::Time candidate_last_active_time =
      GetLastActiveTimeForDuplicateSelection(candidate);
  const base::Time incumbent_last_active_time =
      GetLastActiveTimeForDuplicateSelection(incumbent);
  if (candidate_last_active_time != incumbent_last_active_time) {
    return candidate_last_active_time > incumbent_last_active_time;
  }

  if (candidate_index == active_index || incumbent_index == active_index) {
    return candidate_index == active_index;
  }

  return candidate_index > incumbent_index;
}

std::string ImageSkiaToDataUrl(const gfx::ImageSkia& image) {
  if (image.isNull()) {
    return std::string();
  }
  // Request the 2x representation for Retina displays.  If only a 1x
  // bitmap exists, ImageSkia will scale it up automatically, so the
  // result is never worse than before and is sharp when a 2x rep is
  // available.
  const gfx::ImageSkiaRep& rep = image.GetRepresentation(2.0f);
  const SkBitmap& bitmap = rep.GetBitmap();
  if (bitmap.drawsNothing()) {
    return std::string();
  }
  auto png_data =
      gfx::PNGCodec::EncodeBGRASkBitmap(bitmap, /*discard_transparency=*/false);
  if (!png_data.has_value()) {
    return std::string();
  }
  return "data:image/png;base64," + base::Base64Encode(png_data.value());
}

// Light favicons need a contrasting background in the sidebar.
bool IsFaviconLight(const gfx::Image& favicon) {
  const SkBitmap* bitmap = favicon.ToSkBitmap();
  if (!bitmap || bitmap->drawsNothing()) {
    return false;
  }

  double luminance_sum = 0.0;
  int opaque_pixels = 0;

  for (int y = 0; y < bitmap->height(); ++y) {
    for (int x = 0; x < bitmap->width(); ++x) {
      SkColor color = bitmap->getColor(x, y);
      int alpha = SkColorGetA(color);
      // Skip fully transparent pixels.
      if (alpha < 10) {
        continue;
      }
      double r = SkColorGetR(color) / 255.0;
      double g = SkColorGetG(color) / 255.0;
      double b = SkColorGetB(color) / 255.0;
      luminance_sum += 0.299 * r + 0.587 * g + 0.114 * b;
      ++opaque_pixels;
    }
  }

  if (opaque_pixels == 0) {
    return false;
  }
  return (luminance_sum / opaque_pixels) > 0.85;
}

struct SidebarFavicon : base::SupportsUserData::Data {
  gfx::Image image;
  std::string url;
  bool is_light = false;
};

const SidebarFavicon& GetSidebarFavicon(content::WebContents* contents) {
  static const char kKey = 0;
  gfx::Image image = favicon::GetTabFaviconMaybeDesaturatedOnError(contents);
  auto* cached = static_cast<SidebarFavicon*>(contents->GetUserData(&kKey));
  // gfx::Image copies share storage until Chromium replaces the favicon.
  if (cached && cached->image == image) {
    return *cached;
  }
  auto next = std::make_unique<SidebarFavicon>();
  if (!image.IsEmpty()) {
    next->url = ImageSkiaToDataUrl(image.AsImageSkia());
    next->is_light = IsFaviconLight(image);
    next->image = std::move(image);
  }
  cached = next.get();
  contents->SetUserData(&kKey, std::move(next));
  return *cached;
}

constexpr int kMaxRecentFiles = 4;
constexpr int kThumbnailSize = 40;
constexpr char kPinnedTabsFileName[] = "dao_pinned_tabs.json";

struct ScanResult {
  std::vector<base::FilePath> paths;
  std::vector<base::DictValue> entries;
};

struct PinnedTabsLoadResult {
  bool success = false;
  std::string contents;
};

scoped_refptr<base::SequencedTaskRunner> GetRecentFilesTaskRunner() {
  static const base::NoDestructor<scoped_refptr<base::SequencedTaskRunner>>
      task_runner(
#if BUILDFLAG(IS_WIN)
          base::ThreadPool::CreateCOMSTATaskRunner(
#else
          base::ThreadPool::CreateSequencedTaskRunner(
#endif
              {base::MayBlock(), base::TaskPriority::USER_VISIBLE}));
  return *task_runner;
}

ScanResult ScanRecentFiles(base::FilePath download_dir) {
  struct FileEntry {
    base::FilePath path;
    base::Time modified_time;
  };
  std::vector<FileEntry> entries;

  base::FileEnumerator enumerator(download_dir, /*recursive=*/false,
                                  base::FileEnumerator::FILES);
  for (base::FilePath path = enumerator.Next(); !path.empty();
       path = enumerator.Next()) {
    if (path.BaseName().value()[0] == '.') {
      continue;
    }
    base::FileEnumerator::FileInfo info = enumerator.GetInfo();
    entries.push_back({path, info.GetLastModifiedTime()});
  }

  std::sort(entries.begin(), entries.end(),
            [](const FileEntry& a, const FileEntry& b) {
              return a.modified_time > b.modified_time;
            });

  ScanResult result;
  int count = std::min(static_cast<int>(entries.size()), kMaxRecentFiles);
  for (int i = 0; i < count; ++i) {
    result.paths.push_back(entries[i].path);

    base::DictValue d;
    d.Set("index", i);
    d.Set("name", entries[i].path.BaseName().AsUTF8Unsafe());

    // Try thumbnail first, fall back to file icon.
    gfx::ImageSkia thumb = GetFileThumbnail(entries[i].path, kThumbnailSize);
    if (!thumb.isNull()) {
      d.Set("iconUrl", ImageSkiaToDataUrl(thumb));
      d.Set("hasThumbnail", true);
    } else {
      gfx::ImageSkia icon = GetFileIcon(entries[i].path, kThumbnailSize);
      d.Set("iconUrl", ImageSkiaToDataUrl(icon));
      d.Set("hasThumbnail", false);
    }
    result.entries.push_back(std::move(d));
  }
  // Reverse: oldest first (top), newest last (closest to button).
  std::reverse(result.paths.begin(), result.paths.end());
  std::reverse(result.entries.begin(), result.entries.end());
  // Fix indices after reversal.
  for (int i = 0; i < static_cast<int>(result.entries.size()); ++i) {
    result.entries[i].Set("index", i);
  }
  return result;
}

base::FilePath GetPinnedTabsFilePath(Profile* profile) {
  return profile ? profile->GetPath().AppendASCII(kPinnedTabsFileName)
                 : base::FilePath();
}

PinnedTabsLoadResult ReadPinnedTabsOnThreadPool(base::FilePath file_path) {
  PinnedTabsLoadResult result;
  if (!base::PathExists(file_path)) {
    result.success = true;
    return result;
  }
  result.success = base::ReadFileToString(file_path, &result.contents);
  return result;
}

// Returns the snapshot taken when the user last switched away from the tab.
// Only stored data is read: subscribing to the ThumbnailImage would make
// Chromium force-render the hidden tab.
gfx::ImageSkia GetTabHoverPreview(TabStripModel* model, int index) {
  if (!model->ContainsIndex(index)) {
    return gfx::ImageSkia();
  }
  content::WebContents* contents = model->GetWebContentsAt(index);
  auto* const helper = ThumbnailTabHelper::From(model->GetTabAtIndex(index));
  if (!helper || contents->GetVisibility() == content::Visibility::VISIBLE) {
    return gfx::ImageSkia();
  }
  const ThumbnailImage::CompressedThumbnailData data =
      helper->thumbnail()->data();
  if (!data) {
    return gfx::ImageSkia();
  }
  // ponytail: synchronous decode of one small JPEG per hover; move it to the
  // thread pool if it ever shows up in traces.
  return gfx::ImageSkia::CreateFrom1xBitmap(gfx::JPEGCodec::Decode(data->data));
}

}  // namespace

// ---- DaoSidebarUIConfig ----

DaoSidebarUIConfig::DaoSidebarUIConfig()
    : WebUIConfig(content::kChromeUIScheme, "sidebar") {}

std::unique_ptr<content::WebUIController>
DaoSidebarUIConfig::CreateWebUIController(content::WebUI* web_ui,
                                          const GURL& url) {
  return std::make_unique<DaoSidebarUI>(web_ui);
}

// ---- DaoSidebarUIHandler ----

DaoSplitView* DaoSidebarUIHandler::GetSplitView() const {
  if (!browser_) {
    return nullptr;
  }
  BrowserView* bv = BrowserView::GetBrowserViewForBrowser(browser_);
  return bv ? bv->dao_split_view() : nullptr;
}

bool DaoSidebarUIHandler::IsInAnySplitGroup(
    content::WebContents* contents) const {
  DaoSplitView* split = GetSplitView();
  if (!split) {
    return false;
  }
  for (const auto& summary : split->GetSplitGroupSummaries()) {
    for (auto* wc : summary.contents) {
      if (wc == contents) {
        return true;
      }
    }
  }
  return false;
}

void DaoSidebarUIHandler::PlaceGroupAroundAnchor(
    const std::vector<content::WebContents*>& group_ordered,
    content::WebContents* anchor) {
  TabStripModel* model = browser_->tab_strip_model();

  size_t anchor_pos = 0;
  for (size_t i = 0; i < group_ordered.size(); i++) {
    if (group_ordered[i] == anchor) {
      anchor_pos = i;
      break;
    }
  }

  // Insert members before anchor in reverse so each lands just before it.
  for (int i = static_cast<int>(anchor_pos) - 1; i >= 0; i--) {
    int a = model->GetIndexOfWebContents(anchor);
    int cur = model->GetIndexOfWebContents(group_ordered[i]);
    if (cur == TabStripModel::kNoTab) {
      continue;
    }
    int target = (cur < a) ? a - 1 : a;
    if (cur != target) {
      model->MoveWebContentsAt(cur, target, false);
    }
  }

  // Insert members after anchor in order.
  for (size_t i = anchor_pos + 1; i < group_ordered.size(); i++) {
    int a = model->GetIndexOfWebContents(anchor);
    int offset = static_cast<int>(i - anchor_pos);
    int cur = model->GetIndexOfWebContents(group_ordered[i]);
    if (cur == TabStripModel::kNoTab) {
      continue;
    }
    int target = (cur < a) ? a + offset - 1 : a + offset;
    if (cur != target) {
      model->MoveWebContentsAt(cur, target, false);
    }
  }
}

DaoSidebarUIHandler::DaoSidebarUIHandler() {
  DaoUpdaterService::GetInstance()->AddObserver(this);
  mcp_service_subscription_ = DaoMcpService::Get()->AddObserver(
      base::BindRepeating(&DaoSidebarUIHandler::OnMcpServiceStatusChanged,
                          base::Unretained(this)));
}

DaoSidebarUIHandler::~DaoSidebarUIHandler() {
  if (browser_) DaoResourceUsageMonitor::Get()->RemoveObserver(this);
  DaoUpdaterService::GetInstance()->RemoveObserver(this);
  download_notifier_.reset();
  UnregisterPinnedItemsProfileHandler();
  if (browser_) {
    browser_->tab_strip_model()->RemoveObserver(this);
  }
}

void DaoSidebarUIHandler::SetBrowser(BrowserWindowInterface* browser) {
  const bool browser_changed = browser_ != browser;
  if (browser_changed) {
    ResetMediaSessionObservers();
    UnregisterPinnedItemsProfileHandler();
    weak_factory_.InvalidateWeakPtrs();
    batch_tab_close_observers_.clear();
    pinned_tab_model_.LoadFromJson(std::string());
    pinned_items_loaded_ = false;
    pinned_items_load_pending_ = false;
    pinned_items_auto_save_enabled_ = true;
    pinned_items_profile_refresh_pending_ = false;
    initial_pinned_reconciliation_pending_ = false;
    session_restore_completed_ = false;
    session_restored_subscription_ = {};
    reopening_pinned_item_ids_.clear();
    persisted_tab_identities_.clear();
    in_progress_download_ids_.clear();
    pending_download_animation_.reset();
    stale_tab_ids_.clear();
    saw_web_contents_replacement_ = false;
  }

  if (browser_) {
    DaoResourceUsageMonitor::Get()->RemoveObserver(this);
    browser_->tab_strip_model()->RemoveObserver(this);
  }
  download_notifier_.reset();
  browser_ = browser;
  if (browser_) {
    browser_->tab_strip_model()->AddObserver(this);
    DaoResourceUsageMonitor::Get()->AddObserver(this);
    if (browser_changed) {
      RegisterPinnedItemsProfileHandler();
    }
    // Split callback is wired lazily in HandleGetInitialState because
    // BrowserView may not be ready when SetBrowser is called.
    // Initialize download observer.
    auto* profile = browser_->GetProfile();
    if (profile) {
      session_restore_completed_ =
          profile->IsOffTheRecord() || profile->IsGuestSession() ||
          (!SessionRestore::IsRestoring(profile) &&
           SessionRestore::IsAnySessionRestored());
      session_restored_subscription_ =
          SessionRestore::RegisterOnSessionRestoredCallback(
              base::BindRepeating(&DaoSidebarUIHandler::OnSessionRestoreDone,
                                  weak_factory_.GetWeakPtr()));
      auto* download_manager = profile->GetDownloadManager();
      if (download_manager) {
        download_notifier_ =
            std::make_unique<download::AllDownloadItemNotifier>(
                download_manager, this);
      }
      // Open dao://welcome on first launch. If the browser was just
      // started with a single fresh NTP/welcome tab, replace that tab so the
      // user does not end up with both the startup tab and dao://welcome.
      if (!profile->GetPrefs()->GetBoolean(prefs::kDaoWelcomeShown)) {
        base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
            FROM_HERE,
            base::BindOnce(
                [](base::WeakPtr<DaoSidebarUIHandler> self) {
                  if (!self || !self->browser_) {
                    return;
                  }
                  Profile* profile = self->browser_->GetProfile();
                  if (profile && profile->GetPrefs()->GetBoolean(
                                     prefs::kDaoWelcomeShown)) {
                    return;
                  }
                  // Agent task windows belong to the task, not the user.
                  if (DaoAgentSpaceService::IsAgentSpaceBrowser(
                          self->browser_)) {
                    return;
                  }
                  TabStripModel* tab_strip = self->browser_->tab_strip_model();
                  WindowOpenDisposition disposition =
                      WindowOpenDisposition::NEW_FOREGROUND_TAB;
                  if (tab_strip && tab_strip->count() == 1) {
                    content::WebContents* active =
                        tab_strip->GetActiveWebContents();
                    if (active) {
                      const GURL& url = active->GetVisibleURL();
                      if (IsReplaceableFirstRunWelcomeURL(url)) {
                        disposition = WindowOpenDisposition::CURRENT_TAB;
                      }
                    }
                  }
                  NavigateParams params(self->browser_, GURL(kDaoWelcomeURL),
                                        ui::PAGE_TRANSITION_AUTO_TOPLEVEL);
                  params.disposition = disposition;
                  Navigate(&params);
                },
                weak_factory_.GetWeakPtr()));
      }
    }
  }
}

// static
void DaoSidebarUIHandler::NotifyFolderDataChanged(
    Profile* profile,
    const std::string& top_folder_id) {
  DaoFolderSettingsHandler::NotifyFolderDataChanged(profile);
  auto state_it = GetPinnedItemsProfileStates().find(profile);
  if (state_it == GetPinnedItemsProfileStates().end()) {
    return;
  }
  for (DaoSidebarUIHandler* handler : state_it->second.handlers) {
    if (handler->IsJavascriptAllowed()) {
      handler->FireWebUIListener("folderDataChanged",
                                 base::Value(top_folder_id));
    }
  }
}

// static
void DaoSidebarUIHandler::UpdateFolderTabIdsCache(Profile* profile,
                                                  const std::string& json) {
  if (!profile) {
    return;
  }
  auto ids = ExtractFolderTabIds(json);
  if (!ids) {
    return;
  }
  auto& cache = GetProfileFolderCache(profile);
  cache.json = json;
  cache.folder_tab_ids = std::move(*ids);
  ++cache.generation;
}

// static
std::optional<std::string> DaoSidebarUIHandler::ReadFolderData(Profile* profile) {
  if (profile->IsOffTheRecord()) {
    return GetPrivateFolderData(profile).json;
  }
  return ReadFolderFile(profile->GetPath().AppendASCII("dao_folders.json"));
}

// static
bool DaoSidebarUIHandler::UpdateFolderData(Profile* profile,
                                           const std::string& base_json,
                                           const std::string& json) {
  if (profile->IsOffTheRecord()) {
    auto& data = GetPrivateFolderData(profile);
    auto merged = MergeFolderData(base_json, json, data.json);
    if (!merged) {
      return false;
    }
    data.json = std::move(*merged);
    UpdateFolderTabIdsCache(profile, data.json);
    return true;
  }
  const base::FilePath path =
      profile->GetPath().AppendASCII("dao_folders.json");
  auto saved = UpdateFolderFileReturningJson(path, base_json, json);
  if (!saved) {
    return false;
  }
  UpdateFolderTabIdsCache(profile, *saved);
  return true;
}

// static
bool DaoSidebarUIHandler::MoveOpenTabToTopAndActivate(
    BrowserWindowInterface* target_browser,
    tabs::TabInterface* tab) {
  if (!target_browser || !tab || target_browser->IsDeleteScheduled()) {
    return false;
  }
  content::WebContents* contents = tab->GetContents();
  BrowserWindowInterface* source_browser = tab->GetBrowserWindowInterface();
  if (!contents || !source_browser || source_browser->IsDeleteScheduled() ||
      source_browser->GetProfile() != target_browser->GetProfile()) {
    return false;
  }
  TabStripModel* source_model = source_browser->GetTabStripModel();
  const int source_index = source_model->GetIndexOfTab(tab);
  if (source_index == TabStripModel::kNoTab) {
    return false;
  }

  const bool is_pinned = source_model->IsTabPinned(source_index);
  auto is_normal_user_window = [](BrowserWindowInterface* window) {
    return window->GetType() == BrowserWindowInterface::TYPE_NORMAL &&
           !DaoAgentSpaceService::IsAgentSpaceBrowser(window);
  };
  BrowserWindowInterface* active_browser = source_browser;
  if (source_browser != target_browser) {
    if (!is_normal_user_window(source_browser) ||
        !is_normal_user_window(target_browser)) {
      // Do not pull tabs out of popups, apps, or Agent Space windows.
      source_model->ActivateTabAt(source_index);
      if (source_browser->GetWindow()) {
        source_browser->GetWindow()->Activate();
      }
      contents->Focus();
      return true;
    }
    // Ensure the tab keeps its stable sidebar identity across window transfer.
    GetOrCreateSidebarTabId(contents);
    chrome::MoveTabsToExistingWindow(source_browser, target_browser,
                                     {source_index});
    // `source_browser` may be closed now if this was its last tab.
    active_browser = target_browser;
  }

  TabStripModel* active_model = active_browser->GetTabStripModel();
  const int current_index = active_model->GetIndexOfWebContents(contents);
  if (current_index == TabStripModel::kNoTab) {
    return false;
  }

  if (is_pinned || active_model->IsTabPinned(current_index)) {
    int pinned_index = current_index;
    if (is_pinned && !active_model->IsTabPinned(pinned_index)) {
      active_model->SetTabPinned(pinned_index, true);
      pinned_index = active_model->GetIndexOfWebContents(contents);
    }
    if (pinned_index != TabStripModel::kNoTab) {
      active_model->ActivateTabAt(pinned_index);
    }
    if (active_browser->GetWindow()) {
      active_browser->GetWindow()->Activate();
    }
    contents->Focus();
    return true;
  }

  Profile* profile = active_browser->GetProfile();
  const std::string primary_tab_id = GetOrCreateSidebarTabId(contents);
  const bool in_folder = IsTabInCachedFolder(profile, primary_tab_id);

  std::vector<content::WebContents*> tabs_to_move;
  if (in_folder) {
    tabs_to_move.push_back(contents);
  } else {
    // Keep loose split-group siblings together in their existing order.
    BrowserView* browser_view =
        BrowserView::GetBrowserViewForBrowser(active_browser);
    DaoSplitView* split =
        browser_view ? browser_view->dao_split_view() : nullptr;
    if (split) {
      for (const auto& summary : split->GetSplitGroupSummaries()) {
        if (std::ranges::find(summary.contents, contents) ==
            summary.contents.end()) {
          continue;
        }
        std::vector<std::pair<int, content::WebContents*>> indexed;
        for (content::WebContents* member : summary.contents) {
          const int member_index = active_model->GetIndexOfWebContents(member);
          if (member_index != TabStripModel::kNoTab &&
              !active_model->IsTabPinned(member_index) &&
              !IsTabInCachedFolder(profile, GetOrCreateSidebarTabId(member))) {
            indexed.emplace_back(member_index, member);
          }
        }
        std::sort(indexed.begin(), indexed.end());
        for (const auto& [idx, member] : indexed) {
          tabs_to_move.push_back(member);
        }
        break;
      }
    }
    if (tabs_to_move.empty()) {
      tabs_to_move.push_back(contents);
    }

    int first_unpinned = 0;
    while (first_unpinned < active_model->count() &&
           active_model->IsTabPinned(first_unpinned)) {
      ++first_unpinned;
    }
    for (size_t i = 0; i < tabs_to_move.size(); ++i) {
      const int from_index =
          active_model->GetIndexOfWebContents(tabs_to_move[i]);
      const int to_index = first_unpinned + static_cast<int>(i);
      if (from_index != TabStripModel::kNoTab && from_index != to_index) {
        active_model->MoveWebContentsAt(from_index, to_index, false);
      }
    }
  }

  base::ListValue moved_ids;
  base::ListValue tabs_payload;
  for (content::WebContents* member : tabs_to_move) {
    const std::string member_id = GetOrCreateSidebarTabId(member);
    moved_ids.Append(member_id);
    tabs_payload.Append(
        base::DictValue()
            .Set("tabId", member_id)
            .Set("url", member->GetVisibleURL().spec())
            .Set("title", base::UTF16ToUTF8(member->GetTitle())));
  }

  const int target_active_index = active_model->GetIndexOfWebContents(contents);
  const bool will_change_active =
      target_active_index != TabStripModel::kNoTab &&
      active_model->active_index() != target_active_index;
  if (auto state_it = GetPinnedItemsProfileStates().find(profile);
      state_it != GetPinnedItemsProfileStates().end()) {
    for (DaoSidebarUIHandler* handler : state_it->second.handlers) {
      if (handler->browser_ == active_browser &&
          handler->IsJavascriptAllowed()) {
        handler->FireWebUIListener("tabMovedToTop", moved_ids,
                                   base::Value(primary_tab_id));
        if (will_change_active) {
          handler->pending_scroll_target_tab_id_ = primary_tab_id;
        }
      }
    }
  }

  if (target_active_index != TabStripModel::kNoTab) {
    active_model->ActivateTabAt(target_active_index);
  }

  if (profile->IsOffTheRecord()) {
    auto& data = GetPrivateFolderData(profile);
    auto result =
        MoveTabsToTopInFolderData(data.json, tabs_payload, primary_tab_id);
    if (result && result->changed) {
      data.json = std::move(result->json);
      UpdateFolderTabIdsCache(profile, data.json);
      NotifyFolderDataChanged(profile);
    }
  } else {
    if (auto optimistic = MoveTabsToTopInFolderData(
            GetProfileFolderCache(profile).json, tabs_payload, primary_tab_id);
        optimistic && optimistic->changed) {
      UpdateFolderTabIdsCache(profile, optimistic->json);
    }
    const uint64_t move_generation = GetProfileFolderCache(profile).generation;
    const base::FilePath path =
        profile->GetPath().AppendASCII("dao_folders.json");
    GetFolderFileTaskRunner()->PostTaskAndReplyWithResult(
        FROM_HERE,
        base::BindOnce(&MoveTabsToTopInFolderFile, path,
                       std::move(tabs_payload), primary_tab_id),
        base::BindOnce(
            [](base::WeakPtr<Profile> weak_profile, uint64_t move_generation,
               std::optional<MoveTabsToTopResult> result) {
              if (!weak_profile || !result || !result->changed) {
                return;
              }
              if (GetProfileFolderCache(weak_profile.get()).generation ==
                  move_generation) {
                UpdateFolderTabIdsCache(weak_profile.get(), result->json);
              }
              NotifyFolderDataChanged(weak_profile.get());
            },
            profile->GetWeakPtr(), move_generation));
  }

  if (active_browser->GetWindow()) {
    active_browser->GetWindow()->Activate();
  }
  contents->Focus();
  return true;
}

void DaoSidebarUIHandler::LoadFoldersForTesting(const std::string& callback_id) {
  base::ListValue args;
  args.Append(callback_id);
  HandleLoadFolders(args);
}

void DaoSidebarUIHandler::SaveFoldersForTesting(const std::string& json,
                                                const std::string& base_json) {
  base::ListValue args;
  args.Append(json);
  args.Append(base_json);
  HandleSaveFolders(args);
}

// static
void DaoSidebarUIHandler::WaitForFolderFileTasksForTesting() {
  base::RunLoop run_loop;
  GetFolderFileTaskRunner()->PostTaskAndReply(FROM_HERE, base::DoNothing(),
                                              run_loop.QuitClosure());
  run_loop.Run();
}

base::ListValue DaoSidebarUIHandler::GetPinnedItemsForTesting() {
  return BuildPinnedItems();
}

base::DictValue DaoSidebarUIHandler::GetSidebarStateForTesting() {
  return BuildSidebarState();
}

base::DictValue DaoSidebarUIHandler::GetTabUpdateForTesting(int index) {
  return BuildTabUpdate(index);
}

base::DictValue DaoSidebarUIHandler::GetUpdateStateForTesting() {
  return BuildUpdateState();
}

void DaoSidebarUIHandler::PinTabForTesting(int index,
                                           int pinned_target_index) {
  PinTabAtIndex(index, pinned_target_index);
}

void DaoSidebarUIHandler::UnpinPinnedItemForTesting(const std::string& id,
                                                    int target_index) {
  UnpinPinnedItemById(id, target_index);
}

void DaoSidebarUIHandler::ActivateOrOpenPinnedItemForTesting(
    const std::string& id) {
  ActivateOrOpenPinnedItem(id);
}

void DaoSidebarUIHandler::ClosePinnedItemTabForTesting(const std::string& id) {
  ClosePinnedItemTab(id);
}

bool DaoSidebarUIHandler::LoadPinnedItemsForTesting(const std::string& json) {
  initial_pinned_reconciliation_pending_ = true;
  pinned_items_loaded_ = true;
  if (!pinned_tab_model_.LoadFromJson(json)) {
    return false;
  }
  PublishPinnedItemsToProfileHandlers();
  return true;
}

void DaoSidebarUIHandler::SetSessionRestoreCompletedForTesting(
    bool completed) {
  session_restore_completed_ = completed;
}

void DaoSidebarUIHandler::SetStaleTabIdsForTesting(
    std::set<std::string> tab_ids) {
  stale_tab_ids_ = std::move(tab_ids);
}

int DaoSidebarUIHandler::CloseTabsByIdForTesting(
    const base::ListValue& tab_ids) {
  return CloseTabsById(tab_ids);
}

views::Widget* DaoSidebarUIHandler::ShowDeleteFolderDialogForTesting(
    const std::string& folder_id) {
  return ShowDeleteFolderDialog(folder_id);
}

int DaoSidebarUIHandler::CloseDuplicateTabsForTesting() {
  return CloseDuplicateTabs();
}

void DaoSidebarUIHandler::RegisterMessages() {
  web_ui()->RegisterMessageCallback(
      "classifyTabs", base::BindRepeating(
          &DaoSidebarUIHandler::HandleClassifyTabs, base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "saveClassifiedFolders", base::BindRepeating(
          &DaoSidebarUIHandler::HandleSaveClassifiedFolders,
          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "showClassificationToast", base::BindRepeating(
          &DaoSidebarUIHandler::HandleShowClassificationToast,
          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "getInitialState",
      base::BindRepeating(&DaoSidebarUIHandler::HandleGetInitialState,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "activateTab",
      base::BindRepeating(&DaoSidebarUIHandler::HandleActivateTab,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "closeTab", base::BindRepeating(&DaoSidebarUIHandler::HandleCloseTab,
                                      base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "closeTabsById",
      base::BindRepeating(&DaoSidebarUIHandler::HandleCloseTabsById,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "toggleMute", base::BindRepeating(&DaoSidebarUIHandler::HandleToggleMute,
                                        base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "moveTab", base::BindRepeating(&DaoSidebarUIHandler::HandleMoveTab,
                                     base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "showCommandBarForNewTab",
      base::BindRepeating(&DaoSidebarUIHandler::HandleShowCommandBarForNewTab,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "handleFileDrop",
      base::BindRepeating(&DaoSidebarUIHandler::HandleFileDrop,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "setDropInsertIndex",
      base::BindRepeating(&DaoSidebarUIHandler::HandleSetDropInsertIndex,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "requestDownloadState",
      base::BindRepeating(&DaoSidebarUIHandler::HandleRequestDownloadState,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "requestUpdateState",
      base::BindRepeating(&DaoSidebarUIHandler::HandleRequestUpdateState,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "applyReadyUpdate",
      base::BindRepeating(&DaoSidebarUIHandler::HandleApplyReadyUpdate,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "openDownloadsFolder",
      base::BindRepeating(&DaoSidebarUIHandler::HandleOpenDownloadsFolder,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "showDownloadStartedAnimation",
      base::BindRepeating(
          &DaoSidebarUIHandler::HandleShowDownloadStartedAnimation,
          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "openRecentFile",
      base::BindRepeating(&DaoSidebarUIHandler::HandleOpenRecentFile,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "openDownload",
      base::BindRepeating(&DaoSidebarUIHandler::HandleOpenDownload,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "cancelDownload",
      base::BindRepeating(&DaoSidebarUIHandler::HandleCancelDownload,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "startFileDrag",
      base::BindRepeating(&DaoSidebarUIHandler::HandleStartFileDrag,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "startDownloadDrag",
      base::BindRepeating(&DaoSidebarUIHandler::HandleStartDownloadDrag,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "tabDragActive",
      base::BindRepeating(&DaoSidebarUIHandler::HandleTabDragActive,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "moveTabCrossWindow",
      base::BindRepeating(&DaoSidebarUIHandler::HandleMoveTabCrossWindow,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "detachTabToNewWindow",
      base::BindRepeating(&DaoSidebarUIHandler::HandleDetachTabToNewWindow,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "loadFolders",
      base::BindRepeating(&DaoSidebarUIHandler::HandleLoadFolders,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "saveFolders",
      base::BindRepeating(&DaoSidebarUIHandler::HandleSaveFolders,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "setStaleTabIds",
      base::BindRepeating(&DaoSidebarUIHandler::HandleSetStaleTabIds,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "showTabContextMenu",
      base::BindRepeating(&DaoSidebarUIHandler::HandleShowTabContextMenu,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "pinTab", base::BindRepeating(&DaoSidebarUIHandler::HandlePinTab,
                                    base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "unpinPinnedItem",
      base::BindRepeating(&DaoSidebarUIHandler::HandleUnpinPinnedItem,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "activateOrOpenPinnedItem",
      base::BindRepeating(&DaoSidebarUIHandler::HandleActivateOrOpenPinnedItem,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "closePinnedItemTab",
      base::BindRepeating(&DaoSidebarUIHandler::HandleClosePinnedItemTab,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "movePinnedItem",
      base::BindRepeating(&DaoSidebarUIHandler::HandleMovePinnedItem,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "showPinnedItemContextMenu",
      base::BindRepeating(&DaoSidebarUIHandler::HandleShowPinnedItemContextMenu,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "showFolderContextMenu",
      base::BindRepeating(&DaoSidebarUIHandler::HandleShowFolderContextMenu,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "showDeleteFolderDialog",
      base::BindRepeating(&DaoSidebarUIHandler::HandleShowDeleteFolderDialog,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "showTabTooltip",
      base::BindRepeating(&DaoSidebarUIHandler::HandleShowTabTooltip,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "showTabPreview",
      base::BindRepeating(&DaoSidebarUIHandler::HandleShowTabPreview,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "showDownloadTooltip",
      base::BindRepeating(&DaoSidebarUIHandler::HandleShowDownloadTooltip,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "hideTabTooltip",
      base::BindRepeating(&DaoSidebarUIHandler::HandleHideTabTooltip,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "mediaPlayPause",
      base::BindRepeating(&DaoSidebarUIHandler::HandleMediaPlayPause,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "mediaPrevious",
      base::BindRepeating(&DaoSidebarUIHandler::HandleMediaPrevious,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "mediaNext", base::BindRepeating(&DaoSidebarUIHandler::HandleMediaNext,
                                       base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "mediaDismiss",
      base::BindRepeating(&DaoSidebarUIHandler::HandleMediaDismiss,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "mediaPictureInPicture",
      base::BindRepeating(
          &DaoSidebarUIHandler::HandleMediaPictureInPicture,
          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "mediaActivateTab",
      base::BindRepeating(&DaoSidebarUIHandler::HandleMediaActivateTab,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "showSidebarContextMenu",
      base::BindRepeating(&DaoSidebarUIHandler::HandleShowSidebarContextMenu,
                          base::Unretained(this)));
}

void DaoSidebarUIHandler::OnJavascriptAllowed() {
  if (browser_) {
    PushFullState();
  }
  PushUpdateState();
  RefreshResourceReminder();
}

void DaoSidebarUIHandler::OnJavascriptDisallowed() {
  ResetMediaSessionObservers();
  classification_in_progress_ = false;
  ++classification_generation_;
  classification_tab_urls_.clear();
  pending_download_animation_.reset();
}

namespace {
const char* ResourceAlertName(content::WebContents* contents) {
  if (!contents) return "";
  switch (DaoResourceUsageMonitor::Get()->GetAlerts(contents)) {
    case 1: return "cpu";
    case 2: return "memory";
    case 3: return "both";
    default: return "";
  }
}
}  // namespace

void DaoSidebarUIHandler::OnResourceUsageChanged(content::WebContents* contents) {
  if (!browser_) return;
  if (IsJavascriptAllowed()) PushFullState();
  RefreshResourceReminder();
}

bool DaoSidebarUIHandler::IsResourceAlertMediaPlaying(
    content::WebContents* contents) const {
  const auto media = media_tabs_.find(GetSidebarTabId(contents));
  if (media == media_tabs_.end())
    return false;
  const auto& state = media->second;
  return (state.playback_observer &&
          state.playback_observer->HasPlayingPlayers()) ||
         (!state.ended &&
          state.muted_playback.value_or(
              state.info ? state.info->playback_state
                         : media_session::mojom::MediaPlaybackState::kPaused) ==
              media_session::mojom::MediaPlaybackState::kPlaying);
}

void DaoSidebarUIHandler::RefreshResourceReminder() {
  if (!browser_)
    return;
  auto* view = BrowserView::GetBrowserViewForBrowser(browser_);
  if (!view || !view->dao_toast())
    return;
  auto* toast = view->dao_toast();
  auto* monitor = DaoResourceUsageMonitor::Get();
  auto tabs = monitor->GetReminderTabs(browser_);
  if (tabs.empty()) {
    toast->ClearPersistentToast();
    return;
  }
  const bool single = tabs.size() == 1;
  const int flags = monitor->GetAlerts(tabs.front());
  const int message = flags == 1   ? IDS_DAO_RESOURCE_CPU_REMINDER
                      : flags == 2 ? IDS_DAO_RESOURCE_MEMORY_REMINDER
                                   : IDS_DAO_RESOURCE_BOTH_REMINDER;
  auto profile = browser_->GetProfile()->GetWeakPtr();
  toast->SetPersistentToast(
      single ? l10n_util::GetStringFUTF16(
                   message, tabs.front()->GetTitle().substr(0, 100))
             : l10n_util::GetStringFUTF16(IDS_DAO_RESOURCE_SUMMARY,
                                          base::NumberToString16(tabs.size())),
      l10n_util::GetStringUTF16(single ? IDS_DAO_RESOURCE_VIEW_TAB
                                       : IDS_DAO_RESOURCE_VIEW_USAGE),
      base::BindRepeating(
          [](base::WeakPtr<Profile> profile) {
            if (profile)
              DaoResourceUsageMonitor::Get()->InspectReminder(profile.get());
          },
          profile),
      base::BindRepeating(
          [](base::WeakPtr<Profile> profile) {
            if (profile)
              DaoResourceUsageMonitor::Get()->DismissReminder(profile.get());
          },
          profile));
}

void DaoSidebarUIHandler::OnDaoUpdateStatusChanged(const DaoUpdateStatus&) {
  PushUpdateState();
}

void DaoSidebarUIHandler::OnMcpServiceStatusChanged(
    const DaoMcpServiceStatus&) {
  if (browser_ && IsJavascriptAllowed()) {
    PushFullState();
  }
}

void DaoSidebarUIHandler::OnTabStripModelChanged(
    TabStripModel* tab_strip_model,
    const TabStripModelChange& change,
    const TabStripSelectionChange& selection) {
  RefreshResourceReminder();
  bool pinned_state_changed = false;
  std::string stale_tab_selected_after_close;
  if (change.type() == TabStripModelChange::kReplaced) {
    const TabStripModelChange::Replace* replaced = change.GetReplace();
    if (replaced) {
      CopySidebarTabId(replaced->old_contents, replaced->new_contents);
      PersistBackingIdentity(replaced->new_contents);
      saw_web_contents_replacement_ = true;
    }
  } else if (change.type() == TabStripModelChange::kRemoved &&
             browser_ && !browser_->capabilities()->IsAttemptingToCloseBrowser()) {
    const TabStripModelChange::Remove* removed = change.GetRemove();
    if (removed) {
      for (const TabStripModelChange::RemovedTab& removed_tab :
           removed->contents) {
        if (!removed_tab.contents) {
          continue;
        }
        // Moving WebContents can destroy its TabModel without closing the page.
        const bool tab_closed =
            TabRemoveReasonUtils::WillDeleteWebContents(
                removed_tab.remove_reason);
        if (removed_tab.contents == selection.old_contents &&
            tab_closed &&
            selection.new_contents &&
            !stale_tab_ids_.contains(
                GetSidebarTabId(selection.old_contents)) &&
            stale_tab_ids_.contains(
                GetSidebarTabId(selection.new_contents))) {
          stale_tab_selected_after_close =
              GetSidebarTabId(selection.new_contents);
        }
        if (IsJavascriptAllowed() && tab_closed) {
          base::ListValue closed_ids;
          closed_ids.Append(GetSidebarTabId(removed_tab.contents));
          FireWebUIListener("folderTabsClosed", closed_ids);
        }
        DaoPinnedTabItem* item = pinned_tab_model_.FindByBackingTabId(
            GetSidebarTabId(removed_tab.contents));
        if (!item) {
          continue;
        }
        const DaoPinnedTabState state =
            tab_closed
                ? DaoPinnedTabState::kDormant
                : DaoPinnedTabState::kReconciling;
        pinned_state_changed |= pinned_tab_model_.SetState(item->id, state);
      }
    }
  }
  if (pinned_state_changed && pinned_items_auto_save_enabled_) {
    SavePinnedItems();
  }

  if (!stale_tab_selected_after_close.empty()) {
    PushMediaPlaybackState();
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE,
        base::BindOnce(&DaoSidebarUIHandler::SelectNonStaleTab,
                       weak_factory_.GetWeakPtr(),
                       std::move(stale_tab_selected_after_close)));
    return;
  }

  if (!IsJavascriptAllowed()) {
    return;
  }

  // Structural changes (insert, remove, move, replace) need a full refresh
  // because tab indices shift.
  if (change.type() != TabStripModelChange::kSelectionOnly) {
    pending_scroll_target_tab_id_ =
        GetInsertedActiveTabIdForScroll(change, selection);
    PushFullState();
    return;
  }

  // Selection-only change: push full state because split group membership
  // depends on which tab is active (IsSplitActive / GetSplitContents).
  if (selection.active_tab_changed()) {
    PushFullState();
  }
}

void DaoSidebarUIHandler::SelectNonStaleTab(
    std::string expected_stale_tab_id) {
  if (!browser_ || browser_->capabilities()->IsAttemptingToCloseBrowser()) {
    return;
  }

  TabStripModel* model = browser_->tab_strip_model();
  const int active_index = model->active_index();
  content::WebContents* active = model->GetActiveWebContents();
  if (!active || GetSidebarTabId(active) != expected_stale_tab_id) {
    return;
  }

  for (int distance = 1; distance < model->count(); ++distance) {
    for (const int index : {active_index + distance,
                            active_index - distance}) {
      if (index >= 0 && index < model->count() &&
          !stale_tab_ids_.contains(
              GetSidebarTabId(model->GetWebContentsAt(index)))) {
        model->ActivateTabAt(index);
        return;
      }
    }
  }

  if (IsJavascriptAllowed()) {
    PushFullState();
  }
}

void DaoSidebarUIHandler::OnTabChangedAt(tabs::TabInterface* tab,
                                         TabChangeType change_type) {
  RefreshResourceReminder();
  if (!IsJavascriptAllowed() || !browser_) {
    return;
  }
  PushTabUpdate(browser_->tab_strip_model()->GetIndexOfTab(tab));
}

void DaoSidebarUIHandler::OnTabPinnedStateChanged(tabs::TabInterface* tab,
                                                  int index) {
  if (!IsJavascriptAllowed()) {
    return;
  }
  PushFullState();
}

void DaoSidebarUIHandler::OnSplitStateChanged() {
  RefreshResourceReminder();
  ConsolidateSplitGroupTabs();
  PushFullState();
}

void DaoSidebarUIHandler::ConsolidateSplitGroupTabs() {
  DaoSplitView* split = GetSplitView();
  if (!split) {
    return;
  }

  TabStripModel* model = browser_->tab_strip_model();
  const auto summaries = split->GetSplitGroupSummaries();
  for (const auto& summary : summaries) {
    // Sort group members by current model index to get canonical order.
    std::vector<std::pair<int, content::WebContents*>> indexed;
    for (auto* wc : summary.contents) {
      int idx = model->GetIndexOfWebContents(wc);
      if (idx != TabStripModel::kNoTab) {
        indexed.emplace_back(idx, wc);
      }
    }
    std::sort(indexed.begin(), indexed.end());
    if (indexed.size() <= 1) {
      continue;
    }

    // Skip if already contiguous.
    bool contiguous = true;
    for (size_t i = 1; i < indexed.size(); i++) {
      if (indexed[i].first != indexed[i - 1].first + 1) {
        contiguous = false;
        break;
      }
    }
    if (contiguous) {
      continue;
    }

    // Use lowest-index member as anchor and consolidate around it.
    std::vector<content::WebContents*> ordered;
    ordered.reserve(indexed.size());
    for (auto& [idx, wc] : indexed) {
      ordered.push_back(wc);
    }
    PlaceGroupAroundAnchor(ordered, ordered.front());
  }
}

void DaoSidebarUIHandler::PushFullState() {
  if (!browser_) {
    return;
  }

  if (!pinned_items_loaded_) {
    LoadPinnedItemsThenPushFullState();
    return;
  }

  base::DictValue state = BuildSidebarState();
  FireWebUIListener("sidebarStateChanged", state);
  pending_scroll_target_tab_id_.clear();
  PushMediaPlaybackState();
}

base::DictValue DaoSidebarUIHandler::BuildSidebarState() {
  base::DictValue state;
  if (!browser_) {
    return state;
  }

  TabStripModel* model = browser_->tab_strip_model();
  base::ListValue pinned_tabs;
  base::ListValue unpinned_tabs;

  std::set<content::WebContents*> split_contents;
  DaoSplitView* split = GetSplitView();
  if (split) {
    for (const auto& summary : split->GetSplitGroupSummaries()) {
      split_contents.insert(summary.contents.begin(), summary.contents.end());
    }
  }

  for (int i = 0; i < model->count(); ++i) {
    content::WebContents* contents = model->GetWebContentsAt(i);
    if (!contents) {
      continue;
    }

    base::DictValue tab;
    const std::string tab_id = GetSidebarTabId(contents);
    // Folder references need ordinary tab identities in the session log too.
    PersistBackingIdentity(contents);
    tab.Set("tabId", tab_id);
    tab.Set("isSessionRestored", IsSidebarTabSessionRestored(contents));
    tab.Set("index", i);
    tab.Set("title", base::UTF16ToUTF8(contents->GetTitle()));
    tab.Set("url", contents->GetVisibleURL().spec());
    tab.Set("lastActiveTimeMs", GetLastActiveTimeMs(contents));
    const auto& favicon = GetSidebarFavicon(contents);
    tab.Set("faviconUrl", favicon.url);
    tab.Set("isFaviconLight", favicon.is_light);
    tab.Set("isActive", i == model->active_index());
    tab.Set("isPinned", model->IsTabPinned(i));
    tab.Set("isAudible", IsTabAudible(contents));
    tab.Set("isMuted", contents->IsAudioMuted());
    tab.Set("resourceAlert", ResourceAlertName(contents));
    tab.Set("isAgentLocked", DaoAgentLockTabHelper::IsLocked(contents));
    tab.Set("isMcpControlled",
            DaoMcpService::Get()->IsTargetControlled(contents));
    tab.Set("isInSplit", split_contents.count(contents) > 0);

    if (model->IsTabPinned(i)) {
      pinned_tabs.Append(std::move(tab));
    } else {
      unpinned_tabs.Append(std::move(tab));
    }
  }

  state.Set("pinnedTabs", std::move(pinned_tabs));
  state.Set("pinnedItems", BuildPinnedItems());
  state.Set("unpinnedTabs", std::move(unpinned_tabs));
  state.Set("activeIndex", model->active_index());
  state.Set("sessionId", static_cast<int>(browser_->GetSessionID().id()));
  if (!pending_scroll_target_tab_id_.empty()) {
    state.Set("scrollTargetTabId", pending_scroll_target_tab_id_);
  }
  return state;
}

base::ListValue DaoSidebarUIHandler::BuildPinnedItems() {
  base::ListValue pinned_items;
  if (!browser_) {
    return pinned_items;
  }

  const bool restore_complete = IsPinnedSessionRestoreComplete();
  if (ReconcilePinnedItems(restore_complete) &&
      pinned_items_auto_save_enabled_) {
    SavePinnedItems();
  }

  for (const DaoPinnedTabItem& item : pinned_tab_model_.items()) {
    const auto [open_browser, open_tab_index] =
        FindOpenPinnedTabForItem(item);
    TabStripModel* open_model =
        open_browser ? open_browser->tab_strip_model() : nullptr;
    content::WebContents* contents =
        open_model ? open_model->GetWebContentsAt(open_tab_index) : nullptr;

    base::DictValue dict;
    dict.Set("id", item.id);
    dict.Set("title", item.title);
    dict.Set("url", item.url);
    dict.Set("faviconUrl", item.favicon_url);
    dict.Set("state", DaoPinnedTabStateToString(item.state));
    dict.Set("isOpen", open_browser != nullptr);
    dict.Set("openTabIndex",
             open_browser == browser_ ? open_tab_index : -1);
    dict.Set("openTabId", contents ? GetSidebarTabId(contents) : std::string());
    dict.Set("isActive",
             open_model && open_tab_index == open_model->active_index());
    dict.Set("isFaviconLight", contents && GetSidebarFavicon(contents).is_light);
    dict.Set("resourceAlert", ResourceAlertName(contents));
    pinned_items.Append(std::move(dict));
  }

  return pinned_items;
}

bool DaoSidebarUIHandler::ReconcilePinnedItems(bool restore_complete) {
  if (!browser_) {
    return false;
  }

  struct RuntimePinnedTab {
    int index;
    raw_ptr<content::WebContents> contents;
    std::string identity;
  };

  std::vector<RuntimePinnedTab> runtime_tabs;
  auto append_runtime_tabs =
      [&runtime_tabs](BrowserWindowInterface* candidate_browser) {
        if (!candidate_browser) {
          return;
        }
        TabStripModel* candidate_model =
            candidate_browser->tab_strip_model();
        for (int i = 0; i < candidate_model->count(); ++i) {
          if (!candidate_model->IsTabPinned(i)) {
            continue;
          }
          content::WebContents* contents =
              candidate_model->GetWebContentsAt(i);
          if (contents) {
            runtime_tabs.push_back(
                {i, contents, GetSidebarTabId(contents)});
          }
        }
      };
  append_runtime_tabs(browser_);
  if (ProfileBrowserCollection* collection =
          ProfileBrowserCollection::GetForProfile(browser_->GetProfile())) {
    collection->ForEach(
        [this, &append_runtime_tabs](BrowserWindowInterface* browser_window) {
          BrowserWindowInterface* candidate = browser_window;
          if (candidate != browser_) {
            append_runtime_tabs(candidate);
          }
          return true;
        });
  }

  TabStripModel* model = browser_->tab_strip_model();
  bool changed = false;
  std::set<std::string> claimed_identities;
  std::set<std::string> ambiguous_identities;
  std::vector<std::string> item_ids;
  item_ids.reserve(pinned_tab_model_.items().size());
  for (const DaoPinnedTabItem& item : pinned_tab_model_.items()) {
    item_ids.push_back(item.id);
  }

  for (const std::string& item_id : item_ids) {
    DaoPinnedTabItem* item = pinned_tab_model_.FindById(item_id);
    if (!item) {
      continue;
    }

    RuntimePinnedTab* match = nullptr;
    bool identity_conflict = false;
    bool legacy_binding_migrated = false;
    if (!item->backing_tab_id.empty()) {
      std::vector<RuntimePinnedTab*> candidates;
      for (RuntimePinnedTab& tab : runtime_tabs) {
        if (tab.identity == item->backing_tab_id) {
          candidates.push_back(&tab);
        }
      }
      if (candidates.size() == 1u) {
        match = candidates.front();
      } else if (candidates.size() > 1u) {
        identity_conflict = true;
        for (RuntimePinnedTab* candidate : candidates) {
          ambiguous_identities.insert(candidate->identity);
        }
      }
    } else {
      std::vector<RuntimePinnedTab*> candidates;
      for (RuntimePinnedTab& tab : runtime_tabs) {
        if (!claimed_identities.contains(tab.identity) &&
            tab.contents->GetVisibleURL().spec() == item->url) {
          candidates.push_back(&tab);
        }
      }
      if (candidates.size() == 1u) {
        match = candidates.front();
        changed |= pinned_tab_model_.Bind(item->id, match->identity);
        legacy_binding_migrated = true;
        PersistBackingIdentity(match->contents);
      } else if (candidates.size() > 1u) {
        identity_conflict = true;
        for (RuntimePinnedTab* candidate : candidates) {
          ambiguous_identities.insert(candidate->identity);
        }
      }
    }

    if (match) {
      claimed_identities.insert(match->identity);
      PersistBackingIdentity(match->contents);
      const std::string title =
          base::UTF16ToUTF8(match->contents->GetTitle());
      const std::string url = match->contents->GetVisibleURL().spec();
      const std::string& favicon_url = GetSidebarFavicon(match->contents).url;
      if (item->title != title || item->url != url ||
          item->favicon_url != favicon_url ||
          item->state != DaoPinnedTabState::kOpen) {
        pinned_tab_model_.AddOrUpdate(title, url, favicon_url,
                                      match->identity);
        changed = true;
      }
      if (legacy_binding_migrated) {
        RecordPinnedActivationResult(
            *item, DaoPinnedTabState::kReconciling, "legacy_exact_url",
            model->count(), "legacy_binding_migrated");
      }
      continue;
    }

    DaoPinnedTabState next_state = DaoPinnedTabState::kReconciling;
    if (identity_conflict) {
      next_state = DaoPinnedTabState::kReconciling;
    } else if (item->state == DaoPinnedTabState::kDormant) {
      next_state = DaoPinnedTabState::kDormant;
    } else if (initial_pinned_reconciliation_pending_ && restore_complete) {
      next_state = DaoPinnedTabState::kDormant;
    }
    changed |= pinned_tab_model_.SetState(item->id, next_state);
  }

  for (const RuntimePinnedTab& tab : runtime_tabs) {
    if (claimed_identities.contains(tab.identity) ||
        ambiguous_identities.contains(tab.identity)) {
      continue;
    }
    pinned_tab_model_.AddOrUpdate(
        base::UTF16ToUTF8(tab.contents->GetTitle()),
        tab.contents->GetVisibleURL().spec(), GetSidebarFavicon(tab.contents).url,
        tab.identity);
    claimed_identities.insert(tab.identity);
    PersistBackingIdentity(tab.contents);
    changed = true;
  }

  if (restore_complete) {
    initial_pinned_reconciliation_pending_ = false;
  }
  return changed;
}

std::pair<BrowserWindowInterface*, int>
DaoSidebarUIHandler::FindOpenPinnedTabForItem(
    const DaoPinnedTabItem& item) const {
  if (!browser_ || item.backing_tab_id.empty()) {
    return {nullptr, -1};
  }

  auto find_in_browser = [&item](BrowserWindowInterface* candidate_browser) {
    if (!candidate_browser) {
      return -1;
    }
    TabStripModel* candidate_model = candidate_browser->tab_strip_model();
    for (int i = 0; i < candidate_model->count(); ++i) {
      if (!candidate_model->IsTabPinned(i)) {
        continue;
      }
      content::WebContents* contents = candidate_model->GetWebContentsAt(i);
      if (contents && GetSidebarTabId(contents) == item.backing_tab_id) {
        return i;
      }
    }
    return -1;
  };

  int index = find_in_browser(browser_);
  if (index >= 0) {
    return {browser_, index};
  }

  BrowserWindowInterface* found_browser = nullptr;
  int found_index = -1;
  if (ProfileBrowserCollection* collection =
          ProfileBrowserCollection::GetForProfile(browser_->GetProfile())) {
    collection->ForEach([this, &find_in_browser, &found_browser,
                         &found_index](BrowserWindowInterface* browser_window) {
      BrowserWindowInterface* candidate = browser_window;
      if (candidate == browser_) {
        return true;
      }
      const int candidate_index = find_in_browser(candidate);
      if (candidate_index >= 0) {
        found_browser = candidate;
        found_index = candidate_index;
        return false;
      }
      return true;
    });
  }
  return {found_browser, found_index};
}

void DaoSidebarUIHandler::RegisterPinnedItemsProfileHandler() {
  Profile* profile = browser_ ? browser_->GetProfile() : nullptr;
  if (!profile) {
    return;
  }

  PinnedItemsProfileState& state = GetPinnedItemsProfileStates()[profile];
  state.handlers.insert(this);
  AdoptPinnedItemsFromProfileState();
}

void DaoSidebarUIHandler::UnregisterPinnedItemsProfileHandler() {
  Profile* profile = browser_ ? browser_->GetProfile() : nullptr;
  if (!profile) {
    return;
  }

  auto& states = GetPinnedItemsProfileStates();
  auto state_it = states.find(profile);
  if (state_it == states.end()) {
    return;
  }
  state_it->second.handlers.erase(this);
  if (state_it->second.handlers.empty()) {
    states.erase(state_it);
  }
}

bool DaoSidebarUIHandler::AdoptPinnedItemsFromProfileState() {
  Profile* profile = browser_ ? browser_->GetProfile() : nullptr;
  if (!profile) {
    return false;
  }

  auto& states = GetPinnedItemsProfileStates();
  auto state_it = states.find(profile);
  if (state_it == states.end() || !state_it->second.initialized) {
    return false;
  }
  pinned_tab_model_ = state_it->second.model;
  pinned_items_loaded_ = true;
  pinned_items_auto_save_enabled_ = true;
  initial_pinned_reconciliation_pending_ = true;
  return true;
}

void DaoSidebarUIHandler::PublishPinnedItemsToProfileHandlers() {
  Profile* profile = browser_ ? browser_->GetProfile() : nullptr;
  if (!profile) {
    return;
  }

  PinnedItemsProfileState& state = GetPinnedItemsProfileStates()[profile];
  state.initialized = true;
  // JSON loading resets runtime states for session restore, not live syncing.
  state.model = pinned_tab_model_;
  for (DaoSidebarUIHandler* handler : state.handlers) {
    if (handler == this || !handler->browser_ ||
        handler->browser_->GetProfile() != profile) {
      continue;
    }
    handler->pinned_tab_model_ = state.model;
    handler->pinned_items_loaded_ = true;
    handler->pinned_items_auto_save_enabled_ = true;
    handler->SchedulePinnedItemsProfileRefresh();
  }
}

void DaoSidebarUIHandler::SchedulePinnedItemsProfileRefresh() {
  if (pinned_items_profile_refresh_pending_) {
    return;
  }
  pinned_items_profile_refresh_pending_ = true;
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE,
      base::BindOnce(
          [](base::WeakPtr<DaoSidebarUIHandler> self) {
            if (!self) {
              return;
            }
            self->pinned_items_profile_refresh_pending_ = false;
            if (self->IsJavascriptAllowed()) {
              self->PushFullState();
            }
          },
          weak_factory_.GetWeakPtr()));
}

void DaoSidebarUIHandler::LoadPinnedItemsThenPushFullState() {
  if (pinned_items_loaded_ || pinned_items_load_pending_) {
    return;
  }

  Profile* profile = browser_ ? browser_->GetProfile() : nullptr;
  base::FilePath path = GetPinnedTabsFilePath(profile);
  if (path.empty()) {
    pinned_items_auto_save_enabled_ = true;
    pinned_items_loaded_ = true;
    PublishPinnedItemsToProfileHandlers();
    if (IsJavascriptAllowed()) {
      PushFullState();
    }
    return;
  }

  pinned_items_load_pending_ = true;
  GetPinnedTabsFileTaskRunner()->PostTaskAndReplyWithResult(
      FROM_HERE,
      base::BindOnce(&ReadPinnedTabsOnThreadPool, path),
      base::BindOnce(
          [](base::WeakPtr<DaoSidebarUIHandler> self,
             PinnedTabsLoadResult result) {
            if (!self) {
              return;
            }

            self->pinned_items_load_pending_ = false;
            if (self->AdoptPinnedItemsFromProfileState()) {
              if (self->IsJavascriptAllowed()) {
                self->PushFullState();
              }
              return;
            }
            if (!result.success) {
              LOG(WARNING) << "Failed to read Dao pinned tabs; keeping "
                              "in-memory pinned tab model";
              self->pinned_items_auto_save_enabled_ = false;
            } else if (!self->pinned_tab_model_.LoadFromJson(result.contents)) {
              LOG(WARNING) << "Failed to load Dao pinned tabs; keeping "
                              "in-memory pinned tab model";
              self->pinned_items_auto_save_enabled_ = false;
            } else {
              self->pinned_items_auto_save_enabled_ = true;
            }
            self->initial_pinned_reconciliation_pending_ = true;
            self->pinned_items_loaded_ = true;
            if (result.success &&
                self->pinned_items_auto_save_enabled_) {
              self->PublishPinnedItemsToProfileHandlers();
            }
            if (self->IsJavascriptAllowed()) {
              self->PushFullState();
            }
          },
          weak_factory_.GetWeakPtr()));
}

void DaoSidebarUIHandler::SavePinnedItems() {
  PublishPinnedItemsToProfileHandlers();

  Profile* profile = browser_ ? browser_->GetProfile() : nullptr;
  base::FilePath path = GetPinnedTabsFilePath(profile);
  if (path.empty()) {
    return;
  }

  std::string json = pinned_tab_model_.ToJson();
  GetPinnedTabsFileTaskRunner()->PostTaskAndReplyWithResult(
      FROM_HERE,
      base::BindOnce(&WritePinnedTabsFileAtomically, path, std::move(json)),
      base::BindOnce(
          [](base::WeakPtr<DaoSidebarUIHandler> self, bool success) {
            if (self && !success) {
              LOG(WARNING) << "Failed to save Dao pinned tabs; retaining "
                              "the in-memory binding for retry";
            }
          },
          weak_factory_.GetWeakPtr()));
}

void DaoSidebarUIHandler::OnSessionRestoreDone(Profile* profile,
                                               int /*num_tabs_restored*/) {
  if (!browser_ || browser_->GetProfile() != profile) {
    return;
  }
  session_restore_completed_ = true;
  if (pinned_items_loaded_ && IsJavascriptAllowed()) {
    PushFullState();
  }
}

bool DaoSidebarUIHandler::IsPinnedSessionRestoreComplete() const {
  return browser_ && session_restore_completed_ &&
         !SessionRestore::IsRestoring(browser_->GetProfile());
}

void DaoSidebarUIHandler::PersistBackingIdentity(
    content::WebContents* contents) {
  if (!browser_ || !contents) {
    return;
  }
  sessions::SessionTabHelper* session_tab_helper =
      sessions::SessionTabHelper::FromWebContents(contents);
  SessionService* session_service =
      SessionServiceFactory::GetForProfile(browser_->GetProfile());
  if (!session_tab_helper || !session_service) {
    return;
  }
  const int session_tab_id = session_tab_helper->session_id().id();
  const std::string identity = GetSidebarTabId(contents);
  auto previous = persisted_tab_identities_.find(session_tab_id);
  if (previous != persisted_tab_identities_.end() &&
      previous->second == identity) {
    return;
  }
  session_service->AddTabExtraData(
      session_tab_helper->window_id(), session_tab_helper->session_id(),
      kSidebarTabIdentitySessionKey, identity);
  persisted_tab_identities_.insert_or_assign(session_tab_id, identity);
}

void DaoSidebarUIHandler::RecordPinnedActivationResult(
    const DaoPinnedTabItem& item,
    DaoPinnedTabState prior_state,
    const char* match_method,
    int tab_count_before,
    const char* result) {
  const int tab_count_after =
      browser_ ? browser_->tab_strip_model()->count() : tab_count_before;
  const std::string safe_pin_id = item.id.substr(0, 8);
  LOG(INFO) << "DaoPinnedTabActivation pin=" << safe_pin_id
            << " prior_state=" << DaoPinnedTabStateToString(prior_state)
            << " match=" << match_method
            << " tab_count_before=" << tab_count_before
            << " tab_count_after=" << tab_count_after
            << " web_contents_replaced="
            << (saw_web_contents_replacement_ ? 1 : 0)
            << " session_restore="
            << (browser_ && SessionRestore::IsRestoring(browser_->GetProfile())
                    ? 1
                    : 0)
            << " result=" << result;
  saw_web_contents_replacement_ = false;
}

void DaoSidebarUIHandler::PinTabAtIndex(int index, int pinned_target_index) {
  if (!browser_) {
    return;
  }

  TabStripModel* model = browser_->tab_strip_model();
  if (index < 0 || index >= model->count()) {
    return;
  }

  content::WebContents* contents = model->GetWebContentsAt(index);
  if (!contents) {
    return;
  }

  PersistBackingIdentity(contents);
  model->SetTabPinned(index, true);
  DaoPinnedTabItem& pinned_item =
      pinned_tab_model_.AddOrUpdate(base::UTF16ToUTF8(contents->GetTitle()),
                                    contents->GetVisibleURL().spec(),
                                    GetSidebarFavicon(contents).url,
                                    GetSidebarTabId(contents));
  if (pinned_target_index >= 0) {
    pinned_tab_model_.Move(pinned_item.id,
                           static_cast<size_t>(pinned_target_index));
  }
  SavePinnedItems();
  if (IsJavascriptAllowed()) {
    PushFullState();
  }
}

void DaoSidebarUIHandler::UnpinPinnedItemById(std::string id,
                                              int target_index) {
  if (!browser_) {
    return;
  }

  const DaoPinnedTabItem* item = pinned_tab_model_.FindById(id);
  if (!item) {
    return;
  }

  const auto [open_browser, open_tab_index] =
      FindOpenPinnedTabForItem(*item);
  if (open_browser) {
    TabStripModel* model = open_browser->tab_strip_model();
    content::WebContents* contents = model->GetWebContentsAt(open_tab_index);
    model->SetTabPinned(open_tab_index, false);

    if (target_index >= 0 && contents) {
      if (open_browser != browser_) {
        const int source_session_id = open_browser->GetSessionID().id();
        const int source_index = model->GetIndexOfWebContents(contents);
        if (source_index == TabStripModel::kNoTab ||
            !ExecuteCrossWindowTabMove(browser_, source_session_id,
                                       source_index, target_index)) {
          const int current_index = model->GetIndexOfWebContents(contents);
          if (current_index != TabStripModel::kNoTab) {
            model->SetTabPinned(current_index, true);
          }
          return;
        }
      } else {
        int current_index = model->GetIndexOfWebContents(contents);
        if (current_index != TabStripModel::kNoTab) {
          int move_target = target_index;
          if (open_tab_index < move_target) {
            move_target--;
          }
          move_target = std::clamp(move_target, 0, model->count() - 1);
          if (current_index != move_target) {
            model->MoveWebContentsAt(current_index, move_target, false);
          }
        }
      }
    }
  } else if (target_index >= 0) {
    if (item->state != DaoPinnedTabState::kDormant) {
      return;
    }
    GURL url(item->url);
    if (!url.is_valid() || url.is_empty()) {
      return;
    }
    TabStripModel* model = browser_->tab_strip_model();
    NavigateParams params(browser_, url, ui::PAGE_TRANSITION_TYPED);
    params.disposition = WindowOpenDisposition::NEW_FOREGROUND_TAB;
    params.tabstrip_index = std::clamp(target_index, 0, model->count());
    Navigate(&params);
    if (!params.navigated_or_inserted_contents) {
      return;
    }
  }

  if (pinned_tab_model_.RemoveById(id)) {
    SavePinnedItems();
  }
  if (IsJavascriptAllowed()) {
    PushFullState();
  }
}

void DaoSidebarUIHandler::ActivateOrOpenPinnedItem(const std::string& id) {
  if (!browser_) {
    return;
  }

  DaoPinnedTabItem* item = pinned_tab_model_.FindById(id);
  if (!item) {
    return;
  }

  const DaoPinnedTabState prior_state = item->state;
  TabStripModel* model = browser_->tab_strip_model();
  const int tab_count_before = model->count();
  if (ReconcilePinnedItems(IsPinnedSessionRestoreComplete()) &&
      pinned_items_auto_save_enabled_) {
    SavePinnedItems();
  }
  item = pinned_tab_model_.FindById(id);
  if (!item) {
    return;
  }

  const auto [open_browser, open_tab_index] =
      FindOpenPinnedTabForItem(*item);
  if (open_browser) {
    open_browser->tab_strip_model()->ActivateTabAt(open_tab_index);
    if (open_browser->GetWindow()) {
      open_browser->GetWindow()->Activate();
    }
    RecordPinnedActivationResult(*item, prior_state, "backing_tab_id",
                                 tab_count_before, "activated_existing");
    if (IsJavascriptAllowed()) {
      PushFullState();
    }
    return;
  }

  if (item->state != DaoPinnedTabState::kDormant) {
    RecordPinnedActivationResult(
        *item, prior_state,
        item->backing_tab_id.empty() ? "legacy_conflict"
                                     : "backing_tab_id_missing",
        tab_count_before,
        item->backing_tab_id.empty() ? "blocked_identity_conflict"
                                     : "blocked_reconciling");
    return;
  }

  GURL url(item->url);
  if (!url.is_valid() || url.is_empty()) {
    RecordPinnedActivationResult(*item, prior_state, "none",
                                 tab_count_before, "invalid_reopen_url");
    return;
  }

  if (!reopening_pinned_item_ids_.insert(id).second) {
    RecordPinnedActivationResult(*item, prior_state, "reopening_guard",
                                 tab_count_before, "blocked_reconciling");
    return;
  }

  const std::string desired_backing_tab_id = item->backing_tab_id;

  NavigateParams params(browser_, url, ui::PAGE_TRANSITION_TYPED);
  params.disposition = WindowOpenDisposition::NEW_FOREGROUND_TAB;
  Navigate(&params);

  content::WebContents* reopened = params.navigated_or_inserted_contents;
  int reopened_index =
      reopened ? model->GetIndexOfWebContents(reopened)
               : TabStripModel::kNoTab;
  if (!reopened || reopened_index == TabStripModel::kNoTab) {
    reopening_pinned_item_ids_.erase(id);
    item = pinned_tab_model_.FindById(id);
    if (item) {
      RecordPinnedActivationResult(*item, prior_state, "none",
                                   tab_count_before, "reopen_failed");
    }
    return;
  }

  const std::string backing_tab_id =
      desired_backing_tab_id.empty() ? GetSidebarTabId(reopened)
                                     : desired_backing_tab_id;
  SetSidebarTabId(reopened, backing_tab_id);
  pinned_tab_model_.Bind(id, backing_tab_id);
  model->SetTabPinned(reopened_index, true);
  PersistBackingIdentity(reopened);
  SavePinnedItems();
  reopening_pinned_item_ids_.erase(id);
  item = pinned_tab_model_.FindById(id);
  if (item) {
    RecordPinnedActivationResult(*item, prior_state, "confirmed_dormant",
                                 tab_count_before,
                                 "reopened_confirmed_dormant");
  }

  if (IsJavascriptAllowed()) {
    PushFullState();
  }
}

void DaoSidebarUIHandler::ClosePinnedItemTab(std::string id) {
  if (!browser_) {
    return;
  }

  const DaoPinnedTabItem* item = pinned_tab_model_.FindById(id);
  if (!item) {
    return;
  }

  const auto [open_browser, open_tab_index] =
      FindOpenPinnedTabForItem(*item);
  if (!open_browser) {
    return;
  }

  open_browser->tab_strip_model()->CloseWebContentsAt(
      open_tab_index, TabCloseTypes::CLOSE_USER_GESTURE);
  DaoPinnedTabItem* closed_item = pinned_tab_model_.FindById(id);
  if (closed_item &&
      pinned_tab_model_.SetState(id, DaoPinnedTabState::kDormant)) {
    SavePinnedItems();
  }
  if (IsJavascriptAllowed()) {
    PushFullState();
  }
}

void DaoSidebarUIHandler::MovePinnedItem(const std::string& id, int to_index) {
  if (to_index < 0) {
    return;
  }

  if (pinned_tab_model_.Move(id, static_cast<size_t>(to_index))) {
    SavePinnedItems();
  }
  if (IsJavascriptAllowed()) {
    PushFullState();
  }
}

base::DictValue DaoSidebarUIHandler::BuildTabUpdate(int index) {
  base::DictValue tab;
  if (!browser_) {
    return tab;
  }
  TabStripModel* model = browser_->tab_strip_model();
  if (index < 0 || index >= model->count()) {
    return tab;
  }
  content::WebContents* contents = model->GetWebContentsAt(index);
  if (!contents) {
    return tab;
  }

  const std::string tab_id = GetSidebarTabId(contents);
  tab.Set("tabId", tab_id);
  tab.Set("isSessionRestored", IsSidebarTabSessionRestored(contents));
  tab.Set("index", index);
  tab.Set("title", base::UTF16ToUTF8(contents->GetTitle()));
  tab.Set("url", contents->GetVisibleURL().spec());
  tab.Set("lastActiveTimeMs", GetLastActiveTimeMs(contents));
  const auto& favicon = GetSidebarFavicon(contents);
  tab.Set("faviconUrl", favicon.url);
  tab.Set("isFaviconLight", favicon.is_light);
  tab.Set("isActive", index == model->active_index());
  tab.Set("isPinned", model->IsTabPinned(index));
  tab.Set("isAudible", IsTabAudible(contents));
  tab.Set("isMuted", contents->IsAudioMuted());
  tab.Set("resourceAlert", ResourceAlertName(contents));
  tab.Set("isAgentLocked", DaoAgentLockTabHelper::IsLocked(contents));
  tab.Set("isMcpControlled",
          DaoMcpService::Get()->IsTargetControlled(contents));

  tab.Set("isInSplit", IsInAnySplitGroup(contents));
  return tab;
}

void DaoSidebarUIHandler::PushTabUpdate(int index) {
  base::DictValue tab = BuildTabUpdate(index);
  if (tab.empty()) {
    return;
  }

  FireWebUIListener("tabUpdated", tab);
  PushMediaPlaybackState();
}

std::string DaoSidebarUIHandler::GetInsertedActiveTabIdForScroll(
    const TabStripModelChange& change,
    const TabStripSelectionChange& selection) const {
  if (change.type() != TabStripModelChange::kInserted ||
      !selection.active_tab_changed() || !selection.new_contents) {
    return std::string();
  }

  for (const auto& inserted : change.GetInsert()->contents) {
    if (inserted.contents == selection.new_contents) {
      return GetSidebarTabId(selection.new_contents);
    }
  }
  return std::string();
}

void DaoSidebarUIHandler::HandleGetInitialState(const base::ListValue& args) {
  // LoadInitialURL is async: when EnsureWebUILoaded called SetBrowser right
  // after it, the WebUI controller wasn't bound yet and the call was
  // silently dropped. Resolve the owning Browser from WebContents here.
  if (!browser_) {
    if (BrowserWindowInterface* b =
            GetBrowserForSidebarWebContents(web_ui()->GetWebContents())) {
      SetBrowser(b);
    }
  }
  AllowJavascript();

  // Wire split-state callback now that BrowserView is guaranteed to exist.
  if (DaoSplitView* split = GetSplitView()) {
    split->set_split_state_changed_callback(base::BindRepeating(
        &DaoSidebarUIHandler::OnSplitStateChanged, weak_factory_.GetWeakPtr()));
  }

  PushFullState();
}

void DaoSidebarUIHandler::HandleActivateTab(const base::ListValue& args) {
  if (!browser_ || args.empty()) {
    return;
  }
  int index = args[0].GetIfInt().value_or(-1);
  if (index < 0) {
    return;
  }
  browser_->tab_strip_model()->ActivateTabAt(index);
}

void DaoSidebarUIHandler::HandleCloseTab(const base::ListValue& args) {
  if (!browser_ || args.empty()) {
    return;
  }
  int index = args[0].GetIfInt().value_or(-1);
  if (index < 0) {
    return;
  }
  browser_->tab_strip_model()->CloseWebContentsAt(
      index, TabCloseTypes::CLOSE_USER_GESTURE);
}

void DaoSidebarUIHandler::HandleCloseTabsById(const base::ListValue& args) {
  if (args.empty()) {
    return;
  }
  const base::ListValue* tab_ids = args[0].GetIfList();
  if (!tab_ids) {
    return;
  }
  CloseTabsById(*tab_ids);
}

void DaoSidebarUIHandler::HandleToggleMute(const base::ListValue& args) {
  if (!browser_ || args.empty()) {
    return;
  }
  int index = args[0].GetIfInt().value_or(-1);
  if (index < 0) {
    return;
  }
  content::WebContents* contents =
      browser_->tab_strip_model()->GetWebContentsAt(index);
  if (contents) {
    contents->SetAudioMuted(!contents->IsAudioMuted());
  }
}

void DaoSidebarUIHandler::HandleMoveTab(const base::ListValue& args) {
  if (!browser_ || args.size() < 2) {
    return;
  }
  int from_index = args[0].GetIfInt().value_or(-1);
  int to_index = args[1].GetIfInt().value_or(-1);
  if (from_index < 0 || to_index < 0) {
    return;
  }

  TabStripModel* model = browser_->tab_strip_model();
  content::WebContents* moved = model->GetWebContentsAt(from_index);
  if (!moved) {
    return;
  }

  // Collect the split group (sorted by model index) before any moves.
  std::vector<content::WebContents*> group_ordered;
  if (DaoSplitView* split = GetSplitView()) {
    for (const auto& summary : split->GetSplitGroupSummaries()) {
      bool in_group = false;
      for (auto* wc : summary.contents) {
        if (wc == moved) {
          in_group = true;
          break;
        }
      }
      if (!in_group) {
        continue;
      }

      std::vector<std::pair<int, content::WebContents*>> indexed;
      for (auto* wc : summary.contents) {
        int idx = model->GetIndexOfWebContents(wc);
        if (idx != TabStripModel::kNoTab) {
          indexed.emplace_back(idx, wc);
        }
      }
      std::sort(indexed.begin(), indexed.end());
      for (auto& [idx, wc] : indexed) {
        group_ordered.push_back(wc);
      }
      break;
    }
  }

  if (group_ordered.size() <= 1) {
    model->MoveWebContentsAt(from_index, to_index, false);
    return;
  }

  // Move dragged tab first, then consolidate group around it.
  model->MoveWebContentsAt(from_index, to_index, false);
  PlaceGroupAroundAnchor(group_ordered, moved);
}

void DaoSidebarUIHandler::HandleShowCommandBarForNewTab(
    const base::ListValue& args) {
  if (!browser_) {
    return;
  }
  BrowserView* browser_view = BrowserView::GetBrowserViewForBrowser(browser_);
  if (!browser_view || !browser_view->dao_command_bar()) {
    return;
  }

  browser_view->dao_command_bar()->ShowForNewTab();
}

void DaoSidebarUIHandler::HandleFileDrop(const base::ListValue& args) {
  if (!browser_ || args.empty()) {
    return;
  }
  const base::ListValue* url_list = args[0].GetIfList();
  if (!url_list) {
    return;
  }
  for (const auto& item : *url_list) {
    const std::string* url_str = item.GetIfString();
    if (!url_str) {
      continue;
    }
    GURL url(*url_str);
    if (!url.is_valid()) {
      continue;
    }
    NavigateParams params(browser_, url, ui::PAGE_TRANSITION_TYPED);
    params.disposition = WindowOpenDisposition::NEW_FOREGROUND_TAB;
    Navigate(&params);
  }
}

void DaoSidebarUIHandler::HandleSetDropInsertIndex(
    const base::ListValue& args) {
  if (!browser_) {
    return;
  }
  int index = args.empty() ? -1 : args[0].GetIfInt().value_or(-1);
  BrowserView* browser_view = BrowserView::GetBrowserViewForBrowser(browser_);
  if (browser_view && browser_view->dao_sidebar()) {
    browser_view->dao_sidebar()->SetWebUIDropInsertIndex(index);
  }
}

// ---- Download Observer ----

void DaoSidebarUIHandler::OnManagerInitialized(
    content::DownloadManager* manager) {
  content::DownloadManager::DownloadVector items;
  manager->GetAllDownloads(&items);
  for (download::DownloadItem* item : items) {
    if (item->GetState() == download::DownloadItem::IN_PROGRESS) {
      in_progress_download_ids_.insert(item->GetId());
    }
  }
}

void DaoSidebarUIHandler::OnDownloadCreated(content::DownloadManager* manager,
                                            download::DownloadItem* item) {
  if (item->GetState() == download::DownloadItem::IN_PROGRESS) {
    in_progress_download_ids_.insert(item->GetId());
  }
  if (IsJavascriptAllowed()) {
    PushActiveDownloads();
  }
  ShowDownloadStartedFeedback(item);
}

void DaoSidebarUIHandler::ShowDownloadStartedFeedback(
    download::DownloadItem* item) {
  if (!browser_ || item->IsTransient() ||
      item->GetDownloadCreationType() !=
          download::DownloadItem::TYPE_ACTIVE_DOWNLOAD ||
      item->GetState() != download::DownloadItem::IN_PROGRESS) {
    return;
  }
  auto* source = content::DownloadItemUtils::GetOriginalWebContents(item);
  // All windows observe the profile's manager; only the source window reacts.
  if (!source || browser_->tab_strip_model()->GetIndexOfWebContents(source) ==
                     TabStripModel::kNoTab) {
    return;
  }
  auto* view = BrowserView::GetBrowserViewForBrowser(browser_);
  if (!view || !view->GetWidget()->IsActive() || !view->dao_sidebar()) {
    return;
  }
  if (view->dao_sidebar()->collapsed() || !IsJavascriptAllowed()) {
    if (view->dao_toast()) {
      view->dao_toast()->ShowToast(
          l10n_util::GetStringUTF16(IDS_DAO_DOWNLOAD_STARTED));
    }
    return;
  }
  // Keep the pointer at creation time, even if it moves during the WebUI reply.
  const int id = static_cast<int>(item->GetId());
  pending_download_animation_ =
      std::make_pair(id, display::Screen::Get()->GetCursorScreenPoint());
  FireWebUIListener("downloadStarted", id);
}

void DaoSidebarUIHandler::HandleShowDownloadStartedAnimation(
    const base::ListValue& args) {
  if (!browser_ || !IsJavascriptAllowed() || args.size() != 4 ||
      !args[0].is_int() || !args[1].is_int() || !args[2].is_int() ||
      !args[3].is_bool() || !pending_download_animation_ ||
      pending_download_animation_->first != args[0].GetInt()) {
    return;
  }
  const gfx::Point start = pending_download_animation_->second;
  pending_download_animation_.reset();
  auto* view = BrowserView::GetBrowserViewForBrowser(browser_);
  if (!view || !view->GetWidget()->IsActive() || !view->dao_sidebar()) {
    return;
  }
  auto* contents = web_ui()->GetWebContents();
  const gfx::Rect bounds = contents->GetContainerBounds();
  const gfx::Point local_target(args[1].GetInt(), args[2].GetInt());
  if (view->dao_sidebar()->collapsed() ||
      !gfx::Rect(bounds.size()).Contains(local_target)) {
    if (view->dao_toast()) {
      view->dao_toast()->ShowToast(
          l10n_util::GetStringUTF16(IDS_DAO_DOWNLOAD_STARTED));
    }
    return;
  }
  const gfx::Rect window_bounds = view->GetWidget()->GetWindowBoundsInScreen();
  if (args[3].GetBool() || !gfx::Animation::ShouldRenderRichAnimation() ||
      !window_bounds.Contains(start) || bounds.height() < 36) {
    OnDownloadAnimationFinished();
    return;
  }
  const gfx::Point end = bounds.origin() + local_target.OffsetFromOrigin();
  new DaoDownloadStartedAnimation(
      contents, start, end, window_bounds,
      base::BindOnce(&DaoSidebarUIHandler::OnDownloadAnimationFinished,
                     weak_factory_.GetWeakPtr()));
}

void DaoSidebarUIHandler::OnDownloadAnimationFinished() {
  if (IsJavascriptAllowed()) {
    FireWebUIListener("downloadAnimationFinished");
  }
}

void DaoSidebarUIHandler::OnDownloadUpdated(content::DownloadManager* manager,
                                            download::DownloadItem* item) {
  const uint32_t id = item->GetId();
  const bool was_in_progress = in_progress_download_ids_.contains(id);
  if (item->GetState() == download::DownloadItem::IN_PROGRESS) {
    in_progress_download_ids_.insert(id);
  } else {
    in_progress_download_ids_.erase(id);
  }

  if (was_in_progress &&
      item->GetState() == download::DownloadItem::COMPLETE &&
      item->CanOpenDownload() && IsJavascriptAllowed()) {
    base::DictValue completed;
    completed.Set("id", static_cast<int>(id));
    completed.Set("name", item->GetFileNameToReportUser().BaseName().AsUTF8Unsafe());
    FireWebUIListener("downloadCompleted", completed);
  }
  if (IsJavascriptAllowed()) {
    PushActiveDownloads();
  }
}

void DaoSidebarUIHandler::OnDownloadRemoved(content::DownloadManager* manager,
                                            download::DownloadItem* item) {
  in_progress_download_ids_.erase(item->GetId());
  if (IsJavascriptAllowed()) {
    PushActiveDownloads();
  }
}

base::ListValue DaoSidebarUIHandler::BuildActiveDownloadList() {
  base::ListValue active;
  if (!browser_) {
    return active;
  }
  auto* profile = browser_->GetProfile();
  if (!profile) {
    return active;
  }
  auto* dm = profile->GetDownloadManager();
  if (!dm) {
    return active;
  }

  content::DownloadManager::DownloadVector items;
  dm->GetAllDownloads(&items);

  for (const auto& item : items) {
    if (item->GetState() != download::DownloadItem::IN_PROGRESS) {
      continue;
    }
    base::DictValue d;
    d.Set("id", static_cast<int>(item->GetId()));
    d.Set("name", item->GetFileNameToReportUser().BaseName().AsUTF8Unsafe());
    const int percent = item->PercentComplete();
    d.Set("percent", percent);
    d.Set("speed", FormatSpeed(item->CurrentSpeed()));
    base::TimeDelta remaining;
    std::optional<base::TimeDelta> remaining_value;
    if (item->TimeRemaining(&remaining) && remaining.is_positive()) {
      remaining_value = remaining;
    }
    const DownloadHoverDetails details = BuildDownloadHoverDetails(
        item->GetReceivedBytes(), item->GetTotalBytes(), percent,
        item->CurrentSpeed(), remaining_value);
    d.Set("sizeDetail", base::UTF16ToUTF8(details.size_line));
    d.Set("statusDetail", base::UTF16ToUTF8(details.status_line));
    active.Append(std::move(d));
  }
  return active;
}

void DaoSidebarUIHandler::PushActiveDownloads() {
  base::ListValue active = BuildActiveDownloadList();
  FireWebUIListener("activeDownloadsChanged", active);
}

void DaoSidebarUIHandler::PushDownloadState() {
  if (!browser_) {
    return;
  }

  DownloadPrefs* prefs = DownloadPrefs::FromBrowserContext(browser_->GetProfile());
  base::FilePath download_dir = prefs->DownloadPath();

  GetRecentFilesTaskRunner()->PostTaskAndReplyWithResult(
      FROM_HERE,
      base::BindOnce(&ScanRecentFiles, download_dir),
      base::BindOnce(
          [](base::WeakPtr<DaoSidebarUIHandler> self, ScanResult result) {
            if (!self || !self->IsJavascriptAllowed()) {
              return;
            }
            base::ListValue file_list;
            for (auto& entry : result.entries) {
              file_list.Append(std::move(entry));
            }
            self->OnScanResultReady(std::move(file_list),
                                    std::move(result.paths));
          },
          weak_factory_.GetWeakPtr()));
}

void DaoSidebarUIHandler::OnScanResultReady(base::ListValue file_entries,
                                            std::vector<base::FilePath> paths) {
  recent_file_paths_ = std::move(paths);

  base::DictValue state;
  state.Set("recentFiles", std::move(file_entries));
  state.Set("activeDownloads", BuildActiveDownloadList());

  FireWebUIListener("downloadStateChanged", state);
}

// static
std::string DaoSidebarUIHandler::FormatSpeed(int64_t bytes_per_sec) {
  if (bytes_per_sec <= 0) {
    return "0 B/s";
  }
  char buf[32];
  if (bytes_per_sec < 1024) {
    snprintf(buf, sizeof(buf), "%lld B/s",
             static_cast<long long>(bytes_per_sec));
  } else if (bytes_per_sec < 1024 * 1024) {
    snprintf(buf, sizeof(buf), "%.1f KB/s", bytes_per_sec / 1024.0);
  } else {
    snprintf(buf, sizeof(buf), "%.1f MB/s", bytes_per_sec / (1024.0 * 1024.0));
  }
  return std::string(buf);
}

// static
std::string DaoSidebarUIHandler::UpdateStateToString(DaoUpdateState state) {
  switch (state) {
    case DaoUpdateState::kIdle:
      return "idle";
    case DaoUpdateState::kChecking:
      return "checking";
    case DaoUpdateState::kDownloading:
      return "downloading";
    case DaoUpdateState::kUpToDate:
      return "up-to-date";
    case DaoUpdateState::kError:
      return "error";
    case DaoUpdateState::kReady:
      return "ready";
    case DaoUpdateState::kApplying:
      return "applying";
    case DaoUpdateState::kUnsupported:
      return "unsupported";
  }
  return "idle";
}

base::DictValue DaoSidebarUIHandler::BuildUpdateState() {
  const DaoUpdateStatus status =
      DaoUpdaterService::GetInstance()->GetUpdateStatus();
  const std::string label = base::UTF16ToUTF8(
      l10n_util::GetStringUTF16(IDS_DAO_UPDATE_READY_ACTION));
  const std::string applying_label = base::UTF16ToUTF8(
      l10n_util::GetStringUTF16(IDS_DAO_UPDATE_APPLYING_ACTION));

  base::DictValue state;
  state.Set("state", UpdateStateToString(status.state));
  state.Set("displayVersion", status.display_version);
  state.Set("label", label);
  state.Set("applyingLabel", applying_label);
  return state;
}

void DaoSidebarUIHandler::PushUpdateState() {
  if (!IsJavascriptAllowed()) {
    return;
  }
  FireWebUIListener("updateStateChanged", BuildUpdateState());
}

void DaoSidebarUIHandler::HandleRequestDownloadState(
    const base::ListValue& args) {
  if (!browser_) {
    return;
  }
  PushDownloadState();
  PushActiveDownloads();
}

void DaoSidebarUIHandler::HandleRequestUpdateState(
    const base::ListValue& args) {
  AllowJavascript();
  PushUpdateState();
}

void DaoSidebarUIHandler::HandleApplyReadyUpdate(const base::ListValue& args) {
  DaoUpdaterService::GetInstance()->ApplyReadyUpdate();
  PushUpdateState();
}

void DaoSidebarUIHandler::HandleOpenDownloadsFolder(
    const base::ListValue& args) {
  if (!browser_) {
    return;
  }
  DownloadPrefs* prefs = DownloadPrefs::FromBrowserContext(browser_->GetProfile());
  platform_util::OpenItem(browser_->GetProfile(), prefs->DownloadPath(),
                          platform_util::OPEN_FOLDER,
                          platform_util::OpenOperationCallback());
}

void DaoSidebarUIHandler::HandleOpenRecentFile(const base::ListValue& args) {
  if (!browser_ || args.empty()) {
    return;
  }
  int index = args[0].GetIfInt().value_or(-1);
  if (index < 0 || index >= static_cast<int>(recent_file_paths_.size())) {
    return;
  }
  platform_util::OpenItem(browser_->GetProfile(), recent_file_paths_[index],
                          platform_util::OPEN_FILE,
                          platform_util::OpenOperationCallback());
}

void DaoSidebarUIHandler::HandleOpenDownload(const base::ListValue& args) {
  if (!browser_ || args.empty()) {
    return;
  }
  int id = args[0].GetIfInt().value_or(-1);
  if (id < 0) {
    return;
  }

  auto* profile = browser_->GetProfile();
  auto* manager = profile ? profile->GetDownloadManager() : nullptr;
  download::DownloadItem* item =
      manager ? manager->GetDownload(static_cast<uint32_t>(id)) : nullptr;
  if (!item || item->GetState() != download::DownloadItem::COMPLETE ||
      !item->CanOpenDownload()) {
    return;
  }
  item->OpenDownload();
}

void DaoSidebarUIHandler::HandleCancelDownload(const base::ListValue& args) {
  if (!browser_ || args.empty()) {
    return;
  }
  int id = args[0].GetIfInt().value_or(-1);
  if (id < 0) {
    return;
  }

  auto* profile = browser_->GetProfile();
  if (!profile) {
    return;
  }
  auto* dm = profile->GetDownloadManager();
  if (!dm) {
    return;
  }

  download::DownloadItem* item = dm->GetDownload(static_cast<uint32_t>(id));
  if (item) {
    item->Cancel(/*user_cancel=*/true);
  }
}

void DaoSidebarUIHandler::HandleStartFileDrag(const base::ListValue& args) {
  if (!browser_ || args.empty()) {
    return;
  }
  int index = args[0].GetIfInt().value_or(-1);
  if (index < 0 || index >= static_cast<int>(recent_file_paths_.size())) {
    return;
  }

  BrowserView* browser_view = BrowserView::GetBrowserViewForBrowser(browser_);
  if (browser_view && browser_view->dao_sidebar()) {
    browser_view->dao_sidebar()->StartFileDrag(recent_file_paths_[index]);
  }
}

void DaoSidebarUIHandler::HandleStartDownloadDrag(const base::ListValue& args) {
  if (!browser_ || args.empty()) {
    return;
  }
  int id = args[0].GetIfInt().value_or(-1);
  if (id < 0) {
    return;
  }

  auto* profile = browser_->GetProfile();
  auto* manager = profile ? profile->GetDownloadManager() : nullptr;
  download::DownloadItem* item =
      manager ? manager->GetDownload(static_cast<uint32_t>(id)) : nullptr;
  if (!item || item->GetState() != download::DownloadItem::COMPLETE ||
      !item->CanOpenDownload() || item->GetTargetFilePath().empty()) {
    return;
  }

  BrowserView* browser_view = BrowserView::GetBrowserViewForBrowser(browser_);
  if (browser_view && browser_view->dao_sidebar()) {
    browser_view->dao_sidebar()->StartFileDrag(item->GetTargetFilePath());
  }
}

void DaoSidebarUIHandler::HandleTabDragActive(const base::ListValue& args) {
  if (!browser_ || args.empty()) {
    return;
  }
  bool active = args[0].GetIfBool().value_or(false);
#if BUILDFLAG(IS_MAC)
  if (active && args.size() > 1 && args[1].is_string() &&
      ResolveDraggedTabIndex(browser_, -1, args[1].GetString()) >= 0) {
    ObserveTabDragNativeCompletion(
        web_ui()->GetWebContents(),
        base::BindOnce(&DaoSidebarUIHandler::OnTabDragEnded,
                       weak_factory_.GetWeakPtr(), args[1].GetString()));
  }
#endif
  // Activate/deactivate tab drag on ALL windows' split views so any
  // window can receive the cross-window drop.
  if (ProfileBrowserCollection* collection =
          ProfileBrowserCollection::GetForProfile(browser_->GetProfile())) {
    collection->ForEach([active](BrowserWindowInterface* browser_window) {
      BrowserView* browser_view =
          BrowserView::GetBrowserViewForBrowser(browser_window);
      if (browser_view && browser_view->dao_split_view()) {
        browser_view->dao_split_view()->SetTabDragActive(active);
      }
      return true;
    });
  }
  if (!active && IsJavascriptAllowed()) {
    PushFullState();
  }
}

void DaoSidebarUIHandler::OnTabDragEnded(std::string tab_id,
                                         const gfx::Point& screen_point) {
  if (!browser_ || browser_->GetWindow()->GetBounds().Contains(screen_point)) {
    return;
  }
  DetachTabToNewWindow(browser_, tab_id, screen_point);
}

void DaoSidebarUIHandler::HandleMoveTabCrossWindow(
    const base::ListValue& args) {
  if (!browser_ || args.size() < 3) {
    return;
  }
  ExecuteCrossWindowTabMove(
      browser_, args[0].GetIfInt().value_or(-1),
      args[1].GetIfInt().value_or(-1), args[2].GetIfInt().value_or(-1),
      args.size() > 3 && args[3].is_string() ? args[3].GetString()
                                             : std::string());
}

void DaoSidebarUIHandler::HandleDetachTabToNewWindow(
    const base::ListValue& args) {
  if (!browser_ || args.size() < 3 || !args[0].is_int() || !args[1].is_int() ||
      !args[2].is_int()) {
    return;
  }
  const int index = ResolveDraggedTabIndex(browser_, args[0].GetInt(), {});
  if (index < 0) {
    return;
  }
  DetachTabToNewWindow(
      browser_,
      GetOrCreateSidebarTabId(
          browser_->tab_strip_model()->GetWebContentsAt(index)),
      gfx::Point(args[1].GetInt(), args[2].GetInt()));
}

bool DaoSidebarUIHandler::IsClassificationTabEligible(
    const std::string& tab_id, const std::string& url) const {
  if (!browser_) {
    return false;
  }
  const int index = ResolveDraggedTabIndex(browser_, -1, tab_id);
  if (index < 0 || browser_->tab_strip_model()->IsTabPinned(index)) {
    return false;
  }
  auto* contents = browser_->tab_strip_model()->GetWebContentsAt(index);
  if (!contents->GetLastCommittedURL().SchemeIsHTTPOrHTTPS() ||
      contents->GetLastCommittedURL().spec() != url ||
      contents->GetVisibleURL().spec() != url ||
      DaoAgentLockTabHelper::IsLocked(contents) ||
      DaoMcpService::Get()->IsTargetControlled(contents)) {
    return false;
  }
  if (auto* split = GetSplitView()) {
    for (const auto& group : split->GetSplitGroupSummaries()) {
      if (std::ranges::find(group.contents, contents) != group.contents.end()) {
        return false;
      }
    }
  }
  return true;
}

void DaoSidebarUIHandler::HandleClassifyTabs(const base::ListValue& args) {
  AllowJavascript();
  if (args.size() != 3 || !args[0].is_string()) {
    return;
  }
  const std::string callback = args[0].GetString();
  auto fail = [&] {
    base::DictValue result;
    result.Set("ok", false);
    FireWebUIListener(callback, result);
  };
  if (!browser_ || classification_in_progress_ ||
      browser_->GetProfile()->IsOffTheRecord() ||
      browser_->GetProfile()->IsGuestSession() || !args[1].is_list() ||
      !args[2].is_list() || args[1].GetList().empty() ||
      args[1].GetList().size() > 1000 || args[2].GetList().size() > 500) {
    fail();
    return;
  }
  base::ListValue tabs;
  std::map<std::string, std::string> tab_urls;
  for (const auto& value : args[1].GetList()) {
    const auto* tab = value.GetIfDict();
    const auto* id = tab ? tab->FindString("tabId") : nullptr;
    const auto* url = tab ? tab->FindString("url") : nullptr;
    if (!id || !url || !tab_urls.emplace(*id, *url).second ||
        !IsClassificationTabEligible(*id, *url)) {
      fail();
      return;
    }
    const int index = ResolveDraggedTabIndex(browser_, -1, *id);
    auto* contents = browser_->tab_strip_model()->GetWebContentsAt(index);
    base::DictValue metadata;
    metadata.Set("tabId", *id);
    metadata.Set("title", base::UTF16ToUTF8(contents->GetTitle()));
    metadata.Set("url", *url);
    tabs.Append(std::move(metadata));
  }
  for (const auto& value : args[2].GetList()) {
    const auto* folder = value.GetIfDict();
    if (!folder || !folder->FindString("id") || !folder->FindString("name")) {
      fail();
      return;
    }
  }
  base::DictValue request;
  request.Set("tabs", std::move(tabs));
  request.Set("folders", args[2].Clone());
  std::string serialized;
  base::JSONWriter::Write(request, &serialized);
  if (serialized.size() > 512 * 1024) {
    fail();
    return;
  }
  classification_in_progress_ = true;
  classification_tab_urls_ = std::move(tab_urls);
  const uint64_t generation = ++classification_generation_;
  DaoAgentSettingsHandler::ClassifyTabs(
      browser_->GetProfile(), std::move(request),
      base::BindOnce(
          [](base::WeakPtr<DaoSidebarUIHandler> self, std::string callback,
             uint64_t generation, base::DictValue result) {
            if (!self || self->classification_generation_ != generation) {
              return;
            }
            self->classification_in_progress_ = false;
            if (!result.FindBool("ok").value_or(false)) {
              self->classification_tab_urls_.clear();
            }
            if (self->IsJavascriptAllowed()) {
              self->FireWebUIListener(callback, result);
            }
          }, weak_factory_.GetWeakPtr(), callback, generation));
}

void DaoSidebarUIHandler::HandleSaveClassifiedFolders(
    const base::ListValue& args) {
  if (!browser_ || args.size() != 4 || !args[0].is_string() ||
      !args[1].is_string() || !args[2].is_string() || !args[3].is_list()) {
    return;
  }
  AllowJavascript();
  if (browser_->GetProfile()->IsOffTheRecord() ||
      browser_->GetProfile()->IsGuestSession()) {
    FireWebUIListener(args[0].GetString(), base::Value(false));
    return;
  }
  const auto requested_urls = std::move(classification_tab_urls_);
  classification_tab_urls_.clear();
  bool valid = !classification_in_progress_ && !args[3].GetList().empty();
  std::set<std::string> seen;
  for (const auto& value : args[3].GetList()) {
    const auto* id = value.GetIfString();
    if (!id || !seen.insert(*id).second || !requested_urls.contains(*id) ||
        !IsClassificationTabEligible(*id, requested_urls.at(*id))) {
      valid = false;
      break;
    }
  }
  if (!valid) {
    FireWebUIListener(args[0].GetString(), base::Value(false));
    return;
  }
  const auto path = browser_->GetProfile()->GetPath().AppendASCII("dao_folders.json");
  const std::string saved_json = args[1].GetString();
  const uint64_t classify_generation =
      GetProfileFolderCache(browser_->GetProfile()).generation;
  GetFolderFileTaskRunner()->PostTaskAndReplyWithResult(
      FROM_HERE, base::BindOnce(&UpdateFolderFileIfUnchanged, path,
                               args[2].GetString(), saved_json),
      base::BindOnce(
          [](base::WeakPtr<DaoSidebarUIHandler> self,
             base::WeakPtr<Profile> profile, uint64_t classify_generation,
             std::string callback, std::string saved_json,
             uint64_t generation, bool success) {
            if (success && profile) {
              if (GetProfileFolderCache(profile.get()).generation ==
                  classify_generation) {
                UpdateFolderTabIdsCache(profile.get(), saved_json);
              }
              NotifyFolderDataChanged(profile.get());
            }
            if (self && self->IsJavascriptAllowed() &&
                self->classification_generation_ == generation) {
              self->FireWebUIListener(callback, base::Value(success));
            }
          },
          weak_factory_.GetWeakPtr(), browser_->GetProfile()->GetWeakPtr(),
          classify_generation, args[0].GetString(), saved_json,
          classification_generation_));
}

void DaoSidebarUIHandler::HandleShowClassificationToast(
    const base::ListValue& args) {
  if (!browser_ || args.size() != 1 || !args[0].is_string()) {
    return;
  }
  const auto& state = args[0].GetString();
  int message = IDS_DAO_CLASSIFY_TABS_FAILED;
  if (state == "done") {
    message = IDS_DAO_CLASSIFY_TABS_DONE;
  } else if (state == "empty") {
    message = IDS_DAO_CLASSIFY_TABS_EMPTY;
  } else if (state == "changed") {
    message = IDS_DAO_CLASSIFY_TABS_CHANGED;
  }
  auto* view = BrowserView::GetBrowserViewForBrowser(browser_);
  if (view && view->dao_toast()) {
    view->dao_toast()->ShowToast(l10n_util::GetStringUTF16(message));
  }
}

void DaoSidebarUIHandler::HandleLoadFolders(const base::ListValue& args) {
  AllowJavascript();

  if (args.size() < 1 || !args[0].is_string()) {
    return;
  }
  const std::string callback_id = args[0].GetString();

  Profile* profile = browser_ ? browser_->GetProfile() : Profile::FromWebUI(web_ui());
  if (profile->IsOffTheRecord()) {
    auto contents = ReadFolderData(profile);
    if (contents) {
      UpdateFolderTabIdsCache(profile, *contents);
    }
    FireWebUIListener(callback_id, base::Value(contents.value_or("null")));
    return;
  }
  const base::FilePath path = profile->GetPath().AppendASCII("dao_folders.json");
  const uint64_t load_generation = GetProfileFolderCache(profile).generation;
  GetFolderFileTaskRunner()->PostTaskAndReplyWithResult(
      FROM_HERE, base::BindOnce(&ReadFolderFile, path),
      base::BindOnce(
          [](base::WeakPtr<DaoSidebarUIHandler> self,
             base::WeakPtr<Profile> profile, uint64_t load_generation,
             std::string callback_id, std::optional<std::string> contents) {
            if (profile && contents &&
                GetProfileFolderCache(profile.get()).generation ==
                    load_generation) {
              UpdateFolderTabIdsCache(profile.get(), *contents);
            }
            if (!self || !self->IsJavascriptAllowed()) {
              return;
            }
            // A failed read must not look like an empty, writable model.
            self->FireWebUIListener(callback_id,
                                   base::Value(contents.value_or("null")));
          },
          weak_factory_.GetWeakPtr(), profile->GetWeakPtr(), load_generation,
          callback_id));
}

void DaoSidebarUIHandler::HandleSaveFolders(const base::ListValue& args) {
  if (args.size() != 2 || !args[0].is_string() || !args[1].is_string()) {
    return;
  }
  Profile* profile = browser_ ? browser_->GetProfile() : Profile::FromWebUI(web_ui());
  if (profile->IsOffTheRecord()) {
    UpdateFolderData(profile, args[1].GetString(), args[0].GetString());
    NotifyFolderDataChanged(profile);
    return;
  }
  if (auto merged = MergeFolderData(args[1].GetString(), args[0].GetString(),
                                    GetProfileFolderCache(profile).json)) {
    UpdateFolderTabIdsCache(profile, *merged);
  }
  const uint64_t save_generation = GetProfileFolderCache(profile).generation;
  const base::FilePath path = profile->GetPath().AppendASCII("dao_folders.json");
  GetFolderFileTaskRunner()->PostTaskAndReplyWithResult(
      FROM_HERE,
      base::BindOnce(&UpdateFolderFileReturningJson, path, args[1].GetString(),
                     args[0].GetString()),
      base::BindOnce(
          [](base::WeakPtr<DaoSidebarUIHandler> self,
             base::WeakPtr<Profile> profile, uint64_t save_generation,
             std::optional<std::string> saved) {
            if (!saved) {
              LOG(ERROR) << "Failed to save Dao folders";
            } else if (profile &&
                       GetProfileFolderCache(profile.get()).generation ==
                           save_generation) {
              UpdateFolderTabIdsCache(profile.get(), *saved);
            }
            if (self && self->browser_) {
              NotifyFolderDataChanged(self->browser_->GetProfile());
            }
          },
          weak_factory_.GetWeakPtr(), profile->GetWeakPtr(), save_generation));
}

void DaoSidebarUIHandler::HandleSetStaleTabIds(
    const base::ListValue& args) {
  if (args.empty()) {
    return;
  }
  const base::ListValue* tab_ids = args[0].GetIfList();
  if (!tab_ids) {
    return;
  }

  std::set<std::string> stale_tab_ids;
  for (const base::Value& value : *tab_ids) {
    const std::string* tab_id = value.GetIfString();
    if (tab_id) {
      stale_tab_ids.insert(*tab_id);
    }
  }
  stale_tab_ids_ = std::move(stale_tab_ids);
}

void DaoSidebarUIHandler::HandleShowTabContextMenu(
    const base::ListValue& args) {
  if (!browser_ || args.size() < 3) {
    return;
  }
  int tab_index = args[0].GetIfInt().value_or(-1);
  int screen_x = args[1].GetIfInt().value_or(0);
  int screen_y = args[2].GetIfInt().value_or(0);
  if (tab_index < 0) {
    return;
  }

  TabStripModel* model = browser_->tab_strip_model();
  if (tab_index >= model->count()) {
    return;
  }

  context_menu_tab_index_ = tab_index;
  context_menu_pinned_item_id_.clear();
  context_menu_folder_id_.clear();
  content::WebContents* contents = model->GetWebContentsAt(tab_index);
  if (!contents) {
    return;
  }

  context_menu_tab_id_ = GetOrCreateSidebarTabId(contents);

  // Parse folder tab indices (arg[3] is an optional array of indices).
  folder_tab_indices_.clear();
  if (args.size() > 3 && args[3].is_list()) {
    for (const auto& val : args[3].GetList()) {
      if (val.is_int()) {
        folder_tab_indices_.insert(val.GetInt());
      }
    }
  }

  // Parse visual tab order (arg[4] is an array of model indices in
  // top-to-bottom visual order).
  visual_tab_order_.clear();
  if (args.size() > 4 && args[4].is_list()) {
    for (const auto& val : args[4].GetList()) {
      if (val.is_int()) {
        visual_tab_order_.push_back(val.GetInt());
      }
    }
  }

  // Freeze the visible range before menu tracking or folder reloads can change it.
  context_menu_classification_tab_ids_.clear();
  bool below = false;
  for (int index : visual_tab_order_) {
    if (below && model->ContainsIndex(index) &&
        !folder_tab_indices_.contains(index)) {
      context_menu_classification_tab_ids_.Append(
          GetOrCreateSidebarTabId(model->GetWebContentsAt(index)));
    }
    if (index == tab_index) {
      below = true;
    }
  }

  // Build the menu model.
  tab_context_menu_model_ = std::make_unique<ui::SimpleMenuModel>(this);
  organize_tabs_menu_model_ = std::make_unique<ui::SimpleMenuModel>(this);
  close_multiple_tabs_menu_model_ = std::make_unique<ui::SimpleMenuModel>(this);

  tab_context_menu_model_->AddItem(
      kDuplicateTab,
      l10n_util::GetStringUTF16(IDS_DAO_TAB_CONTEXT_DUPLICATE_TAB));
  tab_context_menu_model_->AddItem(
      kCopyLink, l10n_util::GetStringUTF16(IDS_DAO_TAB_CONTEXT_COPY_LINK));
  PrefService* local_state = g_browser_process->local_state();
  if (DaoMcpService::IsSupported() && local_state &&
      local_state->GetBoolean(prefs::kDaoMcpServerEnabled) &&
      !browser_->GetProfile()->IsOffTheRecord() &&
      !browser_->GetProfile()->IsGuestSession()) {
    tab_context_menu_model_->AddItem(
        kCopyTabId,
        l10n_util::GetStringUTF16(IDS_DAO_TAB_CONTEXT_COPY_TAB_ID));
  }
  tab_context_menu_model_->AddSeparator(ui::NORMAL_SEPARATOR);
  if (!model->IsTabPinned(tab_index)) {
    tab_context_menu_model_->AddItem(
        kPinTab, l10n_util::GetStringUTF16(IDS_DAO_TAB_CONTEXT_PIN_TAB));
  }
  bool is_muted = contents->IsAudioMuted();
  if (is_muted) {
    tab_context_menu_model_->AddItem(
        kToggleMute,
        l10n_util::GetStringUTF16(IDS_DAO_TAB_CONTEXT_UNMUTE_SITE));
  } else {
    tab_context_menu_model_->AddItem(
        kToggleMute,
        l10n_util::GetStringUTF16(IDS_DAO_TAB_CONTEXT_MUTE_SITE));
  }

  tab_context_menu_model_->AddItem(
      kMoveTabToNewWindow,
      l10n_util::GetStringUTF16(IDS_DAO_TAB_CONTEXT_MOVE_TO_NEW_WINDOW));

  if (!model->IsTabPinned(tab_index)) {
    organize_tabs_menu_model_->AddItem(
        kMoveTabToTop,
        l10n_util::GetStringUTF16(IDS_DAO_TAB_CONTEXT_MOVE_TO_TOP));
  }
  organize_tabs_menu_model_->AddItem(
      kMoveStaleTabsToFolder,
      l10n_util::GetStringUTF16(IDS_DAO_SIDEBAR_CONTEXT_MOVE_STALE_TABS));
  if (!browser_->GetProfile()->IsOffTheRecord() &&
      !browser_->GetProfile()->IsGuestSession() &&
      IsDaoTabClassificationConfigured(browser_->GetProfile()->GetPrefs())) {
    organize_tabs_menu_model_->AddSeparator(ui::NORMAL_SEPARATOR);
    organize_tabs_menu_model_->AddItem(
        kClassifyTabs, l10n_util::GetStringUTF16(IDS_DAO_CLASSIFY_TABS));
    organize_tabs_menu_model_->AddItem(
        kClassifyTabsBelow,
        l10n_util::GetStringUTF16(IDS_DAO_CLASSIFY_TABS_BELOW));
  }
  tab_context_menu_model_->AddSubMenu(
      kOrganizeTabs,
      l10n_util::GetStringUTF16(IDS_DAO_TAB_CONTEXT_ORGANIZE_TABS),
      organize_tabs_menu_model_.get());

  tab_context_menu_model_->AddSeparator(ui::NORMAL_SEPARATOR);

  close_multiple_tabs_menu_model_->AddItem(
      kCloseDuplicateTabs,
      l10n_util::GetStringUTF16(
          IDS_DAO_TAB_CONTEXT_CLOSE_DUPLICATE_TABS));
  close_multiple_tabs_menu_model_->AddItem(
      kCloseOtherTabs,
      l10n_util::GetStringUTF16(IDS_DAO_TAB_CONTEXT_CLOSE_OTHER_TABS));
  close_multiple_tabs_menu_model_->AddSeparator(ui::NORMAL_SEPARATOR);
  close_multiple_tabs_menu_model_->AddItem(
      kCloseTabsAbove,
      l10n_util::GetStringUTF16(IDS_DAO_TAB_CONTEXT_CLOSE_TABS_ABOVE));
  close_multiple_tabs_menu_model_->AddItem(
      kCloseTabsBelow,
      l10n_util::GetStringUTF16(IDS_DAO_TAB_CONTEXT_CLOSE_TABS_BELOW));
  tab_context_menu_model_->AddSubMenu(
      kCloseMultipleTabs,
      l10n_util::GetStringUTF16(IDS_DAO_TAB_CONTEXT_CLOSE_MULTIPLE_TABS),
      close_multiple_tabs_menu_model_.get());
  tab_context_menu_model_->AddItem(
      kCloseTab, l10n_util::GetStringUTF16(IDS_DAO_TAB_CONTEXT_CLOSE_TAB));

  // Cocoa context menus hide accelerators unless each item explicitly opts in.
  for (int command_id : {kDuplicateTab, kCopyLink, kCloseTab}) {
    const std::optional<size_t> index =
        tab_context_menu_model_->GetIndexOfCommandId(command_id);
    CHECK(index.has_value());
    tab_context_menu_model_->SetForceShowAcceleratorForItemAt(*index, true);
  }

  // Get the Widget from the sidebar.
  BrowserView* browser_view = BrowserView::GetBrowserViewForBrowser(browser_);
  if (!browser_view || !browser_view->dao_sidebar()) {
    return;
  }

  views::Widget* widget = browser_view->dao_sidebar()->GetWidget();
  if (!widget) {
    return;
  }

  // Create the menu runner and show the menu.
  tab_context_menu_runner_ = std::make_unique<views::MenuRunner>(
      tab_context_menu_model_.get(),
      views::MenuRunner::HAS_MNEMONICS | views::MenuRunner::CONTEXT_MENU);

  gfx::Rect anchor_rect(gfx::Point(screen_x, screen_y), gfx::Size());
  tab_context_menu_runner_->RunMenuAt(widget, nullptr, anchor_rect,
                                      views::MenuAnchorPosition::kTopLeft,
                                      ui::mojom::MenuSourceType::kMouse);
}

void DaoSidebarUIHandler::HandlePinTab(const base::ListValue& args) {
  if (args.empty()) {
    return;
  }

  const int index = ResolveDraggedTabIndex(
      browser_, args[0].GetIfInt().value_or(-1),
      args.size() > 2 && args[2].is_string() ? args[2].GetString()
                                             : std::string());
  PinTabAtIndex(index, args.size() > 1 ? args[1].GetIfInt().value_or(-1) : -1);
}

void DaoSidebarUIHandler::HandleUnpinPinnedItem(const base::ListValue& args) {
  if (args.empty()) {
    return;
  }

  const std::string* id = args[0].GetIfString();
  if (!id) {
    return;
  }

  UnpinPinnedItemById(*id, args.size() > 1 ? args[1].GetIfInt().value_or(-1)
                                           : -1);
}

void DaoSidebarUIHandler::HandleActivateOrOpenPinnedItem(
    const base::ListValue& args) {
  if (args.empty()) {
    return;
  }

  const std::string* id = args[0].GetIfString();
  if (!id) {
    return;
  }

  ActivateOrOpenPinnedItem(*id);
}

void DaoSidebarUIHandler::HandleClosePinnedItemTab(
    const base::ListValue& args) {
  if (args.empty()) {
    return;
  }

  const std::string* id = args[0].GetIfString();
  if (!id) {
    return;
  }

  ClosePinnedItemTab(*id);
}

void DaoSidebarUIHandler::HandleMovePinnedItem(const base::ListValue& args) {
  if (args.size() < 2) {
    return;
  }

  const std::string* id = args[0].GetIfString();
  if (!id) {
    return;
  }

  MovePinnedItem(*id, args[1].GetIfInt().value_or(-1));
}

void DaoSidebarUIHandler::HandleShowPinnedItemContextMenu(
    const base::ListValue& args) {
  if (!browser_ || args.size() < 3) {
    return;
  }

  const std::string* id = args[0].GetIfString();
  if (!id) {
    return;
  }

  const DaoPinnedTabItem* item = pinned_tab_model_.FindById(*id);
  if (!item) {
    return;
  }

  int screen_x = args[1].GetIfInt().value_or(0);
  int screen_y = args[2].GetIfInt().value_or(0);
  bool is_open = FindOpenPinnedTabForItem(*item).first != nullptr;

  BrowserView* browser_view = BrowserView::GetBrowserViewForBrowser(browser_);
  if (!browser_view || !browser_view->dao_sidebar()) {
    return;
  }

  views::Widget* widget = browser_view->dao_sidebar()->GetWidget();
  if (!widget) {
    return;
  }

  context_menu_tab_index_ = -1;
  context_menu_pinned_item_id_ = *id;
  context_menu_folder_id_.clear();
  folder_tab_indices_.clear();
  visual_tab_order_.clear();

  tab_context_menu_model_ = std::make_unique<ui::SimpleMenuModel>(this);
  if (is_open) {
    tab_context_menu_model_->AddItem(
        kPinnedCloseTab,
        l10n_util::GetStringUTF16(IDS_DAO_PINNED_TAB_CONTEXT_CLOSE_TAB));
  } else {
    tab_context_menu_model_->AddItem(
        kPinnedOpen,
        l10n_util::GetStringUTF16(IDS_DAO_PINNED_TAB_CONTEXT_OPEN));
  }
  tab_context_menu_model_->AddItem(
      kPinnedUnpin,
      l10n_util::GetStringUTF16(IDS_DAO_PINNED_TAB_CONTEXT_UNPIN));
  tab_context_menu_model_->AddItem(
      kPinnedCopyLink,
      l10n_util::GetStringUTF16(IDS_DAO_PINNED_TAB_CONTEXT_COPY_LINK));

  tab_context_menu_runner_ = std::make_unique<views::MenuRunner>(
      tab_context_menu_model_.get(),
      views::MenuRunner::HAS_MNEMONICS | views::MenuRunner::CONTEXT_MENU);

  gfx::Rect anchor_rect(gfx::Point(screen_x, screen_y), gfx::Size());
  tab_context_menu_runner_->RunMenuAt(widget, nullptr, anchor_rect,
                                      views::MenuAnchorPosition::kTopLeft,
                                      ui::mojom::MenuSourceType::kMouse);
}

void DaoSidebarUIHandler::HandleShowFolderContextMenu(
    const base::ListValue& args) {
  if (!browser_ || args.size() < 3 || !args[0].is_string() ||
      !args[1].is_int() || !args[2].is_int()) {
    return;
  }

  const std::string* folder_id = args[0].GetIfString();
  if (!folder_id || folder_id->empty()) {
    return;
  }

  const int screen_x = args[1].GetInt();
  const int screen_y = args[2].GetInt();

  BrowserView* browser_view = BrowserView::GetBrowserViewForBrowser(browser_);
  if (!browser_view || !browser_view->dao_sidebar()) {
    return;
  }

  views::Widget* widget = browser_view->dao_sidebar()->GetWidget();
  if (!widget) {
    return;
  }

  context_menu_tab_index_ = -1;
  context_menu_pinned_item_id_.clear();
  context_menu_folder_id_ = *folder_id;
  folder_tab_indices_.clear();
  visual_tab_order_.clear();

  tab_context_menu_model_ = std::make_unique<ui::SimpleMenuModel>(this);
  tab_context_menu_model_->AddItem(
      kFolderRename,
      l10n_util::GetStringUTF16(IDS_DAO_FOLDER_CONTEXT_RENAME));
  tab_context_menu_model_->AddItem(
      kFolderUnfolder,
      l10n_util::GetStringUTF16(IDS_DAO_FOLDER_CONTEXT_UNFOLDER));
  tab_context_menu_model_->AddItem(
      kFolderDelete,
      l10n_util::GetStringUTF16(IDS_DAO_FOLDER_CONTEXT_DELETE));

  tab_context_menu_runner_ = std::make_unique<views::MenuRunner>(
      tab_context_menu_model_.get(),
      views::MenuRunner::HAS_MNEMONICS | views::MenuRunner::CONTEXT_MENU);

  gfx::Rect anchor_rect(gfx::Point(screen_x, screen_y), gfx::Size());
  tab_context_menu_runner_->RunMenuAt(widget, nullptr, anchor_rect,
                                      views::MenuAnchorPosition::kTopLeft,
                                      ui::mojom::MenuSourceType::kMouse);
}

void DaoSidebarUIHandler::HandleShowDeleteFolderDialog(
    const base::ListValue& args) {
  if (args.empty() || !args[0].is_string()) {
    return;
  }
  const std::string& folder_id = args[0].GetString();
  if (folder_id.empty()) {
    return;
  }
  ShowDeleteFolderDialog(folder_id);
}

void DaoSidebarUIHandler::HandleShowTabTooltip(const base::ListValue& args) {
  if (!browser_ || args.size() < 3) {
    return;
  }
  int screen_x = args[0].GetIfInt().value_or(0);
  int screen_y = args[1].GetIfInt().value_or(0);
  const std::string* title_str = args[2].GetIfString();
  if (!title_str) {
    return;
  }

  BrowserView* bv = BrowserView::GetBrowserViewForBrowser(browser_);
  if (!bv || !bv->dao_tab_tooltip()) {
    return;
  }

  // The snapshot preview shown on hover already carries the title.
  if (bv->dao_tab_tooltip()->has_preview()) {
    return;
  }

  // Convert screen coordinates to BrowserView coordinates.
  gfx::Point anchor(screen_x, screen_y);
  views::View::ConvertPointFromScreen(bv, &anchor);

  bv->dao_tab_tooltip()->ShowTooltip(base::UTF8ToUTF16(*title_str), anchor);
  bv->InvalidateLayout();
}

void DaoSidebarUIHandler::HandleShowTabPreview(const base::ListValue& args) {
  if (!browser_ || args.size() != 4 ||
      !dao::IsTabHoverPreviewEnabled(browser_->GetProfile())) {
    return;
  }
  const std::optional<int> screen_x = args[0].GetIfInt();
  const std::optional<int> screen_y = args[1].GetIfInt();
  const std::string* title = args[2].GetIfString();
  const std::optional<int> index = args[3].GetIfInt();
  if (!screen_x || !screen_y || !title || !index) {
    return;
  }

  BrowserView* bv = BrowserView::GetBrowserViewForBrowser(browser_);
  if (!bv || !bv->dao_tab_tooltip()) {
    return;
  }
  const gfx::ImageSkia preview =
      GetTabHoverPreview(browser_->tab_strip_model(), *index);
  if (preview.isNull()) {
    return;
  }

  gfx::Point anchor(*screen_x, *screen_y);
  views::View::ConvertPointFromScreen(bv, &anchor);
  bv->dao_tab_tooltip()->ShowTooltip(base::UTF8ToUTF16(*title), anchor,
                                     preview);
  bv->InvalidateLayout();
}

void DaoSidebarUIHandler::HandleShowDownloadTooltip(
    const base::ListValue& args) {
  if (!browser_ || args.size() != 5) {
    return;
  }
  const std::optional<int> screen_x = args[0].GetIfInt();
  const std::optional<int> screen_y = args[1].GetIfInt();
  const std::string* title = args[2].GetIfString();
  const std::string* size_detail = args[3].GetIfString();
  const std::string* status_detail = args[4].GetIfString();
  if (!screen_x || !screen_y || !title || !size_detail || !status_detail) {
    return;
  }

  BrowserView* bv = BrowserView::GetBrowserViewForBrowser(browser_);
  if (!bv || !bv->dao_tab_tooltip()) {
    return;
  }

  gfx::Point anchor(*screen_x, *screen_y);
  views::View::ConvertPointFromScreen(bv, &anchor);
  std::vector<std::u16string> details;
  if (!size_detail->empty()) {
    details.push_back(base::UTF8ToUTF16(*size_detail));
  }
  if (!status_detail->empty()) {
    details.push_back(base::UTF8ToUTF16(*status_detail));
  }
  bv->dao_tab_tooltip()->ShowDetailedTooltip(
      base::UTF8ToUTF16(*title), details, anchor);
  bv->InvalidateLayout();
}

void DaoSidebarUIHandler::HandleHideTabTooltip(const base::ListValue& args) {
  if (!browser_) {
    return;
  }
  BrowserView* bv = BrowserView::GetBrowserViewForBrowser(browser_);
  if (!bv || !bv->dao_tab_tooltip()) {
    return;
  }
  bv->dao_tab_tooltip()->HideTooltip();
}

void DaoSidebarUIHandler::SyncMediaSessionObservers() {
  TabStripModel* model = browser_->tab_strip_model();
  std::set<std::string> live_ids;
  for (int i = 0; i < model->count(); ++i) {
    content::WebContents* contents = model->GetWebContentsAt(i);
    const std::string id = GetSidebarTabId(contents);
    live_ids.insert(id);
    auto [it, inserted] = media_tabs_.try_emplace(id);
    MediaTabState& tab = it->second;
    if (!inserted && tab.contents.get() == contents) {
      continue;
    }
    if (!inserted) {
      media_session_observers_.Remove(tab.receiver_id);
      tab = MediaTabState();
      // A replacement WebContents must qualify as a new media source.
      if (media_widget_tab_id_ == id) {
        media_widget_tab_id_.clear();
      }
    }
    tab.contents = contents->GetWeakPtr();
    tab.playback_observer = std::make_unique<MediaPlaybackObserver>(this, &tab);
    // Observe silent starts as well as audible ones, including future playback.
    content::MediaSession* session = content::MediaSession::Get(contents);
    UpdateMediaSessionPosition(tab, session->GetMediaSessionPosition());
    UpdateMediaSessionInfo(tab, session->GetMediaSessionInfoSync());
    mojo::PendingRemote<media_session::mojom::MediaSessionObserver> observer;
    tab.receiver_id = media_session_observers_.Add(
        this, observer.InitWithNewPipeAndPassReceiver(), id);
    session->AddObserver(std::move(observer));
  }
  for (auto it = media_tabs_.begin(); it != media_tabs_.end();) {
    if (live_ids.contains(it->first)) {
      ++it;
      continue;
    }
    media_session_observers_.Remove(it->second.receiver_id);
    it = media_tabs_.erase(it);
  }
}

void DaoSidebarUIHandler::UpdateMediaSessionInfo(
    MediaTabState& tab,
    media_session::mojom::MediaSessionInfoPtr info) {
  const bool has_session =
      !tab.ended && info && info->is_controllable &&
      info->state !=
          media_session::mojom::MediaSessionInfo::SessionState::kInactive;
  if (has_session && info->playback_state ==
                         media_session::mojom::MediaPlaybackState::kPlaying) {
    if (tab.playing_since.is_null()) {
      tab.playing_since = base::TimeTicks::Now();
    }
  } else {
    tab.playing_since = base::TimeTicks();
  }
  if (!tab.muted_playback &&
      (!info ||
       info->state ==
           media_session::mojom::MediaSessionInfo::SessionState::kInactive)) {
    tab.dismissed = false;
  }
  tab.info = std::move(info);
}

void DaoSidebarUIHandler::UpdateMediaSessionPosition(
    MediaTabState& tab,
    const std::optional<media_session::MediaPosition>& position) {
  if (position && position->end_of_media()) {
    tab.ended = true;
  }
  if (tab.ended) {
    tab.dismissed = false;
  }
  UpdateMediaSessionInfo(tab, std::move(tab.info));
}

void DaoSidebarUIHandler::PushMediaPlaybackState() {
  DaoResourceUsageMonitor::Get()->RefreshReminders();
  RefreshResourceReminder();
  if (!browser_ || !IsJavascriptAllowed()) {
    return;
  }
  SyncMediaSessionObservers();
  media_widget_timer_.Stop();
  TabStripModel* model = browser_->tab_strip_model();
  const base::TimeTicks now = base::TimeTicks::Now();
  std::optional<base::TimeDelta> next_update;
  auto current = media_tabs_.find(media_widget_tab_id_);
  bool keep_current = false;
  if (current != media_tabs_.end() && !current->second.dismissed &&
      current->second.contents.get() != model->GetActiveWebContents()) {
    const auto& info = current->second.info;
    if (!current->second.ended &&
        (current->second.muted_playback ||
         (info && info->is_controllable &&
          info->state !=
              media_session::mojom::MediaSessionInfo::SessionState::kInactive))) {
      keep_current = true;
      media_inactive_since_ = base::TimeTicks();
    } else {
      if (media_inactive_since_.is_null()) {
        media_inactive_since_ = now;
      }
      const base::TimeDelta remaining =
          base::Milliseconds(500) - (now - media_inactive_since_);
      if (remaining.is_positive()) {
        keep_current = true;
        next_update = remaining;
      }
    }
  }
  if (!keep_current) {
    media_widget_tab_id_.clear();
    media_inactive_since_ = base::TimeTicks();
    for (int i = 0; i < model->count(); ++i) {
      if (i == model->active_index()) {
        continue;
      }
      const std::string id = GetSidebarTabId(model->GetWebContentsAt(i));
      const MediaTabState& tab = media_tabs_.at(id);
      if (tab.ended || tab.dismissed || tab.playing_since.is_null()) {
        continue;
      }
      // shortcut: long notification media can qualify; tune using site playback.
      const base::TimeDelta remaining =
          base::Seconds(1) - (now - tab.playing_since);
      if (!remaining.is_positive()) {
        media_widget_tab_id_ = id;
        next_update.reset();
        break;
      }
      if (!next_update || remaining < *next_update) {
        next_update = remaining;
      }
    }
  }
  if (next_update) {
    media_widget_timer_.Start(
        FROM_HERE, *next_update, this,
        &DaoSidebarUIHandler::PushMediaPlaybackState);
  }
  current = media_tabs_.find(media_widget_tab_id_);
  if (current == media_tabs_.end()) {
    base::DictValue state;
    state.Set("isPlaying", false);
    FireWebUIListener("mediaPlaybackChanged", state);
    media_widget_tab_index_ = -1;
    has_prev_action_ = false;
    has_next_action_ = false;
    return;
  }

  const MediaTabState& tab = current->second;
  content::WebContents* contents = tab.contents.get();
  media_widget_tab_index_ = model->GetIndexOfWebContents(contents);
  has_prev_action_ = tab.has_prev;
  has_next_action_ = tab.has_next;
  std::string source_title = std::string(contents->GetVisibleURL().host());
  if (source_title.starts_with("www.")) {
    source_title = source_title.substr(4);
  }
  base::DictValue state;
  const auto playback = tab.muted_playback.value_or(
      tab.info ? tab.info->playback_state
               : media_session::mojom::MediaPlaybackState::kPaused);
  state.Set("isPlaying",
            !tab.ended &&
                playback == media_session::mojom::MediaPlaybackState::kPlaying);
  state.Set("canPlayPause",
            !tab.ended && tab.info && tab.info->is_controllable &&
                tab.info->state != media_session::mojom::MediaSessionInfo::
                                       SessionState::kInactive);
  state.Set("tabIndex", media_widget_tab_index_);
  state.Set("title", base::UTF16ToUTF8(contents->GetTitle()));
  state.Set("sourceTitle", source_title);
  state.Set("faviconUrl", GetSidebarFavicon(contents).url);
  state.Set("isMuted", contents->IsAudioMuted());
  state.Set("hasPrev", has_prev_action_);
  state.Set("hasNext", has_next_action_);
  FireWebUIListener("mediaPlaybackChanged", state);
}

void DaoSidebarUIHandler::ResetMediaSessionObservers() {
  media_widget_timer_.Stop();
  media_session_observers_.Clear();
  media_tabs_.clear();
  media_widget_tab_id_.clear();
  media_widget_tab_index_ = -1;
  media_inactive_since_ = base::TimeTicks();
  has_prev_action_ = false;
  has_next_action_ = false;
}

void DaoSidebarUIHandler::MediaSessionInfoChanged(
    media_session::mojom::MediaSessionInfoPtr info) {
  auto it = media_tabs_.find(media_session_observers_.current_context());
  if (it == media_tabs_.end()) {
    return;
  }
  UpdateMediaSessionInfo(it->second, std::move(info));
  PushMediaPlaybackState();
}

void DaoSidebarUIHandler::MediaSessionActionsChanged(
    const std::vector<media_session::mojom::MediaSessionAction>& actions) {
  auto it = media_tabs_.find(media_session_observers_.current_context());
  if (it == media_tabs_.end()) {
    return;
  }
  using Action = media_session::mojom::MediaSessionAction;
  it->second.has_prev =
      std::ranges::find(actions, Action::kPreviousTrack) != actions.end();
  it->second.has_next =
      std::ranges::find(actions, Action::kNextTrack) != actions.end();
  PushMediaPlaybackState();
}

void DaoSidebarUIHandler::MediaSessionPositionChanged(
    const std::optional<media_session::MediaPosition>& position) {
  auto it = media_tabs_.find(media_session_observers_.current_context());
  if (it == media_tabs_.end()) {
    return;
  }
  UpdateMediaSessionPosition(it->second, position);
  PushMediaPlaybackState();
}

void DaoSidebarUIHandler::HandleMediaPlayPause(const base::ListValue& args) {
  if (!browser_ || media_widget_tab_index_ < 0) {
    return;
  }
  TabStripModel* model = browser_->tab_strip_model();
  if (media_widget_tab_index_ >= model->count()) {
    return;
  }
  content::WebContents* contents =
      model->GetWebContentsAt(media_widget_tab_index_);
  if (!contents) {
    return;
  }

  content::MediaSession* session = content::MediaSession::GetIfExists(contents);
  if (!session) {
    return;
  }

  const auto info = session->GetMediaSessionInfoSync();
  if (!info || !info->is_controllable) {
    return;
  }
  if (info->playback_state ==
      media_session::mojom::MediaPlaybackState::kPlaying) {
    session->Suspend(content::MediaSession::SuspendType::kUI);
  } else {
    session->Resume(content::MediaSession::SuspendType::kUI);
  }
}

void DaoSidebarUIHandler::HandleMediaPrevious(const base::ListValue& args) {
  if (!browser_ || media_widget_tab_index_ < 0 || !has_prev_action_) {
    return;
  }
  TabStripModel* model = browser_->tab_strip_model();
  if (media_widget_tab_index_ >= model->count()) {
    return;
  }
  content::WebContents* contents =
      model->GetWebContentsAt(media_widget_tab_index_);
  if (!contents) {
    return;
  }
  content::MediaSession* session = content::MediaSession::GetIfExists(contents);
  if (session) {
    session->PreviousTrack();
  }
}

void DaoSidebarUIHandler::HandleMediaNext(const base::ListValue& args) {
  if (!browser_ || media_widget_tab_index_ < 0 || !has_next_action_) {
    return;
  }
  TabStripModel* model = browser_->tab_strip_model();
  if (media_widget_tab_index_ >= model->count()) {
    return;
  }
  content::WebContents* contents =
      model->GetWebContentsAt(media_widget_tab_index_);
  if (!contents) {
    return;
  }
  content::MediaSession* session = content::MediaSession::GetIfExists(contents);
  if (session) {
    session->NextTrack();
  }
}

void DaoSidebarUIHandler::HandleMediaDismiss(const base::ListValue& args) {
  auto it = media_tabs_.find(media_widget_tab_id_);
  if (it != media_tabs_.end()) {
    it->second.dismissed = true;
  }
  media_widget_timer_.Stop();
  media_widget_tab_id_.clear();
  media_widget_tab_index_ = -1;
  media_inactive_since_ = base::TimeTicks();
  base::DictValue state;
  state.Set("isPlaying", false);
  FireWebUIListener("mediaPlaybackChanged", state);
}

void DaoSidebarUIHandler::HandleMediaPictureInPicture(
    const base::ListValue& args) {
  content::WebContents* contents =
      GetWebContentsAt(browser_, media_widget_tab_index_);
  if (!contents) {
    return;
  }

  if (DaoPipInterceptor::ShouldIntercept(contents)) {
    auto* pip_interceptor = DaoPipInterceptor::FromWebContents(contents);
    if (pip_interceptor) {
      pip_interceptor->TriggerDocumentPip(
          base::BindOnce(&DaoSidebarUIHandler::OnMediaDocumentPipResult,
                         weak_factory_.GetWeakPtr(),
                         media_widget_tab_index_));
      return;
    }
  }

  EnterMediaPictureInPicture(contents);
}

void DaoSidebarUIHandler::OnMediaDocumentPipResult(int tab_index,
                                                   bool success) {
  if (success) {
    return;
  }

  EnterMediaPictureInPicture(GetWebContentsAt(browser_, tab_index));
}

void DaoSidebarUIHandler::HandleMediaActivateTab(const base::ListValue& args) {
  if (!browser_ || media_widget_tab_index_ < 0) {
    return;
  }
  TabStripModel* model = browser_->tab_strip_model();
  if (media_widget_tab_index_ >= model->count()) {
    return;
  }
  model->ActivateTabAt(media_widget_tab_index_);
}

void DaoSidebarUIHandler::HandleShowSidebarContextMenu(
    const base::ListValue& args) {
  if (!browser_ || args.size() < 2) {
    return;
  }
  int screen_x = args[0].GetIfInt().value_or(0);
  int screen_y = args[1].GetIfInt().value_or(0);

  context_menu_tab_index_ = -1;
  context_menu_pinned_item_id_.clear();
  context_menu_folder_id_.clear();

  tab_context_menu_model_ = std::make_unique<ui::SimpleMenuModel>(this);
  tab_context_menu_model_->AddItem(
      kCloseDuplicateTabs,
      l10n_util::GetStringUTF16(
          IDS_DAO_TAB_CONTEXT_CLOSE_DUPLICATE_TABS));
  tab_context_menu_model_->AddItem(
      kMoveStaleTabsToFolder,
      l10n_util::GetStringUTF16(IDS_DAO_SIDEBAR_CONTEXT_MOVE_STALE_TABS));
  if (!browser_->GetProfile()->IsOffTheRecord() &&
      !browser_->GetProfile()->IsGuestSession() &&
      IsDaoTabClassificationConfigured(browser_->GetProfile()->GetPrefs())) {
    tab_context_menu_model_->AddItem(
        kClassifyTabs, l10n_util::GetStringUTF16(IDS_DAO_CLASSIFY_TABS));
    if (context_menu_tab_index_ >= 0) {
      tab_context_menu_model_->AddItem(
          kClassifyTabsBelow,
          l10n_util::GetStringUTF16(IDS_DAO_CLASSIFY_TABS_BELOW));
    }
  }
#if DCHECK_IS_ON()
  tab_context_menu_model_->AddItem(kInspectSidebar, u"Inspect");
#endif

  if (tab_context_menu_model_->GetItemCount() == 0) {
    return;
  }

  BrowserView* browser_view = BrowserView::GetBrowserViewForBrowser(browser_);
  if (!browser_view || !browser_view->dao_sidebar()) {
    return;
  }

  views::Widget* widget = browser_view->dao_sidebar()->GetWidget();
  if (!widget) {
    return;
  }

  tab_context_menu_runner_ = std::make_unique<views::MenuRunner>(
      tab_context_menu_model_.get(),
      views::MenuRunner::HAS_MNEMONICS | views::MenuRunner::CONTEXT_MENU);

  gfx::Rect anchor_rect(gfx::Point(screen_x, screen_y), gfx::Size());
  tab_context_menu_runner_->RunMenuAt(widget, nullptr, anchor_rect,
                                      views::MenuAnchorPosition::kTopLeft,
                                      ui::mojom::MenuSourceType::kMouse);
}

int DaoSidebarUIHandler::FindVisualPosition(int tab_index) const {
  auto it =
      std::find(visual_tab_order_.begin(), visual_tab_order_.end(), tab_index);
  if (it == visual_tab_order_.end()) {
    return -1;
  }
  return static_cast<int>(std::distance(visual_tab_order_.begin(), it));
}

void DaoSidebarUIHandler::CloseTabsInVisualRange(int from, int to) {
  std::vector<int> to_close;
  int end = std::min(to, static_cast<int>(visual_tab_order_.size()));
  for (int i = from; i < end; ++i) {
    int idx = visual_tab_order_[i];
    if (idx != context_menu_tab_index_ &&
        folder_tab_indices_.find(idx) == folder_tab_indices_.end()) {
      to_close.push_back(idx);
    }
  }
  CloseTabsWithUndo(std::move(to_close), IDS_DAO_CLOSED_TABS_TOAST);
}

int DaoSidebarUIHandler::CloseTabsById(const base::ListValue& tab_ids) {
  if (!browser_) {
    return 0;
  }

  std::set<std::string> requested_ids;
  for (const base::Value& value : tab_ids) {
    const std::string* tab_id = value.GetIfString();
    if (tab_id) {
      requested_ids.insert(*tab_id);
    }
  }

  TabStripModel* model = browser_->tab_strip_model();
  std::vector<int> indices;
  for (int i = 0; i < model->count(); ++i) {
    if (requested_ids.contains(
            GetSidebarTabId(model->GetWebContentsAt(i)))) {
      indices.push_back(i);
    }
  }
  for (auto it = indices.rbegin(); it != indices.rend(); ++it) {
    model->CloseWebContentsAt(*it, TabCloseTypes::CLOSE_USER_GESTURE);
  }
  return static_cast<int>(indices.size());
}

views::Widget* DaoSidebarUIHandler::ShowDeleteFolderDialog(
    const std::string& folder_id) {
  if (!browser_ || folder_id.empty()) {
    return nullptr;
  }

  auto dialog = std::make_unique<DeleteFolderDialog>(base::BindOnce(
      &DaoSidebarUIHandler::OnDeleteFolderDialogAccepted,
      weak_factory_.GetWeakPtr(), folder_id));

  views::Widget* widget =
      constrained_window::CreateBrowserModalDialogViews(
          std::move(dialog), browser_->GetWindow()->GetNativeWindow());
  widget->Show();
  return widget;
}

void DaoSidebarUIHandler::OnDeleteFolderDialogAccepted(
    std::string folder_id) {
  if (!IsJavascriptAllowed()) {
    return;
  }
  FireWebUIListener("folderContextMenuCommand",
                    base::Value(std::move(folder_id)),
                    base::Value("deleteConfirmed"));
}

int DaoSidebarUIHandler::CountDuplicateTabsToClose() const {
  if (!browser_) {
    return 0;
  }

  TabStripModel* model = browser_->tab_strip_model();
  std::map<std::string, int> kept_index_by_url;
  int duplicate_count = 0;
  for (int i = 0; i < model->count(); ++i) {
    content::WebContents* contents = model->GetWebContentsAt(i);
    if (!contents) {
      continue;
    }

    const std::string url = contents->GetVisibleURL().spec();
    if (url.empty()) {
      continue;
    }

    auto [it, inserted] = kept_index_by_url.emplace(url, i);
    if (inserted) {
      continue;
    }

    content::WebContents* kept_contents =
        model->GetWebContentsAt(it->second);
    if (ShouldPreferDuplicateTab(contents, i, kept_contents, it->second,
                                 model->active_index())) {
      it->second = i;
    }
    ++duplicate_count;
  }
  return duplicate_count;
}

int DaoSidebarUIHandler::CloseDuplicateTabs() {
  if (!browser_ || !batch_tab_close_observers_.empty()) {
    return 0;
  }

  TabStripModel* model = browser_->tab_strip_model();
  std::map<std::string, int> kept_index_by_url;
  std::set<int> duplicate_indices;
  for (int i = 0; i < model->count(); ++i) {
    content::WebContents* contents = model->GetWebContentsAt(i);
    if (!contents) {
      continue;
    }

    const std::string url = contents->GetVisibleURL().spec();
    if (url.empty()) {
      continue;
    }

    auto [it, inserted] = kept_index_by_url.emplace(url, i);
    if (inserted) {
      continue;
    }

    content::WebContents* kept_contents =
        model->GetWebContentsAt(it->second);
    if (ShouldPreferDuplicateTab(contents, i, kept_contents, it->second,
                                 model->active_index())) {
      duplicate_indices.insert(it->second);
      it->second = i;
    } else {
      duplicate_indices.insert(i);
    }
  }

  return CloseTabsWithUndo(
      std::vector<int>(duplicate_indices.begin(), duplicate_indices.end()),
      IDS_DAO_CLOSED_DUPLICATE_TABS_TOAST);
}

int DaoSidebarUIHandler::CloseTabsWithUndo(std::vector<int> indices,
                                         int message_id) {
  if (!browser_ || indices.empty() || !batch_tab_close_observers_.empty()) {
    return 0;
  }
  auto* model = browser_->tab_strip_model();
  auto* browser_view = BrowserView::GetBrowserViewForBrowser(browser_);
  if (browser_view && browser_view->dao_toast()) {
    browser_view->dao_toast()->HideToast();
  }
  const std::string active_tab_id = GetSidebarTabId(model->GetActiveWebContents());
  std::sort(indices.begin(), indices.end(), std::greater<int>());

  // Keep in-memory session snapshots so undo also works in private windows and
  // for batches larger than Chromium's recently-closed history limit.
  // Post completion so observers outlive their notification callbacks.
  auto on_closed =
      base::BarrierCallback<std::unique_ptr<sessions::tab_restore::Tab>>(
          indices.size(), base::BindPostTaskToCurrentDefault(base::BindOnce(
                              &DaoSidebarUIHandler::OnBatchTabsClosed,
                              weak_factory_.GetWeakPtr(), message_id,
                              active_tab_id)));
  for (int index : indices) {
    if (model->IsTabClosable(model->GetTabAtIndex(index))) {
      batch_tab_close_observers_.push_back(
          std::make_unique<BatchTabCloseObserver>(
              model->GetWebContentsAt(index), index, model->IsTabPinned(index),
              on_closed));
    } else {
      on_closed.Run(nullptr);
    }
    model->CloseWebContentsAt(index, TabCloseTypes::CLOSE_USER_GESTURE);
  }
  return static_cast<int>(indices.size());
}

void DaoSidebarUIHandler::OnBatchTabsClosed(
    int message_id,
    std::string active_tab_id,
    std::vector<std::unique_ptr<sessions::tab_restore::Tab>> closed) {
  batch_tab_close_observers_.clear();
  if (!browser_ || browser_->capabilities()->IsAttemptingToCloseBrowser()) {
    return;
  }
  std::erase(closed, nullptr);
  auto* browser_view = BrowserView::GetBrowserViewForBrowser(browser_);
  if (!browser_view || !browser_view->dao_toast()) {
    return;
  }
  const auto message = l10n_util::GetPluralStringFUTF16(
      message_id, static_cast<int>(closed.size()));
  if (closed.empty()) {
    browser_view->dao_toast()->ShowToast(message);
  } else {
    browser_view->dao_toast()->ShowToast(
        message, l10n_util::GetStringUTF16(IDS_DAO_UNDO_TAB_CLOSE),
        base::BindOnce(&DaoSidebarUIHandler::UndoBatchTabClose,
                       weak_factory_.GetWeakPtr(), std::move(active_tab_id),
                       std::move(closed)));
  }
  browser_view->InvalidateLayout();
}

void DaoSidebarUIHandler::UndoBatchTabClose(
    std::string active_tab_id,
    std::vector<std::unique_ptr<sessions::tab_restore::Tab>> closed) {
  if (!browser_ || browser_->capabilities()->IsAttemptingToCloseBrowser()) {
    return;
  }
  auto* model = browser_->tab_strip_model();
  std::set<std::string> open_ids;
  for (int i = 0; i < model->count(); ++i) {
    open_ids.insert(GetSidebarTabId(model->GetWebContentsAt(i)));
  }
  std::sort(closed.begin(), closed.end(), [](const auto& a, const auto& b) {
    return a->tabstrip_index < b->tabstrip_index;
  });
  for (const auto& tab : closed) {
    const std::string& id = tab->extra_data.at(kSidebarTabIdentitySessionKey);
    if (open_ids.contains(id)) {
      continue;
    }
    auto* platform_data = static_cast<sessions::ContentPlatformSpecificTabData*>(
        tab->platform_data.get());
    chrome::AddRestoredTab(
        browser_, tab->navigations, std::min(tab->tabstrip_index, model->count()),
        tab->normalized_navigation_index(), tab->extension_app_id, std::nullopt,
        id == active_tab_id, tab->pinned, base::TimeTicks(), base::Time(),
        platform_data->session_storage_namespace(), tab->user_agent_override,
        tab->extra_data, /*from_session_restore=*/false,
        /*is_active_browser=*/std::nullopt);
  }
}

void DaoSidebarUIHandler::ClearContextMenuState() {
  context_menu_tab_index_ = -1;
  context_menu_tab_id_.clear();
  context_menu_classification_tab_ids_.clear();
  context_menu_pinned_item_id_.clear();
  context_menu_folder_id_.clear();
  folder_tab_indices_.clear();
  visual_tab_order_.clear();
}

bool DaoSidebarUIHandler::IsCommandIdEnabled(int command_id) const {
  if (!browser_) {
    return false;
  }
  if (command_id == kClassifyTabs || command_id == kClassifyTabsBelow) {
    return !classification_in_progress_ &&
           !browser_->GetProfile()->IsOffTheRecord() &&
           !browser_->GetProfile()->IsGuestSession() &&
           IsDaoTabClassificationConfigured(browser_->GetProfile()->GetPrefs()) &&
           (command_id == kClassifyTabs ||
            ResolveDraggedTabIndex(browser_, -1, context_menu_tab_id_) >= 0);
  }
  if (command_id == kMoveTabToTop) {
    const int index =
        ResolveDraggedTabIndex(browser_, -1, context_menu_tab_id_);
    return index >= 0 && !browser_->tab_strip_model()->IsTabPinned(index);
  }
  if (command_id == kMoveTabToNewWindow) {
    const int index =
        ResolveDraggedTabIndex(browser_, -1, context_menu_tab_id_);
    return index >= 0 && chrome::CanMoveTabsToNewWindow(browser_, {index});
  }
  if (command_id == kInspectSidebar) {
    return true;
  }
  if (command_id == kMoveStaleTabsToFolder) {
    return true;
  }
  if ((command_id == kCloseDuplicateTabs || command_id == kCloseOtherTabs ||
       command_id == kCloseTabsAbove || command_id == kCloseTabsBelow) &&
      !batch_tab_close_observers_.empty()) {
    return false;
  }
  if (command_id == kCloseDuplicateTabs) {
    return CountDuplicateTabsToClose() > 0;
  }
  if (command_id == kFolderRename || command_id == kFolderUnfolder ||
      command_id == kFolderDelete) {
    return !context_menu_folder_id_.empty();
  }
  if (command_id == kPinnedOpen || command_id == kPinnedUnpin ||
      command_id == kPinnedCloseTab || command_id == kPinnedCopyLink) {
    const DaoPinnedTabItem* item =
        pinned_tab_model_.FindById(context_menu_pinned_item_id_);
    if (!item) {
      return false;
    }

    switch (command_id) {
      case kPinnedOpen:
        return FindOpenPinnedTabForItem(*item).first == nullptr &&
               GURL(item->url).is_valid();
      case kPinnedCloseTab:
        return FindOpenPinnedTabForItem(*item).first != nullptr;
      case kPinnedUnpin:
      case kPinnedCopyLink:
        return true;
      default:
        return false;
    }
  }

  TabStripModel* model = browser_->tab_strip_model();
  if (context_menu_tab_index_ < 0 ||
      context_menu_tab_index_ >= model->count()) {
    return false;
  }

  int visual_pos = FindVisualPosition(context_menu_tab_index_);
  int total = static_cast<int>(visual_tab_order_.size());

  // Helper: count closable tabs in a visual range.
  auto countClosable = [&](int from, int to) -> int {
    int count = 0;
    int end = std::min(to, total);
    for (int i = from; i < end; ++i) {
      int idx = visual_tab_order_[i];
      if (idx != context_menu_tab_index_ &&
          folder_tab_indices_.find(idx) == folder_tab_indices_.end()) {
        count++;
      }
    }
    return count;
  };

  switch (command_id) {
    case kDuplicateTab:
      return chrome::CanDuplicateTabAt(browser_, context_menu_tab_index_);
    case kPinTab:
      return !model->IsTabPinned(context_menu_tab_index_);
    case kMoveStaleTabsToFolder:
      return true;
    case kCopyLink:
    case kCopyTabId:
    case kToggleMute:
    case kCloseTab:
    case kOrganizeTabs:
    case kCloseMultipleTabs:
      return true;
    case kCloseDuplicateTabs:
      return CountDuplicateTabsToClose() > 0;
    case kCloseOtherTabs:
      return countClosable(0, total) > 0;
    case kCloseTabsAbove:
      return visual_pos > 0 && countClosable(0, visual_pos) > 0;
    case kCloseTabsBelow:
      return visual_pos >= 0 && countClosable(visual_pos + 1, total) > 0;
    default:
      return false;
  }
}

bool DaoSidebarUIHandler::GetAcceleratorForCommandId(
    int command_id,
    ui::Accelerator* accelerator) const {
  int browser_command = 0;
  switch (command_id) {
    case kDuplicateTab:
      browser_command = IDC_DAO_DUPLICATE_TAB;
      break;
    case kCopyLink:
      browser_command = IDC_DAO_COPY_URL;
      break;
    case kCloseTab:
      browser_command = IDC_CLOSE_TAB;
      break;
    default:
      return false;
  }

  ui::AcceleratorProvider* provider =
      AcceleratorProviderForBrowser(browser_);
#if BUILDFLAG(IS_WIN)
  // Dao registers these on the sidebar's FocusManager, outside Chromium's
  // browser-command accelerator table.
  if (browser_command == IDC_DAO_DUPLICATE_TAB) {
    *accelerator = ui::Accelerator(ui::VKEY_D, ui::EF_CONTROL_DOWN);
    return true;
  }
  if (browser_command == IDC_DAO_COPY_URL) {
    *accelerator = ui::Accelerator(
        ui::VKEY_C, ui::EF_CONTROL_DOWN | ui::EF_SHIFT_DOWN);
    return true;
  }
#endif
  return provider &&
         provider->GetAcceleratorForCommandId(browser_command, accelerator);
}

void DaoSidebarUIHandler::ExecuteCommand(int command_id, int event_flags) {
  if (!browser_) {
    return;
  }

  if (command_id == kClassifyTabs || command_id == kClassifyTabsBelow) {
    if (IsJavascriptAllowed() && IsCommandIdEnabled(command_id)) {
      FireWebUIListener(
          "classifyTabsRequested",
          base::Value(command_id == kClassifyTabsBelow ? "below" : "all"),
          context_menu_classification_tab_ids_);
    }
    ClearContextMenuState();
    return;
  }

  if (command_id == kMoveTabToTop) {
    if (IsJavascriptAllowed() && IsCommandIdEnabled(command_id)) {
      FireWebUIListener("moveTabToTopRequested",
                        base::Value(context_menu_tab_id_));
    }
    ClearContextMenuState();
    return;
  }

  if (command_id == kMoveTabToNewWindow) {
    const int index =
        ResolveDraggedTabIndex(browser_, -1, context_menu_tab_id_);
    if (index >= 0 && chrome::CanMoveTabsToNewWindow(browser_, {index})) {
      chrome::MoveTabsToNewWindow(browser_, {index});
    }
    ClearContextMenuState();
    return;
  }

  if (command_id == kMoveStaleTabsToFolder) {
    if (IsJavascriptAllowed()) {
      const int expiration_hours = browser_->GetProfile()->GetPrefs()->GetInteger(
          prefs::kDaoStaleTabExpirationHours);
      FireWebUIListener("moveStaleTabsRequested",
                        base::Value(expiration_hours));
    }
    ClearContextMenuState();
    return;
  }

  if (command_id == kCloseDuplicateTabs) {
    CloseDuplicateTabs();
    ClearContextMenuState();
    return;
  }

  if (command_id == kFolderRename || command_id == kFolderUnfolder ||
      command_id == kFolderDelete) {
    if (IsJavascriptAllowed() && !context_menu_folder_id_.empty()) {
      const char* command = command_id == kFolderRename ? "rename" :
          command_id == kFolderUnfolder ? "unfolder" : "delete";
      FireWebUIListener(
          "folderContextMenuCommand", base::Value(context_menu_folder_id_),
          base::Value(command));
    }
    ClearContextMenuState();
    return;
  }

  if (command_id == kPinnedOpen || command_id == kPinnedUnpin ||
      command_id == kPinnedCloseTab || command_id == kPinnedCopyLink) {
    const DaoPinnedTabItem* item =
        pinned_tab_model_.FindById(context_menu_pinned_item_id_);
    if (!item) {
      ClearContextMenuState();
      return;
    }

    switch (command_id) {
      case kPinnedOpen:
        ActivateOrOpenPinnedItem(item->id);
        break;
      case kPinnedUnpin:
        UnpinPinnedItemById(item->id);
        break;
      case kPinnedCloseTab:
        ClosePinnedItemTab(item->id);
        break;
      case kPinnedCopyLink: {
        ui::ScopedClipboardWriter writer(ui::ClipboardBuffer::kCopyPaste);
        writer.WriteText(base::UTF8ToUTF16(item->url));
        break;
      }
      default:
        break;
    }

    ClearContextMenuState();
    return;
  }

  if (command_id == kInspectSidebar) {
#if DCHECK_IS_ON()
    content::WebContents* sidebar_contents = web_ui()->GetWebContents();
    if (sidebar_contents) {
      DevToolsWindow::OpenDevToolsWindow(
          sidebar_contents, DevToolsOpenedByAction::kContextMenuInspect);
    }
#endif
    ClearContextMenuState();
    return;
  }

  TabStripModel* model = browser_->tab_strip_model();
  if (context_menu_tab_index_ < 0 ||
      context_menu_tab_index_ >= model->count()) {
    return;
  }

  switch (command_id) {
    case kDuplicateTab:
      dao::DuplicateTabAt(browser_, context_menu_tab_index_);
      break;

    case kPinTab:
      PinTabAtIndex(context_menu_tab_index_);
      break;

    case kCopyLink: {
      content::WebContents* contents =
          model->GetWebContentsAt(context_menu_tab_index_);
      if (contents) {
        ui::ScopedClipboardWriter writer(ui::ClipboardBuffer::kCopyPaste);
        writer.WriteText(base::UTF8ToUTF16(contents->GetVisibleURL().spec()));
        BrowserView* bv = BrowserView::GetBrowserViewForBrowser(browser_);
        if (bv && bv->dao_toast()) {
          bv->dao_toast()->ShowToast(u"Copied Current Url");
          bv->InvalidateLayout();
        }
      }
      break;
    }

    case kCopyTabId: {
      content::WebContents* contents =
          model->GetWebContentsAt(context_menu_tab_index_);
      if (contents) {
        const std::string tab_id = GetSidebarTabId(contents);
        ui::ScopedClipboardWriter writer(ui::ClipboardBuffer::kCopyPaste);
        writer.WriteText(base::UTF8ToUTF16(tab_id));
        BrowserView* browser_view =
            BrowserView::GetBrowserViewForBrowser(browser_);
        if (browser_view && browser_view->dao_toast()) {
          browser_view->dao_toast()->ShowToast(
              l10n_util::GetStringUTF16(IDS_DAO_TAB_ID_COPIED_TOAST));
          browser_view->InvalidateLayout();
        }
      }
      break;
    }

    case kToggleMute: {
      content::WebContents* contents =
          model->GetWebContentsAt(context_menu_tab_index_);
      if (contents) {
        contents->SetAudioMuted(!contents->IsAudioMuted());
      }
      break;
    }

    case kCloseTab:
      model->CloseWebContentsAt(context_menu_tab_index_,
                                TabCloseTypes::CLOSE_USER_GESTURE);
      break;

    case kCloseOtherTabs:
      CloseTabsInVisualRange(0, static_cast<int>(visual_tab_order_.size()));
      break;

    case kCloseTabsAbove: {
      int visual_pos = FindVisualPosition(context_menu_tab_index_);
      if (visual_pos > 0) {
        CloseTabsInVisualRange(0, visual_pos);
      }
      break;
    }

    case kCloseTabsBelow: {
      int visual_pos = FindVisualPosition(context_menu_tab_index_);
      if (visual_pos >= 0) {
        CloseTabsInVisualRange(visual_pos + 1,
                               static_cast<int>(visual_tab_order_.size()));
      }
      break;
    }

    default:
      break;
  }

  ClearContextMenuState();
}

void DaoSidebarUIHandler::MenuClosed(ui::SimpleMenuModel* source) {
  if (source == tab_context_menu_model_.get()) {
    ClearContextMenuState();
  }
}

// ---- DaoSidebarUI ----

DaoSidebarUI::DaoSidebarUI(content::WebUI* web_ui) : WebUIController(web_ui) {
  Profile* profile = Profile::FromWebUI(web_ui);
  content::WebUIDataSource* source =
      content::WebUIDataSource::CreateAndAdd(profile, "sidebar");

  source->AddResourcePaths(kDaoSidebarResources);
  source->SetDefaultResource(IDR_DAO_SIDEBAR_SIDEBAR_HTML);
  source->AddLocalizedString("daoClassifyTabsStarted",
                             IDS_DAO_CLASSIFY_TABS_STARTED);
  source->AddLocalizedString("daoResourceHighCpu", IDS_DAO_RESOURCE_HIGH_CPU);
  source->AddLocalizedString("daoResourceHighMemory", IDS_DAO_RESOURCE_HIGH_MEMORY);
  source->AddLocalizedString("daoResourceHighBoth", IDS_DAO_RESOURCE_HIGH_BOTH);
  source->AddLocalizedString("daoSidebarStaleTabsArchivedToast",
                             IDS_DAO_SIDEBAR_STALE_TABS_ARCHIVED_TOAST);
  source->AddLocalizedString(
      "daoSidebarNoNewStaleTabsArchivedToast",
      IDS_DAO_SIDEBAR_NO_NEW_STALE_TABS_ARCHIVED_TOAST);
  source->AddLocalizedString("daoDismissCompletedDownload",
                             IDS_DAO_DISMISS_COMPLETED_DOWNLOAD);
  source->AddLocalizedString("daoMcpControlButtonAccessibleName",
                             IDS_DAO_MCP_CONTROL_BUTTON_ACCESSIBLE_NAME);
  source->AddLocalizedString("daoCloseTab", IDS_DAO_TAB_CONTEXT_CLOSE_TAB);
  static constexpr webui::LocalizedString kAgentSpaceStrings[] = {
      {"daoAgentSpacesTitle", IDS_DAO_AGENT_SPACES_TITLE},
      {"daoAgentSpaceTabCount", IDS_DAO_AGENT_SPACE_TAB_COUNT},
      {"daoAgentSpaceStateRunning", IDS_DAO_AGENT_SPACE_STATE_RUNNING},
      {"daoAgentSpaceStateYouHaveControl",
       IDS_DAO_AGENT_SPACE_STATE_YOU_HAVE_CONTROL},
      {"daoAgentSpaceStateFinished", IDS_DAO_AGENT_SPACE_STATE_FINISHED},
      {"daoAgentSpaceStateStopped", IDS_DAO_AGENT_SPACE_STATE_STOPPED},
      {"daoAgentSpaceStateStoppedInactive",
       IDS_DAO_AGENT_SPACE_STATE_STOPPED_INACTIVE},
      {"daoAgentSpaceNeedsYou", IDS_DAO_AGENT_SPACE_NEEDS_YOU},
      {"daoAgentSpaceNeedsPermission", IDS_DAO_AGENT_SPACE_NEEDS_PERMISSION},
      {"daoAgentSpaceDialogPending", IDS_DAO_AGENT_SPACE_DIALOG_PENDING},
      {"daoAgentSpaceNeedsFile", IDS_DAO_AGENT_SPACE_NEEDS_FILE},
      {"daoAgentSpaceNeedsDevice", IDS_DAO_AGENT_SPACE_NEEDS_DEVICE},
      {"daoAgentSpaceNeedsBrowserDialog",
       IDS_DAO_AGENT_SPACE_NEEDS_BROWSER_DIALOG},
      {"daoAgentSpaceOpenWindow", IDS_DAO_AGENT_SPACE_OPEN_WINDOW},
      {"daoAgentSpaceHideWindow", IDS_DAO_AGENT_SPACE_HIDE_WINDOW},
      {"daoAgentSpaceTakeOver", IDS_DAO_AGENT_SPACE_TAKE_OVER},
      {"daoAgentSpaceHandBack", IDS_DAO_AGENT_SPACE_HAND_BACK},
      {"daoAgentSpaceStop", IDS_DAO_AGENT_SPACE_STOP},
      {"daoAgentSpaceDismiss", IDS_DAO_AGENT_SPACE_DISMISS},
      {"daoAgentSpaceDismissCompleted", IDS_DAO_AGENT_SPACE_DISMISS_COMPLETED},
      {"daoAgentSpaceFinalPages", IDS_DAO_AGENT_SPACE_FINAL_PAGES},
      {"daoAgentSpaceReopenHint", IDS_DAO_AGENT_SPACE_REOPEN_HINT},
      {"daoAgentSpaceNoSavedPages", IDS_DAO_AGENT_SPACE_NO_SAVED_PAGES},
      {"daoAgentSpaceLive", IDS_DAO_AGENT_SPACE_LIVE},
      {"daoAgentSpaceNow", IDS_DAO_AGENT_SPACE_NOW},
      {"daoAgentSpaceShowAllSteps", IDS_DAO_AGENT_SPACE_SHOW_ALL_STEPS},
      {"daoAgentSpaceShowFewerSteps", IDS_DAO_AGENT_SPACE_SHOW_FEWER_STEPS},
      {"daoAgentSpaceResolve", IDS_DAO_AGENT_SPACE_RESOLVE},
      {"daoAgentSpaceStartedBy", IDS_DAO_AGENT_SPACE_STARTED_BY},
      {"daoAgentSpaceStartedAt", IDS_DAO_AGENT_SPACE_STARTED_AT},
      {"daoAgentSpaceStepStart", IDS_DAO_AGENT_SPACE_STEP_START},
      {"daoAgentSpaceStepRead", IDS_DAO_AGENT_SPACE_STEP_READ},
      {"daoAgentSpaceStepNavigate", IDS_DAO_AGENT_SPACE_STEP_NAVIGATE},
      {"daoAgentSpaceStepAct", IDS_DAO_AGENT_SPACE_STEP_ACT},
      {"daoAgentSpaceTaskWindowLabel", IDS_DAO_AGENT_SPACE_TASK_WINDOW_LABEL},
      {"daoAgentSpaceTaskWindowAgentHint",
       IDS_DAO_AGENT_SPACE_TASK_WINDOW_AGENT_HINT},
      {"daoAgentSpaceTaskWindowUserHint",
       IDS_DAO_AGENT_SPACE_TASK_WINDOW_USER_HINT},
  };
  source->AddLocalizedStrings(kAgentSpaceStrings);
  source->UseStringsJs();

  // Allow innerHTML for Lit rendering.
  source->OverrideContentSecurityPolicy(
      network::mojom::CSPDirectiveName::TrustedTypes,
      "trusted-types default lit-html-desktop;");

  auto handler = std::make_unique<DaoSidebarUIHandler>();
  handler_ = handler.get();
  web_ui->AddMessageHandler(std::move(handler));
  auto agent_spaces_handler = std::make_unique<DaoAgentSpacesHandler>();
  agent_spaces_handler_ = agent_spaces_handler.get();
  web_ui->AddMessageHandler(std::move(agent_spaces_handler));
}

DaoSidebarUI::~DaoSidebarUI() = default;

void DaoSidebarUI::SetBrowser(BrowserWindowInterface* browser) {
  if (handler_) {
    handler_->SetBrowser(browser);
  }
  if (agent_spaces_handler_) {
    agent_spaces_handler_->SetBrowser(browser);
  }
}

}  // namespace dao
