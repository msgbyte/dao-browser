// Copyright 2026 Dao Browser Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "dao/browser/ui/views/dao_command_bar_view.h"

#include <algorithm>
#include <array>
#include <optional>
#include <utility>

#include "base/containers/span.h"
#include "base/i18n/case_conversion.h"
#include "base/memory/scoped_refptr.h"
#include "base/strings/escape.h"
#include "base/strings/strcat.h"
#include "base/strings/string_split.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/single_thread_task_runner.h"
#include "chrome/app/chrome_command_ids.h"
#include "chrome/browser/autocomplete/chrome_autocomplete_provider_client.h"
#include "chrome/browser/autocomplete/chrome_autocomplete_scheme_classifier.h"
#include "chrome/browser/autocomplete/shortcuts_backend_factory.h"
#include "chrome/browser/bookmarks/bookmark_model_factory.h"
#include "chrome/browser/favicon/favicon_service_factory.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/search_engines/template_url_service_factory.h"
#include "chrome/browser/sessions/tab_restore_service_factory.h"
#include "chrome/browser/ui/browser_commands.h"
#include "chrome/browser/ui/browser_window.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface_iterator.h"
#include "chrome/browser/ui/chrome_pages.h"
#include "chrome/browser/ui/color/chrome_color_id.h"
#include "chrome/browser/ui/navigator/browser_navigator.h"
#include "chrome/browser/ui/navigator/browser_navigator_params.h"
#include "chrome/browser/ui/omnibox/clipboard_utils.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/views/frame/browser_view.h"
#include "chrome/grit/generated_resources.h"
#include "components/bookmarks/browser/bookmark_model.h"
#include "components/favicon/content/content_favicon_util.h"
#include "components/favicon/core/favicon_service.h"
#include "components/keyed_service/core/service_access_type.h"
#include "components/omnibox/browser/autocomplete_classifier.h"
#include "components/omnibox/browser/autocomplete_controller_config.h"
#include "components/omnibox/browser/autocomplete_enums.h"
#include "components/omnibox/browser/autocomplete_input.h"
#include "components/omnibox/browser/autocomplete_match.h"
#include "components/omnibox/browser/autocomplete_match_type.h"
#include "components/omnibox/browser/autocomplete_provider.h"
#include "components/omnibox/browser/autocomplete_result.h"
#include "components/omnibox/browser/shortcuts_backend.h"
#include "components/omnibox/browser/url_prefix.h"
#include "components/omnibox/browser/vector_icons.h"
#include "components/prefs/pref_service.h"
#include "components/search_engines/template_url.h"
#include "components/search_engines/template_url_service.h"
#include "components/sessions/core/tab_restore_service.h"
#include "components/url_formatter/url_fixer.h"
#include "components/url_formatter/url_formatter.h"
#include "components/vector_icons/vector_icons.h"
#include "content/public/browser/web_contents.h"
#include "content/public/common/url_constants.h"
#include "dao/browser/agent_space/dao_agent_space_service.h"
#include "dao/browser/dao_pref_names.h"
#include "dao/browser/strings/grit/dao_strings.h"
#include "dao/browser/ui/views/dao_address_bar_view.h"
#include "dao/browser/ui/views/dao_agent_sidebar_view.h"
#include "dao/browser/ui/views/dao_colors.h"
#include "dao/browser/ui/views/dao_lucide_icons.h"
#include "dao/browser/ui/views/dao_native_util_mac.h"
#include "dao/browser/ui/views/dao_suggestion_item_view.h"
#include "dao/browser/ui/views/dao_tab_commands.h"
#include "dao/browser/ui/views/sidebar/dao_sidebar_view.h"
#include "dao/browser/ui/webui/dao_sidebar_ui.h"
#include "net/base/url_util.h"
#include "third_party/metrics_proto/omnibox_event.pb.h"
#include "third_party/metrics_proto/omnibox_focus_type.pb.h"
#include "ui/base/l10n/l10n_util.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/base/models/image_model.h"
#include "ui/compositor/layer.h"
#include "ui/events/event.h"
#include "ui/events/keycodes/keyboard_codes.h"
#include "ui/gfx/canvas.h"
#include "ui/gfx/geometry/rect_f.h"
#include "ui/gfx/image/image_skia_operations.h"
#include "ui/gfx/paint_vector_icon.h"
#include "ui/gfx/range/range.h"
#include "ui/gfx/shadow_value.h"
#include "ui/gfx/skia_paint_util.h"
#include "ui/gfx/text_utils.h"
#include "ui/views/background.h"
#include "ui/views/border.h"
#include "ui/views/controls/scroll_view.h"
#include "ui/views/controls/textfield/textfield.h"
#include "ui/views/controls/webview/webview.h"
#include "ui/views/layout/box_layout.h"
#include "url/origin.h"
#include "url/third_party/mozilla/url_parse.h"

namespace dao {

using omnibox::AutocompleteMatchType;

namespace {

constexpr int kCommandBarTextFontSize = 17;

enum class CommandAction {
  kBrowserCommand,
  kCopyCurrentLink,
  kAgentSettings,
};

struct CommandDefinition {
  int title_id;
  int aliases_id;
  const char16_t* english_title;
  const char16_t* english_aliases;
  LucideIcon icon;
  CommandAction action;
  int command_id;
  bool safe_default;
};

constexpr std::array<CommandDefinition, 8> kCommands = {{
    {IDS_DAO_COMMAND_OPEN_SETTINGS, IDS_DAO_COMMAND_OPEN_SETTINGS_ALIASES,
     u"Open Settings", u"settings|preferences", LucideIcon::kSettings,
     CommandAction::kBrowserCommand, IDC_OPTIONS, true},
    {IDS_DAO_COMMAND_REOPEN_CLOSED_TAB,
     IDS_DAO_COMMAND_REOPEN_CLOSED_TAB_ALIASES, u"Reopen Closed Tab",
     u"reopen closed tab|reopen tab|restore tab|undo close tab",
     LucideIcon::kRotateCw, CommandAction::kBrowserCommand, IDC_RESTORE_TAB,
     false},
    {IDS_DAO_COMMAND_COPY_CURRENT_LINK,
     IDS_DAO_COMMAND_COPY_CURRENT_LINK_ALIASES, u"Copy Current Link",
     u"copy link|copy url|copy current link", LucideIcon::kShare,
     CommandAction::kCopyCurrentLink, 0, false},
    {IDS_DAO_COMMAND_OPEN_DOWNLOADS, IDS_DAO_COMMAND_OPEN_DOWNLOADS_ALIASES,
     u"Open Downloads", u"downloads|download history",
     LucideIcon::kSquareArrowDownLeft, CommandAction::kBrowserCommand,
     IDC_SHOW_DOWNLOADS, true},
    {IDS_DAO_COMMAND_OPEN_HISTORY, IDS_DAO_COMMAND_OPEN_HISTORY_ALIASES,
     u"Open History", u"history|browsing history", LucideIcon::kRotateCw,
     CommandAction::kBrowserCommand, IDC_SHOW_HISTORY, true},
    {IDS_DAO_COMMAND_MANAGE_EXTENSIONS,
     IDS_DAO_COMMAND_MANAGE_EXTENSIONS_ALIASES, u"Manage Extensions",
     u"extensions|manage extensions|addons", LucideIcon::kSlidersHorizontal,
     CommandAction::kBrowserCommand, IDC_MANAGE_EXTENSIONS, true},
    {IDS_DAO_COMMAND_OPEN_AGENT_SETTINGS,
     IDS_DAO_COMMAND_OPEN_AGENT_SETTINGS_ALIASES, u"Open Agent Settings",
     u"agent settings|ai settings|model settings", LucideIcon::kBot,
     CommandAction::kAgentSettings, 0, true},
    {IDS_DAO_COMMAND_OPEN_TASK_MANAGER,
     IDS_DAO_COMMAND_OPEN_TASK_MANAGER_ALIASES, u"Open Task Manager",
     u"task manager|taskmanager|process manager",
     LucideIcon::kSlidersHorizontal, CommandAction::kBrowserCommand,
     IDC_TASK_MANAGER, true},
}};

void SetTextAndSelectedRangeKeepingCaretVisible(
    views::Textfield* textfield,
    const std::u16string& text,
    const gfx::Range& selection) {
  // Keep useful context on both sides of the caret when a completion is wider
  // than the textfield. The positions are applied in priority order, matching
  // Chromium's Omnibox behavior: leading context wins, then trailing context.
  static constexpr size_t kTrailingContextLength = 30;
  static constexpr size_t kLeadingContextLength = 10;

  textfield->SetTextWithoutCaretBoundsChangeNotification(text,
                                                          selection.end());
  textfield->Scroll(
      {0, std::min(selection.end() + kTrailingContextLength, text.size()),
       selection.end() -
           std::min(kLeadingContextLength, selection.end())});
  textfield->SetSelectedRange(selection);
}

bool LooksLikeLocalFilePath(const std::string& text) {
  return !text.empty() && (text[0] == '/' || text[0] == '~');
}

bool IsDirectNavigationScheme(const GURL& url) {
  return url.SchemeIsHTTPOrHTTPS() || url.SchemeIsFile() ||
         url_formatter::IsEquivalentScheme(url.GetScheme(),
                                           content::kChromeUIScheme);
}

bool HasCredentials(const GURL& url) {
  return url.has_username() || url.has_password();
}

bool IsDataUrl(const GURL& url) {
  return url.SchemeIs(url::kDataScheme) ||
         (url.SchemeIs(content::kViewSourceScheme) &&
          base::StartsWith(url.GetContentPiece(),
                           "data:", base::CompareCase::INSENSITIVE_ASCII));
}

enum class InputPrivacy { kNormal, kCredentials, kDataUrl };

InputPrivacy GetInputPrivacy(const AutocompleteInput& input) {
  std::u16string_view text = input.text();
  text = base::RemovePrefix(text, u"view-source:",
                            base::CompareCase::INSENSITIVE_ASCII)
             .value_or(text);
  if (IsDataUrl(input.canonicalized_url()) ||
      base::StartsWith(text, u"data:", base::CompareCase::INSENSITIVE_ASCII)) {
    return InputPrivacy::kDataUrl;
  }
  const url::Parsed& parts = input.parts();
  if (parts.password.is_nonempty() ||
      (parts.username.is_nonempty() &&
       (parts.scheme.is_nonempty() ||
        input.type() == metrics::OmniboxInputType::URL))) {
    return InputPrivacy::kCredentials;
  }
  // Omnibox can leave the authority unparsed for an unhandled scheme.
  if (text.contains(u'@')) {
    text = base::RemovePrefix(text, u"filesystem:",
                              base::CompareCase::INSENSITIVE_ASCII)
               .value_or(text);
    url::Component scheme;
    if (url::ExtractScheme(text, &scheme)) {
      if (text.substr(scheme.end()).starts_with(u"://")) {
        const auto parsed = url::ParseStandardUrl(text);
        if (parsed.username.is_nonempty() || parsed.password.is_nonempty()) {
          return InputPrivacy::kCredentials;
        }
      } else if (input.type() == metrics::OmniboxInputType::UNKNOWN &&
                 text.find_first_of(base::kWhitespaceUTF16) == text.npos &&
                 url::ParseStandardUrl(base::StrCat({u"http://", text}))
                     .password.is_nonempty()) {
        // Omnibox can interpret a bare username as an unknown scheme.
        return InputPrivacy::kCredentials;
      }
    }
  }
  return InputPrivacy::kNormal;
}

const GURL& TypedUrlForOpen(const AutocompleteInput& input,
                            InputPrivacy privacy) {
  const GURL& url = input.canonicalized_url();
  if (privacy == InputPrivacy::kCredentials) {
    return IsDirectNavigationScheme(url) && HasCredentials(url)
               ? url
               : GURL::EmptyGURL();
  }
  if (privacy == InputPrivacy::kDataUrl) {
    return IsDataUrl(url) ? url : GURL::EmptyGURL();
  }
  if (input.type() == metrics::OmniboxInputType::URL &&
      IsDirectNavigationScheme(url)) {
    return url;
  }
  // Legacy chrome:// links are rewritten to dao:// during navigation.
  if (url.SchemeIs("chrome") &&
      base::StartsWith(input.text(), u"chrome://",
                       base::CompareCase::INSENSITIVE_ASCII)) {
    return url;
  }
  return GURL::EmptyGURL();
}

std::u16string NormalizeSearchTerms(const std::u16string& text) {
  return std::u16string(base::TrimWhitespace(text, base::TRIM_ALL));
}

std::u16string InlineCompletionForMatch(const AutocompleteMatch& match,
                                        const std::u16string& input) {
  if (!match.inline_autocompletion.empty()) {
    return match.inline_autocompletion;
  }
  if (AutocompleteMatch::IsSearchType(match.type) ||
      !match.destination_url.SchemeIsHTTPOrHTTPS()) {
    return {};
  }
  // Some URL providers omit the suffix when their edit text extends the input.
  const size_t offset = URLPrefix::GetInlineAutocompleteOffset(
      input, std::u16string(), /*allow_www_prefix_without_scheme=*/true,
      match.fill_into_edit);
  return offset == std::u16string::npos ? std::u16string()
                                        : match.fill_into_edit.substr(offset);
}

std::u16string NormalizeCommandText(const std::u16string& text) {
  return base::i18n::ToLower(
      base::CollapseWhitespace(text, /*trim_sequences_with_line_breaks=*/true));
}

bool MatchesArcPrefix(const GURL& url,
                      const std::u16string& title,
                      const std::u16string& prefix) {
  std::string_view host = url.host();
  host = base::RemovePrefix(host, "www.").value_or(host);
  return base::ASCIIToUTF16(host).starts_with(prefix) ||
         (host.contains("xn--") &&
          url_formatter::IDNToUnicode(host).starts_with(prefix)) ||
         base::i18n::ToLower(title).starts_with(prefix);
}

bool IsArcTabWindow(const BrowserWindowInterface* window) {
  return window->GetType() == BrowserWindowInterface::TYPE_NORMAL &&
         !DaoAgentSpaceService::IsAgentSpaceBrowser(window);
}

std::vector<std::u16string> CommandTerms(const CommandDefinition& command) {
  std::vector<std::u16string> terms = {
      NormalizeCommandText(l10n_util::GetStringUTF16(command.title_id)),
      NormalizeCommandText(command.english_title)};
  for (const std::u16string& aliases :
       {l10n_util::GetStringUTF16(command.aliases_id),
        std::u16string(command.english_aliases)}) {
    for (const auto& alias : base::SplitString(
             aliases, u"|", base::TRIM_WHITESPACE, base::SPLIT_WANT_NONEMPTY)) {
      terms.push_back(NormalizeCommandText(alias));
    }
  }
  return terms;
}

}  // namespace

// Custom Textfield that prevents FocusManager from intercepting Tab for focus
// traversal.  Without this, Tab events never reach HandleKeyEvent() because
// FocusManager consumes them in its pre-target handler for AdvanceFocus().
class CommandBarTextfield : public views::Textfield {
  METADATA_HEADER(CommandBarTextfield, views::Textfield)

 public:
  CommandBarTextfield() = default;

  bool SkipDefaultKeyEventProcessing(const ui::KeyEvent& event) override {
    if (event.key_code() == ui::VKEY_TAB) {
      return true;
    }
    return Textfield::SkipDefaultKeyEventProcessing(event);
  }
};

BEGIN_METADATA(CommandBarTextfield)
END_METADATA

// A Background that paints a translucent color but reports an opaque color
// from get_color().  This satisfies Chromium's Label subpixel-rendering
// DCHECK (which walks ancestors looking for an opaque background) while
// still allowing SetBackgroundBlur to show through.
class FrostedGlassBackground : public views::Background {
 public:
  explicit FrostedGlassBackground(SkColor paint_color)
      : paint_color_(paint_color) {
    // Report opaque white so the DCHECK in Label::PaintText passes.
    set_color(SK_ColorWHITE);
  }

  void Paint(gfx::Canvas* canvas, views::View* view) const override {
    canvas->DrawColor(paint_color_);
  }

 private:
  SkColor paint_color_;
};

// A view whose sole job is to paint a DrawLooper shadow.
// It has its own layer so it can render outside its clip without
// requiring the parent DaoCommandBarView to have a layer (which
// would block glass_container_'s backdrop blur).
// The view is sized larger than the glass container by kShadowPadding
// on each side so the blurred shadow is not clipped by the layer bounds.
class CommandBarShadowView : public views::View {
  METADATA_HEADER(CommandBarShadowView, views::View)

 public:
  static constexpr int kShadowPadding = 60;

  CommandBarShadowView() {
    SetPaintToLayer();
    layer()->SetFillsBoundsOpaquely(false);
    SetCanProcessEventsWithinSubtree(false);
  }

  void OnPaint(gfx::Canvas* canvas) override {
    std::vector<gfx::ShadowValue> shadows;
    shadows.emplace_back(gfx::Vector2d(0, 8), 60,
                         SkColorSetARGB(50, 0, 0, 0));  // theme-independent
    shadows.emplace_back(gfx::Vector2d(0, 2), 16,
                         SkColorSetARGB(30, 0, 0, 0));  // theme-independent

    cc::PaintFlags flags;
    flags.setAntiAlias(true);
    flags.setStyle(cc::PaintFlags::kFill_Style);
    flags.setColor(SK_ColorTRANSPARENT);
    flags.setLooper(gfx::CreateShadowDrawLooper(shadows));

    // Draw the card shape inset by the padding so the shadow extends
    // into the padding area without being clipped.
    gfx::RectF card_rect(kShadowPadding, kShadowPadding,
                         width() - 2 * kShadowPadding,
                         height() - 2 * kShadowPadding);
    canvas->DrawRoundRect(card_rect, 16.0f, flags);
  }
};

BEGIN_METADATA(CommandBarShadowView)
END_METADATA

BEGIN_METADATA(DaoCommandBarView)
END_METADATA

DaoCommandBarView::DaoCommandBarView(BrowserWindowInterface* browser)
    : browser_(browser) {
  SetVisible(false);
  // NOTE: No SetPaintToLayer() here — an intermediate layer would block
  // glass_container_'s backdrop blur from reaching the webpage content.

  // Shadow view: rendered before (behind) the glass container so its
  // DrawLooper shadow appears underneath.
  shadow_view_ = AddChildView(std::make_unique<CommandBarShadowView>());

  // Unified frosted glass container: single layer with blur + background
  // that wraps both the input card and the dropdown suggestions.
  glass_container_ = AddChildView(std::make_unique<views::View>());
  glass_container_->SetPaintToLayer();
  glass_container_->layer()->SetFillsBoundsOpaquely(false);
  glass_container_->layer()->SetRoundedCornerRadius(gfx::RoundedCornersF(16));
  glass_container_->layer()->SetIsFastRoundedCorner(true);
  glass_container_->layer()->SetBackgroundBlur(kCommandBarBlurSigma);

  // Card container: input area inside the glass container (no own layer)
  card_container_ = glass_container_->AddChildView(
      std::make_unique<views::View>());

  auto* card_layout =
      card_container_->SetLayoutManager(std::make_unique<views::BoxLayout>(
          views::BoxLayout::Orientation::kHorizontal, gfx::Insets::VH(8, 12),
          10));

  // Intent icon inside the card (before textfield): shows search/URL/favicon
  auto favicon_view = std::make_unique<views::ImageView>();
  favicon_view->SetImageSize(gfx::Size(18, 18));
  favicon_view->SetPreferredSize(gfx::Size(24, 24));
  favicon_icon_ = card_container_->AddChildView(std::move(favicon_view));

  // Textfield inside the card
  auto textfield = std::make_unique<CommandBarTextfield>();
  textfield->SetPlaceholderText(
      l10n_util::GetStringUTF16(IDS_DAO_COMMAND_BAR_PLACEHOLDER));
  textfield->set_controller(this);
  textfield->SetBorder(nullptr);
  textfield->SetBackgroundColor(SK_ColorTRANSPARENT);
  textfield->SetFontList(gfx::FontList({"system-ui"}, gfx::Font::NORMAL,
                                        kCommandBarTextFontSize,
                                        gfx::Font::Weight::SEMIBOLD));
  textfield_ = card_container_->AddChildView(std::move(textfield));

  // Make the textfield fill the card width
  card_layout->SetFlexForView(textfield_, 1);

  auto dropdown_scroll_view = std::make_unique<views::ScrollView>();
  dropdown_scroll_view->SetBackgroundColor(std::nullopt);
  dropdown_scroll_view->SetDrawOverflowIndicator(false);
  dropdown_scroll_view->SetHorizontalScrollBarMode(
      views::ScrollView::ScrollBarMode::kDisabled);
  dropdown_scroll_view->SetVerticalScrollBarMode(
      views::ScrollView::ScrollBarMode::kHiddenButEnabled);
  dropdown_scroll_view->ClipHeightTo(0, kVisibleSuggestionRows * 40 + 8);
  dropdown_scroll_view_ =
      glass_container_->AddChildView(std::move(dropdown_scroll_view));
  dropdown_container_ =
      dropdown_scroll_view_->SetContents(std::make_unique<views::View>());
  dropdown_container_->SetLayoutManager(std::make_unique<views::BoxLayout>(
      views::BoxLayout::Orientation::kVertical, gfx::Insets::VH(4, 0)));
  dropdown_scroll_view_->SetVisible(false);

  // Pre-create suggestion items
  for (int i = 0; i < kVisibleSuggestionRows; ++i) {
    auto* item = dropdown_container_->AddChildView(
        std::make_unique<DaoSuggestionItemView>(
            i, base::BindRepeating(&DaoCommandBarView::OnSuggestionClicked,
                                   base::Unretained(this)),
            base::BindRepeating(&DaoCommandBarView::OnSuggestionRemoved,
                                base::Unretained(this)),
            browser_->GetProfile()));
    item->SetVisible(false);
    suggestion_views_.push_back(item);
  }

  native_theme_observation_.Observe(ui::NativeTheme::GetInstanceForNativeUi());
  ApplyTheme();
}

void DaoCommandBarView::ApplyTheme() {
  if (glass_container_) {
    glass_container_->SetBackground(
        std::make_unique<FrostedGlassBackground>(CommandBarBackground()));
    glass_container_->SetBorder(
        views::CreateRoundedRectBorder(1, 16, CommandBarBorder()));
  }
  if (textfield_) {
    textfield_->SetTextColorId(kColorDaoTextPrimary);
    // Placeholder sits at the lightest step of the text hierarchy (40%)
    // so it reads as a hint rather than content.
    textfield_->SetPlaceholderTextColorId(kColorDaoTextMuted);
  }
  // Suggestion rows cache their text color in views::Label and rasterize
  // their vector icons at SetMatch time, so they need an explicit refresh
  // when the theme changes.  Favicon images are left untouched.
  for (auto& item : suggestion_views_) {
    if (item) {
      item->RefreshTheme();
    }
  }
  // Re-rasterize the input field's leading icon (favicon or sparkle) so it
  // matches the new theme.  UpdateInputIcon() picks the right glyph based
  // on the current selection / input.
  UpdateInputIcon();
}

void DaoCommandBarView::OnNativeThemeUpdated(ui::NativeTheme* observed_theme) {
  ApplyTheme();
  SchedulePaint();
}

DaoCommandBarView::~DaoCommandBarView() {
#if BUILDFLAG(IS_WIN)
  SetWebContentEventProcessing(true);
#endif
  if (autocomplete_controller_) {
    autocomplete_controller_->RemoveObserver(this);
  }
}

bool DaoCommandBarView::EnhancedSuggestionsEnabled() const {
  return browser_ && browser_->GetProfile() &&
         browser_->GetProfile()->GetPrefs()->GetBoolean(
             dao::prefs::kDaoEnhancedCommandBarSuggestionsEnabled);
}

bool DaoCommandBarView::AskAiEnabled() const {
  return browser_ && browser_->GetProfile() &&
         browser_->GetProfile()->GetPrefs()->GetBoolean(
             dao::prefs::kDaoAskAiEnabled);
}

bool DaoCommandBarView::ExperimentalRankingEnabled() const {
  return browser_ && browser_->GetProfile() &&
         browser_->GetProfile()->GetPrefs()->GetString(
             prefs::kDaoCommandBarSuggestionStrategy) ==
             prefs::kCommandBarTypedFirst;
}

bool DaoCommandBarView::ArcStyleEnabled() const {
  return browser_ && browser_->GetProfile() &&
         browser_->GetProfile()->GetPrefs()->GetString(
             prefs::kDaoCommandBarSuggestionStrategy) == prefs::kCommandBarArc;
}

int DaoCommandBarView::GetAutocompleteProviderTypesForCurrentMode() const {
  if (EnhancedSuggestionsEnabled()) {
    return AutocompleteClassifier::DefaultOmniboxProviders();
  }

  return static_cast<int>(
      AutocompleteProvider::Type::kHistoryQuick |
      AutocompleteProvider::Type::kHistoryUrl |
      AutocompleteProvider::Type::kBookmark |
      AutocompleteProvider::Type::kSearch |
      AutocompleteProvider::Type::kShortcuts |
      AutocompleteProvider::Type::kOpenTab);
}

void DaoCommandBarView::InitAutocompleteController() {
  const bool enhanced_suggestions_enabled = EnhancedSuggestionsEnabled();
  if (autocomplete_controller_ &&
      autocomplete_controller_uses_enhanced_suggestions_ ==
          enhanced_suggestions_enabled) {
    return;
  }

  if (autocomplete_controller_) {
    autocomplete_controller_->RemoveObserver(this);
    autocomplete_controller_.reset();
    scheme_classifier_.reset();
  }

  Profile* profile = browser_->GetProfile();
  scheme_classifier_ =
      std::make_unique<ChromeAutocompleteSchemeClassifier>(profile);

  AutocompleteControllerConfig config;
  config.provider_types = GetAutocompleteProviderTypesForCurrentMode();
  config.unscoped_open_tab_suggestions = true;

  autocomplete_controller_ = std::make_unique<AutocompleteController>(
      std::make_unique<ChromeAutocompleteProviderClient>(profile), config);
  autocomplete_controller_->AddObserver(this);
  autocomplete_controller_uses_enhanced_suggestions_ =
      enhanced_suggestions_enabled;
}

void DaoCommandBarView::Show() {
  if (GetVisible()) {
    return;
  }

  content::WebContents* contents =
      browser_->tab_strip_model()->GetActiveWebContents();
  command_target_ =
      contents ? contents->GetWeakPtr() : base::WeakPtr<content::WebContents>();

  ClearSelectionPreview(false);
  is_new_tab_mode_ = false;
  selected_index_ = -1;
  selected_command_id_ = -1;
  command_selection_invalidated_ = false;
  command_mode_ = false;
  selection_explicitly_changed_ = false;
  inline_autocompletion_.clear();
  suggestion_rejected_ = false;
  suppress_ghost_for_current_query_ = false;

  InitAutocompleteController();

  // Ensure command bar is on top of all sibling views (both view order and
  // layer order).  Also stack all ancestor layers above their siblings so
  // compositor hit-testing routes events here instead of to
  // contents_container_ or the address bar.
  if (parent()) {
    parent()->ReorderChildView(this, parent()->children().size());
  }

  SetVisible(true);

  // Stack child layers (shadow + glass) above siblings so compositor
  // hit-testing and painting order is correct.
  if (shadow_view_ && shadow_view_->layer()) {
    for (ui::Layer* l = shadow_view_->layer(); l && l->parent();
         l = l->parent()) {
      l->parent()->StackAtTop(l);
    }
  }
  if (glass_container_ && glass_container_->layer()) {
    for (ui::Layer* l = glass_container_->layer(); l && l->parent();
         l = l->parent()) {
      l->parent()->StackAtTop(l);
    }
  }
  // Prevent web content's native view from stealing events
  SetWebContentEventProcessing(false);

  // Pre-fill with current tab URL and set favicon
  if (contents) {
    GURL url = contents->GetVisibleURL();
    if (url.is_valid() && !url.IsAboutBlank()) {
      std::u16string url_text =
          base::UTF8ToUTF16(net::RemoveCredentialsFromUrl(url).spec());
      updating_textfield_ = true;
      textfield_->SetText(url_text);
      textfield_->SelectAll(false);
      updating_textfield_ = false;
      user_input_text_ = url_text;
      StartAutocomplete(url_text);

      // Show favicon for the current page
      gfx::Image favicon =
          favicon::GetTabFaviconMaybeDesaturatedOnError(contents);
      if (!favicon.IsEmpty()) {
        favicon_icon_->SetImage(ui::ImageModel::FromImageSkia(
            gfx::ImageSkiaOperations::CreateResizedImage(
                *favicon.ToImageSkia(),
                skia::ImageOperations::RESIZE_BEST,
                gfx::Size(18, 18))));
        favicon_icon_->SetVisible(true);
      } else {
        // No favicon — show URL intent icon
        UpdateInputIcon();
      }
    } else {
      textfield_->SetText(u"");
      user_input_text_.clear();
      UpdateInputIcon();
      ClearSuggestions();
    }
  } else {
    textfield_->SetText(u"");
    user_input_text_.clear();
    UpdateInputIcon();
    ClearSuggestions();
  }

  // Defer focus request to avoid being overridden by Chromium's focus
  // management during new-tab creation flow.
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE, base::BindOnce(&DaoCommandBarView::DeferredRequestFocus,
                                weak_factory_.GetWeakPtr()));
}

void DaoCommandBarView::ShowForNewTab() {
  if (GetVisible()) {
    return;
  }

  content::WebContents* contents =
      browser_->tab_strip_model()->GetActiveWebContents();
  command_target_ =
      contents ? contents->GetWeakPtr() : base::WeakPtr<content::WebContents>();

  ClearSelectionPreview(false);
  is_new_tab_mode_ = true;
  selected_index_ = -1;
  selected_command_id_ = -1;
  command_selection_invalidated_ = false;
  command_mode_ = false;
  selection_explicitly_changed_ = false;
  inline_autocompletion_.clear();
  user_input_text_.clear();
  suggestion_rejected_ = false;
  suppress_ghost_for_current_query_ = false;

  InitAutocompleteController();

  // Highlight the new-tab button in the sidebar
  SetNewTabButtonHighlight(true);

  // Ensure command bar is on top of all sibling views.
  if (parent()) {
    parent()->ReorderChildView(this, parent()->children().size());
  }

  SetVisible(true);

  // Stack child layers above siblings for correct painting/hit-testing.
  if (shadow_view_ && shadow_view_->layer()) {
    for (ui::Layer* l = shadow_view_->layer(); l && l->parent();
         l = l->parent()) {
      l->parent()->StackAtTop(l);
    }
  }
  if (glass_container_ && glass_container_->layer()) {
    for (ui::Layer* l = glass_container_->layer(); l && l->parent();
         l = l->parent()) {
      l->parent()->StackAtTop(l);
    }
  }
  // Prevent web content's native view from stealing events
  SetWebContentEventProcessing(false);

  // New tab mode: empty textfield for fresh input
  updating_textfield_ = true;
  textfield_->SetText(u"");
  updating_textfield_ = false;

  UpdateInputIcon();
  UpdateEmptySuggestions();

  base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE, base::BindOnce(&DaoCommandBarView::DeferredRequestFocus,
                                weak_factory_.GetWeakPtr()));
}

void DaoCommandBarView::DeferredRequestFocus() {
  if (GetVisible() && textfield_) {
    textfield_->RequestFocus();
  }
}

void DaoCommandBarView::Hide() {
  if (!GetVisible()) {
    return;
  }

  StopAutocomplete();
  ClearSuggestions();
  command_mode_ = false;
  command_target_.reset();

  SetVisible(false);

  // Re-enable web content event processing
  SetWebContentEventProcessing(true);

  // Clear highlight
  if (is_new_tab_mode_) {
    SetNewTabButtonHighlight(false);
  }
  is_new_tab_mode_ = false;

  // Return focus to web contents
  BrowserView* browser_view =
      BrowserView::GetBrowserViewForBrowser(browser_);
  if (browser_view && browser_view->GetActiveContentsWebView()) {
    browser_view->GetActiveContentsWebView()->RequestFocus();
  }
}

void DaoCommandBarView::Layout(PassKey) {
  // Position glass container centered horizontally, ~38% from top
  const int kCardWidth = 600;
  const int kCardHeight = 52;

  int card_width = std::min(kCardWidth, width() - 40);
  int card_x = (width() - card_width) / 2;
  int card_y = static_cast<int>(height() * 0.38) - kCardHeight / 2;
  card_y = std::max(20, card_y);

  // Calculate total glass container height
  int glass_height = kCardHeight;
  bool has_dropdown =
      dropdown_scroll_view_ && dropdown_scroll_view_->GetVisible();
  int dropdown_height = 0;
  if (has_dropdown) {
    dropdown_height =
        std::min(visible_suggestion_count_, kVisibleSuggestionRows) * 40 + 8;
    glass_height += dropdown_height;
  }

  // Position the shadow view behind the glass container, expanded by
  // kShadowPadding so the blurred shadow is not clipped by the layer.
  constexpr int kPad = CommandBarShadowView::kShadowPadding;
  if (shadow_view_) {
    shadow_view_->SetBounds(card_x - kPad, card_y - kPad,
                            card_width + 2 * kPad,
                            glass_height + 2 * kPad);
  }

  // Position the unified glass container
  if (glass_container_) {
    glass_container_->SetBounds(card_x, card_y, card_width, glass_height);
  }

  // Card is at the top of glass_container_ (local coords)
  if (card_container_) {
    card_container_->SetBounds(0, 0, card_width, kCardHeight);
  }

  // Dropdown is directly below the card (local coords)
  if (has_dropdown) {
    dropdown_scroll_view_->SetBounds(0, kCardHeight, card_width,
                                     dropdown_height);
  }

}

void DaoCommandBarView::OnPaint(gfx::Canvas* canvas) {
  // Shadow is painted by CommandBarShadowView (a sibling child with its
  // own layer).  Nothing else to paint here — the glass container handles
  // the frosted glass effect via its own layer + backdrop blur.
}

bool DaoCommandBarView::OnMousePressed(const ui::MouseEvent& event) {
  gfx::Point loc = event.location();

  // Click inside glass container (card + dropdown) = normal interaction
  if (glass_container_ && glass_container_->bounds().Contains(loc)) {
    return false;
  }

  // Click outside = dismiss
  if (is_new_tab_mode_) {
    CancelNewTab();
  } else {
    Hide();
  }
  return true;
}

void DaoCommandBarView::AddedToWidget() {
  if (auto* fm = GetFocusManager()) {
    fm->AddFocusChangeListener(this);
  }
}

void DaoCommandBarView::RemovedFromWidget() {
  if (auto* fm = GetFocusManager()) {
    fm->RemoveFocusChangeListener(this);
  }
}

void DaoCommandBarView::OnWillChangeFocus(views::View* focused_before,
                                           views::View* focused_now) {}

void DaoCommandBarView::OnDidChangeFocus(views::View* focused_before,
                                          views::View* focused_now) {
  if (!GetVisible()) {
    return;
  }
  // If focus moved to a view outside the command bar, auto-dismiss.
  if (focused_now && !Contains(focused_now)) {
    // Post a task to avoid re-entrant state during focus change.
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(&DaoCommandBarView::Dismiss,
                                  weak_factory_.GetWeakPtr()));
  }
}

void DaoCommandBarView::Dismiss() {
  if (!GetVisible()) {
    return;
  }
  if (is_new_tab_mode_) {
    CancelNewTab();
  } else {
    Hide();
  }
}

void DaoCommandBarView::OnBeforeUserAction(views::Textfield* sender) {
  text_before_edit_ = TextEditState{
      sender->GetText().length(), sender->GetSelectedRange(),
      !inline_autocompletion_.empty() ||
          (selection_preview_active_ &&
           selection_preview_text_ != user_input_text_)};
}

void DaoCommandBarView::OnAfterUserAction(views::Textfield* sender) {
  text_before_edit_.reset();
}

void DaoCommandBarView::OnBeforePaste(
    views::Textfield* sender,
    base::OnceCallback<void(std::optional<std::u16string>)> callback) {
  GetClipboardText(/*notify_if_restricted=*/true,
                   base::BindOnce([](std::u16string text) {
                     return std::make_optional(std::move(text));
                   }).Then(std::move(callback)));
}

void DaoCommandBarView::OnAfterPaste() {
  // Paste reports ContentsChanged in a second user action, after this snapshot
  // is cleared. Detect whole-input replacement while the original range exists.
  if (text_before_edit_ && text_before_edit_->text_length > 0 &&
      text_before_edit_->selection.length() == text_before_edit_->text_length) {
    suggestion_rejected_ = false;
  }
}

void DaoCommandBarView::ContentsChanged(views::Textfield* sender,
                                        const std::u16string& new_contents) {
  if (updating_textfield_) {
    return;
  }

  const auto before = std::exchange(text_before_edit_, std::nullopt);
  // Match Chromium's edit detection: replacing a selected suffix by typing
  // shortens the display too, but advances the caret past the selection start.
  const bool is_deletion =
      before && sender
          ? new_contents.length() < before->text_length &&
                sender->GetSelectedRange().start() <= before->selection.GetMin()
          : new_contents.length() < user_input_text_.length();
  const bool rejected_suggestion =
      (before && is_deletion && before->has_suggestion) ||
      (!before && new_contents == user_input_text_ &&
       (!inline_autocompletion_.empty() ||
        (selection_preview_active_ &&
         selection_preview_text_ != user_input_text_)));
  const std::u16string trimmed = NormalizeSearchTerms(new_contents);
  const bool replaced_all =
      before && !is_deletion && before->text_length > 0 &&
      before->selection.length() == before->text_length;
  if (trimmed.empty() || replaced_all) {
    suggestion_rejected_ = false;
  } else if (rejected_suggestion) {
    suggestion_rejected_ = true;
  }

  // A real text edit commits the textfield's current visible contents as the
  // next query. When a preview suffix is selected, normal Textfield editing
  // replaces that suffix before this callback runs.
  ClearSelectionPreview(false);

  user_input_text_ = new_contents;
  command_selection_invalidated_ = false;
  selection_explicitly_changed_ = false;

  // Scope Chromium's provider-level inline suppression to deletion requests.
  // Rejection is tracked separately so later insertions restore provider
  // ranking without implicitly accepting another suggestion.
  suppress_ghost_for_current_query_ = is_deletion || rejected_suggestion;
  inline_autocompletion_.clear();

  command_mode_ = browser_->GetProfile()->GetPrefs()->GetBoolean(
                      dao::prefs::kDaoCommandBarCommandModeEnabled) &&
                  !trimmed.empty() && trimmed.front() == u'>';

  SetSelectedIndex(-1, false);

  if (trimmed.empty()) {
    StopAutocomplete();
    UpdateEmptySuggestions();
    return;
  }

  if (command_mode_) {
    StopAutocomplete();
    UpdateSuggestions(AutocompleteInput());
    return;
  }

  StartAutocomplete(new_contents);
}

bool DaoCommandBarView::HandleKeyEvent(views::Textfield* sender,
                                       const ui::KeyEvent& key_event) {
  if (key_event.type() != ui::EventType::kKeyPressed) {
    return false;
  }

  if (key_event.key_code() == ui::VKEY_RETURN) {
    ApplySelectedSuggestion();
    return true;
  }

  if (key_event.key_code() == ui::VKEY_DELETE && key_event.IsShiftDown()) {
    const AutocompleteMatch* match = GetSelectedVisibleAutocompleteMatch();
    if (match && match->SupportsDeletion()) {
      OnSuggestionRemoved(selected_index_);
      return true;
    }
  }

  // Plain Backspace rejects an untouched preview. User-changed selections and
  // modified deletion shortcuts retain native Textfield editing semantics.
  if (key_event.key_code() == ui::VKEY_BACK &&
      !key_event.IsShiftDown() && !key_event.IsControlDown() &&
      !key_event.IsAltDown() && !key_event.IsCommandDown() &&
      selection_preview_active_ &&
      selection_preview_text_ != user_input_text_) {
    const size_t preview_end = selection_preview_text_.length();
    const size_t preview_start =
        base::StartsWith(selection_preview_text_, user_input_text_,
                         base::CompareCase::SENSITIVE)
            ? user_input_text_.length()
            : preview_end;
    if (sender->GetSelectedRange().EqualsIgnoringDirection(
            gfx::Range(preview_start, preview_end))) {
      suggestion_rejected_ = true;
      ClearSelectionPreview(true);
      suppress_ghost_for_current_query_ = true;
      selection_explicitly_changed_ = false;
      SetSelectedIndex(-1, false);
      return true;
    }
  }

  if (key_event.key_code() == ui::VKEY_ESCAPE) {
    if (is_new_tab_mode_) {
      CancelNewTab();
    } else {
      Hide();
    }
    return true;
  }

  if (key_event.key_code() == ui::VKEY_DOWN) {
    if (visible_suggestion_count_ > 0) {
      int next = GetNextEnabledIndex(selected_index_, 1);
      SetSelectedIndex(next, true);
    }
    return true;
  }

  if (key_event.key_code() == ui::VKEY_UP) {
    if (visible_suggestion_count_ > 0) {
      int prev = GetNextEnabledIndex(selected_index_, -1);
      SetSelectedIndex(prev, true);
    }
    return true;
  }

  if (ExperimentalRankingEnabled() || ArcStyleEnabled()) {
    if (key_event.key_code() == ui::VKEY_RIGHT) {
      return false;
    }
    if (key_event.key_code() == ui::VKEY_TAB) {
      if (selection_explicitly_changed_ && GetSelectedRow()) {
        FillInput(GetSelectionPreviewText());
      }
      return true;
    }
  }

  // Right arrow accepts either an explicit preview or the highlighted row.
  if (key_event.key_code() == ui::VKEY_RIGHT) {
    if (selection_preview_active_) {
      AcceptSelectionPreview();
      return true;
    }

    if (sender->GetCursorPosition() == user_input_text_.length()) {
      if (selected_index_ >= 0 &&
          selected_index_ < visible_suggestion_count_) {
        SetSelectedIndex(selected_index_, true);
        if (selection_preview_active_) {
          AcceptSelectionPreview();
          return true;
        }
      }

      if (selection_explicitly_changed_) {
        if (const AutocompleteMatch* selected_match =
                GetSelectedVisibleAutocompleteMatch();
            selected_match && !selected_match->fill_into_edit.empty()) {
          FillInput(selected_match->fill_into_edit);
          return true;
        }
      }

      if (!inline_autocompletion_.empty()) {
        FillInput(user_input_text_ + inline_autocompletion_);
        return true;
      }
    }
  }

  if (key_event.key_code() == ui::VKEY_TAB) {
    if (!selection_preview_active_ && selected_index_ >= 0 &&
        selected_index_ < visible_suggestion_count_) {
      SetSelectedIndex(selected_index_, true);
    }
    if (selection_preview_active_) {
      AcceptSelectionPreview();
    }
    return true;
  }

  return false;
}

void DaoCommandBarView::FillInput(const std::u16string& text) {
  ClearSelectionPreview(false);
  const bool retain_command_prefix = command_mode_;
  user_input_text_ = retain_command_prefix ? u"> " + text : text;
  inline_autocompletion_.clear();
  updating_textfield_ = true;
  textfield_->SetText(user_input_text_);
  textfield_->SetSelectedRange(gfx::Range(user_input_text_.length()));
  updating_textfield_ = false;
  selected_index_ = -1;
  selection_explicitly_changed_ = false;
  suggestion_rejected_ = false;
  suppress_ghost_for_current_query_ = false;
  command_mode_ = retain_command_prefix;
  if (command_mode_) {
    UpdateSuggestions(AutocompleteInput());
  } else {
    StartAutocomplete(user_input_text_);
  }
}

void DaoCommandBarView::OnResultChanged(AutocompleteController* controller,
                                        bool default_match_changed) {
  if (command_mode_ ||
      controller->input().text() !=
          base::TrimWhitespace(user_input_text_, base::TRIM_LEADING)) {
    return;
  }
  UpdateSuggestions(controller->input());
  // Inline text must update on every tick — providers may publish a valid
  // inline_autocompletion without flipping the default match.
  UpdateInlineAutocompletion();
  // The input field's leading icon is keyed off the default match; only
  // refresh it when the default has actually changed so we don't fire
  // redundant favicon lookups for every async tick.
  if (default_match_changed) {
    UpdateInputIcon();
  }
}

void DaoCommandBarView::StartAutocomplete(const std::u16string& text) {
  ++autocomplete_start_count_for_testing_;
  open_tab_targets_.clear();
  arc_tab_matches_.clear();
  InitAutocompleteController();
  if (!autocomplete_controller_ || !scheme_classifier_) {
    return;
  }

  AutocompleteInput input = CreateAutocompleteInput(text);
  if (GetInputPrivacy(input) != InputPrivacy::kNormal) {
    // Build local actions without sharing the input with providers.
    StopAutocomplete();
    UpdateSuggestions(input);
    return;
  }
  if (ArcStyleEnabled() &&
      !TypedUrlForOpen(input, InputPrivacy::kNormal).is_valid()) {
    const auto prefix = NormalizeCommandText(text);
    if (!prefix.empty() &&
        prefix.find_first_of(base::kWhitespaceUTF16) == prefix.npos) {
      CollectArcTabMatches(prefix);
    }
  }
  if (EnhancedSuggestionsEnabled()) {
    if (auto* contents = browser_->tab_strip_model()->GetActiveWebContents()) {
      const GURL& current_url = contents->GetVisibleURL();
      if (!HasCredentials(current_url) && !IsDataUrl(current_url)) {
        input.set_current_url(current_url);
        input.set_current_title(contents->GetTitle());
      }
    }
    if (text.empty()) {
      input.set_focus_type(metrics::OmniboxFocusType::INTERACTION_FOCUS);
    }
  }

  // Deletion queries must also tell Chromium not to compute
  // inline_autocompletion; without this, providers can still publish
  // aggressive history URL tails that Dao then has to filter out tick-by-tick.
  // Keep this scoped to deletion only because providers also use the flag when
  // calculating match relevance.
  if (suppress_ghost_for_current_query_) {
    input.set_prevent_inline_autocomplete(true);
  }
  autocomplete_controller_->Start(input);
}

void DaoCommandBarView::StopAutocomplete() {
  if (autocomplete_controller_) {
    autocomplete_controller_->Stop(AutocompleteStopReason::kClobbered);
  }
  // Stop() may synchronously publish a final result tick. Clear after it so
  // that tick cannot leave a preview active during dismissal or submission.
  ClearSelectionPreview(true);
  ClearInlineAutocompletion(true);
  selected_index_ = -1;
  selection_explicitly_changed_ = false;
}

void DaoCommandBarView::ClearSuggestions() {
  ClearSelectionPreview(true);
  for (DaoSuggestionItemView* suggestion_view : suggestion_views_) {
    suggestion_view->SetVisible(false);
    suggestion_view->SetSelected(false);
  }
  visible_matches_.clear();
  displayed_rows_.clear();
  open_tab_targets_.clear();
  arc_tab_matches_.clear();
  dropdown_scroll_view_->SetVisible(false);
  visible_suggestion_count_ = 0;
  selected_index_ = -1;
  selected_command_id_ = -1;
  command_selection_invalidated_ = false;
  selection_explicitly_changed_ = false;
  ask_ai_row_index_ = -1;
  InvalidateLayout();
}

void DaoCommandBarView::UpdateEmptySuggestions() {
  ClearSuggestions();
  if (is_new_tab_mode_ && user_input_text_.empty() && ArcStyleEnabled()) {
    CollectArcTabMatches(u"");
    UpdateSuggestions(AutocompleteInput());
  }
}

void DaoCommandBarView::CollectArcTabMatches(const std::u16string& prefix) {
  std::vector<tabs::TabInterface*> matches;
  auto* active = browser_->GetTabStripModel()->GetActiveWebContents();
  for (auto* window : GetAllBrowserWindowInterfaces()) {
    if (window->GetProfile() != browser_->GetProfile() ||
        window->IsDeleteScheduled() || !IsArcTabWindow(window)) {
      continue;
    }
    auto* model = window->GetTabStripModel();
    for (int i = 0; i < model->count(); ++i) {
      auto* tab = model->GetTabAtIndex(i);
      auto* contents = tab->GetContents();
      const GURL& url = contents->GetLastCommittedURL();
      if (contents != active && url.SchemeIsHTTPOrHTTPS() &&
          !HasCredentials(url) && contents->GetVisibleURL() == url &&
          (prefix.empty() ||
           MatchesArcPrefix(url, contents->GetTitle(), prefix))) {
        matches.push_back(tab);
      }
    }
  }
  std::stable_sort(matches.begin(), matches.end(), [](auto* lhs, auto* rhs) {
    return lhs->GetContents()->GetLastActiveTimeTicks() >
           rhs->GetContents()->GetLastActiveTimeTicks();
  });
  for (auto* tab : matches) {
    auto* contents = tab->GetContents();
    const GURL& url = contents->GetLastCommittedURL();
    if (!open_tab_targets_
             .emplace(std::make_pair(url, contents->GetTitle()),
                      tab->GetHandle())
             .second) {
      continue;
    }
    AutocompleteMatch match(nullptr, 0, false, AutocompleteMatchType::kOpenTab);
    match.destination_url = url;
    match.fill_into_edit = base::UTF8ToUTF16(url.spec());
    match.contents = url_formatter::FormatUrl(url);
    match.contents_class = {{0, AutocompleteMatch::ACMatchClassification::URL}};
    match.description = contents->GetTitle();
    if (!match.description.empty()) {
      match.description_class = {
          {0, AutocompleteMatch::ACMatchClassification::NONE}};
    }
    match.has_tab_match = true;
    arc_tab_matches_.push_back(std::move(match));
    if (arc_tab_matches_.size() == kVisibleSuggestionRows) {
      break;
    }
  }
}

std::vector<int> DaoCommandBarView::GetMatchingCommandIndices(
    bool command_mode) const {
  std::u16string query = NormalizeSearchTerms(user_input_text_);
  if (command_mode && !query.empty() && query.front() == u'>') {
    query = NormalizeCommandText(query.substr(1));
  } else {
    query = NormalizeCommandText(query);
  }

  if (!command_mode && (query.size() < 2 || LooksLikeURL(user_input_text_) ||
                        LooksLikeLocalFilePath(base::UTF16ToUTF8(query)))) {
    return {};
  }

  std::vector<int> exact;
  std::vector<int> prefixes;
  for (size_t i = 0; i < kCommands.size(); ++i) {
    bool is_exact = query.empty();
    bool is_prefix = query.empty();
    std::vector<std::u16string> terms = CommandTerms(kCommands[i]);
    terms.push_back(NormalizeCommandText(GetCommandTitle(i)));
    for (const std::u16string& term : terms) {
      is_exact = is_exact || term == query;
      is_prefix = is_prefix ||
                  base::StartsWith(term, query, base::CompareCase::SENSITIVE);
    }
    if (is_exact) {
      exact.push_back(static_cast<int>(i));
    } else if (is_prefix) {
      prefixes.push_back(static_cast<int>(i));
    }
  }
  exact.insert(exact.end(), prefixes.begin(), prefixes.end());
  return exact;
}

bool DaoCommandBarView::IsCommandEnabled(int command_index) const {
  if (command_index < 0 ||
      command_index >= static_cast<int>(kCommands.size())) {
    return false;
  }
  const CommandDefinition& command = kCommands[command_index];
  switch (command.action) {
    case CommandAction::kBrowserCommand:
      return chrome::IsCommandEnabled(browser_, command.command_id);
    case CommandAction::kCopyCurrentLink:
      return command_target_ && !command_target_->IsBeingDestroyed() &&
             command_target_->GetVisibleURL().is_valid() &&
             !command_target_->GetVisibleURL().is_empty();
    case CommandAction::kAgentSettings:
      return chrome::IsCommandEnabled(browser_, IDC_OPTIONS);
  }
  return false;
}

std::u16string DaoCommandBarView::GetCommandTitle(int command_index) const {
  if (command_index == 1 && IsCommandEnabled(command_index)) {
    sessions::TabRestoreService* restore_service =
        TabRestoreServiceFactory::GetForProfile(browser_->GetProfile());
    if (restore_service) {
      restore_service->LoadTabsFromLastSession();
      if (!restore_service->entries().empty()) {
        const sessions::tab_restore::Type type =
            restore_service->entries().front()->type;
        if (type == sessions::tab_restore::Type::WINDOW) {
          return gfx::RemoveAccelerator(
              l10n_util::GetStringUTF16(IDS_REOPEN_WINDOW));
        }
        if (type == sessions::tab_restore::Type::GROUP) {
          return gfx::RemoveAccelerator(
              l10n_util::GetStringUTF16(IDS_REOPEN_GROUP));
        }
      }
    }
  }
  return l10n_util::GetStringUTF16(kCommands[command_index].title_id);
}

std::u16string DaoCommandBarView::GetCommandDisabledReason(
    int command_index) const {
  if (command_index == 1) {
    return l10n_util::GetStringUTF16(
        IDS_DAO_COMMAND_REOPEN_CLOSED_TAB_UNAVAILABLE);
  }
  if (command_index == 2) {
    return l10n_util::GetStringUTF16(
        IDS_DAO_COMMAND_COPY_CURRENT_LINK_UNAVAILABLE);
  }
  return l10n_util::GetStringUTF16(IDS_DAO_COMMAND_UNAVAILABLE);
}

void DaoCommandBarView::UpdateSuggestions(const AutocompleteInput& input) {
  if (!autocomplete_controller_) {
    return;
  }

  const std::u16string search_terms = NormalizeSearchTerms(user_input_text_);
  const bool arc_style = ArcStyleEnabled();
  const bool recent_tabs =
      arc_style && is_new_tab_mode_ && user_input_text_.empty();
  if (search_terms.empty() && !recent_tabs) {
    ClearSuggestions();
    return;
  }

  const int previously_selected_command = selected_command_id_;
  const bool experimental_ranking_enabled = ExperimentalRankingEnabled();
  std::optional<AutocompleteMatch> previously_selected_match;
  std::optional<SuggestionRow::Kind> previously_selected_non_command_kind;
  if (selection_explicitly_changed_ && previously_selected_command < 0) {
    const SuggestionRow* selected_row = GetSelectedRow();
    if (selected_row && selected_row->kind != SuggestionRow::Kind::kCommand) {
      previously_selected_non_command_kind = selected_row->kind;
      if (selected_row->kind == SuggestionRow::Kind::kAutocomplete &&
          selected_row->index >= 0 &&
          selected_row->index < static_cast<int>(visible_matches_.size())) {
        previously_selected_match = visible_matches_[selected_row->index];
      }
    }
  }
  const bool enhanced_suggestions_enabled = EnhancedSuggestionsEnabled();
  const AutocompleteResult& result = autocomplete_controller_->result();
  const InputPrivacy privacy = GetInputPrivacy(input);
  const GURL& typed_url = TypedUrlForOpen(input, privacy);
  const bool data_url = privacy == InputPrivacy::kDataUrl;
  const bool show_ask_ai =
      !recent_tabs && !command_mode_ && privacy == InputPrivacy::kNormal &&
      AskAiEnabled() && !typed_url.is_valid() &&
      (experimental_ranking_enabled || !LooksLikeURL(user_input_text_));
  visible_matches_.clear();
  displayed_rows_.clear();
  if (arc_style && !command_mode_ && privacy == InputPrivacy::kNormal) {
    visible_matches_ = arc_tab_matches_;
  }
  if (!recent_tabs && !command_mode_ && privacy == InputPrivacy::kNormal) {
    visible_matches_.reserve(visible_matches_.size() + result.size() + 1);
    for (const auto& candidate : result) {
      if (HasCredentials(candidate.destination_url)) {
        continue;
      }
      AutocompleteMatch match = candidate;
      // Saved tab-switch suggestions are history, not live tab identities.
      if (match.type == AutocompleteMatchType::kOpenTab && match.provider &&
          match.provider->type() == AutocompleteProvider::Type::kShortcuts) {
        match.type = AutocompleteMatchType::kHistoryUrl;
      }
      if (match.type == AutocompleteMatchType::kOpenTab) {
        auto [target, inserted] = open_tab_targets_.try_emplace(
            std::make_pair(match.destination_url, match.description),
            tabs::TabHandle::Null());
        if (inserted) {
          target->second = FindOpenTabTarget(match);
        }
        if (arc_style) {
          if (!target->second.Get()) {
            continue;
          }
          match.has_tab_match = true;
          auto local_tabs =
              base::span(visible_matches_).first(arc_tab_matches_.size());
          auto local = std::ranges::find_if(local_tabs, [&](const auto& tab) {
            return tab.destination_url == match.destination_url &&
                   tab.description == match.description;
          });
          if (local != local_tabs.end()) {
            // Keep the recent-tab position and Chromium's deletable duplicates.
            *local = std::move(match);
            continue;
          }
        }
      } else if (arc_style) {
        // Chromium's URL-only tab flag also matches Agent Space windows.
        match.has_tab_match = false;
      }
      visible_matches_.push_back(std::move(match));
    }
  }

  const bool exact_search_is_visible =
      recent_tabs || command_mode_ || privacy == InputPrivacy::kCredentials ||
      std::any_of(visible_matches_.begin(), visible_matches_.end(),
                  [&](const AutocompleteMatch& match) {
                    return IsExactSearchMatch(match, search_terms);
                  });
  if (!exact_search_is_visible) {
    visible_matches_.push_back(CreateExactSearchMatch(search_terms));
  }

  std::vector<SuggestionRow> non_command_rows;
  non_command_rows.reserve(visible_matches_.size() + 1);
  for (size_t i = 0; i < visible_matches_.size(); ++i) {
    non_command_rows.push_back(
        {SuggestionRow::Kind::kAutocomplete, static_cast<int>(i)});
    if (show_ask_ai && i == 0) {
      non_command_rows.push_back({SuggestionRow::Kind::kAskAi, 0});
    }
  }
  if (show_ask_ai && visible_matches_.empty()) {
    non_command_rows.push_back({SuggestionRow::Kind::kAskAi, 0});
  }

  if (arc_style && !typed_url.is_valid() && !recent_tabs && !command_mode_ &&
      privacy == InputPrivacy::kNormal &&
      search_terms.find_first_of(base::kWhitespaceUTF16) == search_terms.npos) {
    const auto prefix = base::i18n::ToLower(search_terms);
    std::stable_partition(
        non_command_rows.begin(), non_command_rows.end(),
        [&](const SuggestionRow& row) {
          if (row.kind != SuggestionRow::Kind::kAutocomplete) {
            return false;
          }
          const auto& match = visible_matches_[row.index];
          switch (match.type) {
            case AutocompleteMatchType::kOpenTab:
            case AutocompleteMatchType::kHistoryUrl:
            case AutocompleteMatchType::kHistoryTitle:
            case AutocompleteMatchType::kHistoryBody:
            case AutocompleteMatchType::kHistoryKeyword:
            case AutocompleteMatchType::kBookmarkTitle:
              return match.destination_url.SchemeIsHTTPOrHTTPS() &&
                     MatchesArcPrefix(match.destination_url, match.description,
                                      prefix);
            default:
              return false;
          }
        });
  }

  const std::vector<int> matching_commands =
      GetMatchingCommandIndices(command_mode_);
  std::vector<SuggestionRow> front_commands;
  std::vector<SuggestionRow> remaining_commands;
  const std::u16string normalized_query = NormalizeCommandText(search_terms);
  for (int command_index : matching_commands) {
    bool exact = false;
    std::vector<std::u16string> terms = CommandTerms(kCommands[command_index]);
    terms.push_back(NormalizeCommandText(GetCommandTitle(command_index)));
    for (const auto& term : terms) {
      exact = exact || term == normalized_query;
    }
    SuggestionRow row{SuggestionRow::Kind::kCommand, command_index,
                      IsCommandEnabled(command_index)};
    if (!command_mode_ && exact && kCommands[command_index].safe_default &&
        row.enabled) {
      front_commands.push_back(row);
    } else if (command_mode_ || row.enabled) {
      remaining_commands.push_back(row);
    }
  }
  if (!command_mode_) {
    if (front_commands.size() >= 2) {
      front_commands.resize(2);
      remaining_commands.clear();
    } else {
      remaining_commands.resize(
          std::min(remaining_commands.size(), 2 - front_commands.size()));
    }
  }

  displayed_rows_.insert(displayed_rows_.end(), front_commands.begin(),
                         front_commands.end());
  if (command_mode_) {
    displayed_rows_.insert(displayed_rows_.end(), remaining_commands.begin(),
                           remaining_commands.end());
  } else {
    if (!non_command_rows.empty()) {
      displayed_rows_.push_back(non_command_rows.front());
    }
    displayed_rows_.insert(displayed_rows_.end(), remaining_commands.begin(),
                           remaining_commands.end());
    displayed_rows_.insert(
        displayed_rows_.end(),
        non_command_rows.begin() + std::min<size_t>(1, non_command_rows.size()),
        non_command_rows.end());
  }

  const bool needs_safe_default =
      !visible_matches_.empty() &&
      !AutocompleteMatch::IsSearchType(visible_matches_.front().type) &&
      visible_matches_.front().destination_url.is_valid() &&
      !IsDirectNavigationScheme(visible_matches_.front().destination_url);
  if (!command_mode_ && !recent_tabs &&
      (typed_url.is_valid() ||
       (privacy == InputPrivacy::kNormal &&
        (experimental_ranking_enabled || needs_safe_default)))) {
    AddTypedInputSuggestion(typed_url, input.parts(),
                            experimental_ranking_enabled);
  }

  ask_ai_row_index_ = -1;
  for (size_t i = 0; i < displayed_rows_.size(); ++i) {
    if (displayed_rows_[i].kind == SuggestionRow::Kind::kAskAi) {
      ask_ai_row_index_ = static_cast<int>(i);
      break;
    }
  }
  visible_suggestion_count_ = static_cast<int>(displayed_rows_.size());
  while (suggestion_views_.size() <
         static_cast<size_t>(visible_suggestion_count_)) {
    const int index = static_cast<int>(suggestion_views_.size());
    suggestion_views_.push_back(dropdown_container_->AddChildView(
        std::make_unique<DaoSuggestionItemView>(
            index,
            base::BindRepeating(&DaoCommandBarView::OnSuggestionClicked,
                                base::Unretained(this)),
            base::BindRepeating(&DaoCommandBarView::OnSuggestionRemoved,
                                base::Unretained(this)),
            browser_->GetProfile())));
  }

  // Check if we have a bookmark model for icon determination
  bookmarks::BookmarkModel* bookmark_model =
      BookmarkModelFactory::GetForBrowserContext(browser_->GetProfile());

  for (int i = 0; i < static_cast<int>(suggestion_views_.size()); ++i) {
    if (i >= visible_suggestion_count_) {
      suggestion_views_[i]->SetVisible(false);
      suggestion_views_[i]->SetSelected(false);
      continue;
    }
    const SuggestionRow& row = displayed_rows_[i];
    suggestion_views_[i]->SetRemovable(
        row.kind == SuggestionRow::Kind::kAutocomplete &&
        visible_matches_[row.index].SupportsDeletion());
    if (row.kind == SuggestionRow::Kind::kAskAi) {
      suggestion_views_[i]->SetAskAiPrompt(
          user_input_text_,
          arc_style || enhanced_suggestions_enabled ||
                  experimental_ranking_enabled
              ? l10n_util::GetStringUTF16(IDS_DAO_SUGGESTION_INTENT_ASK_DAO)
              : std::u16string());
      suggestion_views_[i]->SetVisible(true);
      suggestion_views_[i]->SetSelected(i == selected_index_);
    } else if (row.kind == SuggestionRow::Kind::kCommand) {
      suggestion_views_[i]->SetCommand(
          GetCommandTitle(row.index), kCommands[row.index].icon,
          row.enabled ? std::u16string() : GetCommandDisabledReason(row.index),
          row.enabled);
      suggestion_views_[i]->SetVisible(true);
      suggestion_views_[i]->SetSelected(i == selected_index_);
    } else {
      const AutocompleteMatch& match = visible_matches_[row.index];
      bool is_bookmark =
          bookmark_model && bookmark_model->IsBookmarked(match.destination_url);
      const bool show_intent =
          arc_style || data_url || enhanced_suggestions_enabled ||
          experimental_ranking_enabled ||
          match.type == AutocompleteMatchType::kUrlWhatYouTyped ||
          match.has_tab_match.value_or(false);
      suggestion_views_[i]->SetMatch(
          match, is_bookmark,
          show_intent ? GetIntentLabelForMatch(match) : std::u16string());
      suggestion_views_[i]->SetVisible(true);
      suggestion_views_[i]->SetSelected(i == selected_index_);
    }
  }

  if (visible_suggestion_count_ > 0) {
    dropdown_scroll_view_->SetVisible(true);
    int next_selected_index = -1;
    if (previously_selected_command >= 0) {
      for (size_t i = 0; i < displayed_rows_.size(); ++i) {
        const auto& row = displayed_rows_[i];
        if (row.kind == SuggestionRow::Kind::kCommand &&
            row.index == previously_selected_command && row.enabled) {
          next_selected_index = static_cast<int>(i);
          break;
        }
      }
      if (next_selected_index < 0) {
        command_selection_invalidated_ = true;
      }
    } else if (previously_selected_non_command_kind.has_value()) {
      for (size_t i = 0; i < displayed_rows_.size(); ++i) {
        const SuggestionRow& row = displayed_rows_[i];
        if (row.kind != *previously_selected_non_command_kind) {
          continue;
        }
        if (row.kind == SuggestionRow::Kind::kAskAi) {
          next_selected_index = static_cast<int>(i);
          break;
        }
        const AutocompleteMatch& match = visible_matches_[row.index];
        const auto action_kind = [](const AutocompleteMatch& candidate) {
          if (candidate.type == AutocompleteMatchType::kOpenTab) {
            return 0;
          }
          if (candidate.has_tab_match.value_or(false)) {
            return 1;
          }
          return AutocompleteMatch::IsSearchType(candidate.type) ? 2 : 3;
        };
        if (!previously_selected_match ||
            action_kind(match) != action_kind(*previously_selected_match) ||
            (match.type == AutocompleteMatchType::kOpenTab &&
             match.description != previously_selected_match->description)) {
          continue;
        }
        // Providers may reformat completion text for the same destination.
        if (match.destination_url ==
                previously_selected_match->destination_url &&
            (match.destination_url.is_valid() ||
             match.fill_into_edit ==
                 previously_selected_match->fill_into_edit)) {
          next_selected_index = static_cast<int>(i);
          break;
        }
      }
      if (next_selected_index < 0) {
        selection_explicitly_changed_ = false;
      }
    }
    if (next_selected_index < 0 && !data_url && experimental_ranking_enabled &&
        !command_mode_ && !suggestion_rejected_) {
      selection_explicitly_changed_ = false;
      command_selection_invalidated_ = false;
      next_selected_index = 0;
    }
    if (next_selected_index < 0 && previously_selected_command < 0 &&
        !command_selection_invalidated_) {
      if (command_mode_) {
        next_selected_index = GetNextEnabledIndex(-1, 1);
      } else if (!data_url && !suggestion_rejected_) {
        next_selected_index = 0;
      }
    }

    // Refresh even when the selected index is unchanged because async
    // providers can replace the match that backs the same visible row. An
    // automatically highlighted row does not preview into the textfield until
    // the user explicitly browses or accepts it.
    SetSelectedIndex(next_selected_index, false);
  } else {
    dropdown_scroll_view_->SetVisible(false);
    ClearSelectionPreview(true);
  }

  InvalidateLayout();
}

AutocompleteInput DaoCommandBarView::CreateAutocompleteInput(
    const std::u16string& text) const {
  // Pass the caret position via the cursor_position constructor. Some
  // providers (notably HistoryURL) suppress inline_autocompletion entirely
  // when the cursor is unspecified, which breaks the stability that ghost
  // text depends on.
  return AutocompleteInput(
      text, /*cursor_position=*/text.length(),
      metrics::OmniboxEventProto::INSTANT_NTP_WITH_OMNIBOX_AS_STARTING_FOCUS,
      *scheme_classifier_);
}

void DaoCommandBarView::AddTypedInputSuggestion(const GURL& typed_url,
                                                const url::Parsed& parts,
                                                bool experimental) {
  AutocompleteMatch typed_match(nullptr, 0, false,
                                AutocompleteMatchType::kUrlWhatYouTyped);
  GURL upgraded_url;
  if (typed_url.is_valid()) {
    typed_match.destination_url = typed_url;
    if (HasCredentials(typed_url)) {
      typed_match.contents =
          base::UTF8ToUTF16(net::RemoveCredentialsFromUrl(typed_url).spec());
      // Empty fill_into_edit keeps the user's own input when accepting with
      // Tab.
    } else {
      typed_match.contents = typed_match.fill_into_edit = user_input_text_;
    }
    // Match HTTPS history to a public host typed without a scheme or port.
    if (typed_url.SchemeIs(url::kHttpScheme) && !parts.scheme.is_nonempty() &&
        !parts.port.is_nonempty() && !typed_url.HostIsIPAddress() &&
        !net::IsHostnameNonUnique(typed_url.host())) {
      GURL::Replacements replacements;
      replacements.SetSchemeStr(url::kHttpsScheme);
      upgraded_url = typed_url.ReplaceComponents(replacements);
    }
    typed_match.contents_class = {
        {0, AutocompleteMatch::ACMatchClassification::URL}};
  } else {
    typed_match = CreateExactSearchMatch(user_input_text_);
  }

  // Keep a same-origin completion first and the exact address directly below,
  // unless the user just deleted text or rejected suggested completion.
  bool keep_completion_first = false;
  if (typed_url.is_valid() && !experimental && !ArcStyleEnabled() &&
      !suppress_ghost_for_current_query_ && !suggestion_rejected_ &&
      !displayed_rows_.empty() &&
      displayed_rows_.front().kind == SuggestionRow::Kind::kAutocomplete) {
    const auto& first = visible_matches_[displayed_rows_.front().index];
    keep_completion_first =
        first.allowed_to_be_default_match &&
        !AutocompleteMatch::IsSearchType(first.type) &&
        first.destination_url != typed_url &&
        first.destination_url != upgraded_url &&
        (url::IsSameOriginWith(typed_url, first.destination_url) ||
         (upgraded_url.is_valid() &&
          url::IsSameOriginWith(upgraded_url, first.destination_url))) &&
        !InlineCompletionForMatch(first, user_input_text_).empty();
  }
  const auto is_tab = [](const AutocompleteMatch& match) {
    return match.type == AutocompleteMatchType::kOpenTab ||
           match.has_tab_match.value_or(false);
  };
  std::erase_if(displayed_rows_, [&](const SuggestionRow& row) {
    if (row.kind != SuggestionRow::Kind::kAutocomplete) {
      return false;
    }
    const auto& match = visible_matches_[row.index];
    // Keyword searches can share edit text while targeting a different search.
    if (is_tab(match) || match.from_keyword ||
        match.type == AutocompleteMatchType::kSearchOtherEngine) {
      return false;
    }
    const bool duplicate = typed_url.is_valid()
                               ? !AutocompleteMatch::IsSearchType(match.type) &&
                                     (match.destination_url == typed_url ||
                                      (upgraded_url.is_valid() &&
                                       match.destination_url == upgraded_url))
                               : IsExactSearchMatch(match, user_input_text_);
    if (duplicate) {
      // Preserve the provider records used by Chromium's deletion path.
      typed_match.duplicate_matches.insert(typed_match.duplicate_matches.end(),
                                           match.duplicate_matches.begin(),
                                           match.duplicate_matches.end());
      if (match.deletable) {
        typed_match.duplicate_matches.push_back(match);
      }
    }
    return duplicate;
  });

  const auto priority = [&](const SuggestionRow& row) {
    if (row.kind == SuggestionRow::Kind::kCommand) {
      return 1;
    }
    if (row.kind == SuggestionRow::Kind::kAskAi) {
      return 2;
    }
    return is_tab(visible_matches_[row.index]) ? 0 : 3;
  };
  if (experimental) {
    std::stable_sort(displayed_rows_.begin(), displayed_rows_.end(),
                     [&](const SuggestionRow& lhs, const SuggestionRow& rhs) {
                       return priority(lhs) < priority(rhs);
                     });
  }
  const int typed_index = static_cast<int>(visible_matches_.size());
  visible_matches_.push_back(std::move(typed_match));
  displayed_rows_.insert(
      displayed_rows_.begin() + (keep_completion_first ? 1 : 0),
      {SuggestionRow::Kind::kAutocomplete, typed_index});
}

std::u16string DaoCommandBarView::GetIntentLabelForMatch(
    const AutocompleteMatch& match) const {
  if (match.has_tab_match.value_or(false)) {
    return l10n_util::GetStringUTF16(IDS_DAO_SUGGESTION_INTENT_SWITCH_TAB);
  }

  if (AutocompleteMatch::IsSearchType(match.type)) {
    return l10n_util::GetStringUTF16(IDS_DAO_SUGGESTION_INTENT_SEARCH);
  }

  return l10n_util::GetStringUTF16(IDS_DAO_SUGGESTION_INTENT_OPEN);
}

GURL DaoCommandBarView::GetSearchUrl(const std::u16string& search_terms) const {
  const std::u16string normalized_terms = NormalizeSearchTerms(search_terms);
  if (normalized_terms.empty()) {
    return GURL();
  }

  TemplateURLService* template_url_service =
      TemplateURLServiceFactory::GetForProfile(browser_->GetProfile());
  const TemplateURL* default_provider =
      template_url_service ? template_url_service->GetDefaultSearchProvider()
                           : nullptr;
  if (default_provider && default_provider->SupportsReplacement(
                              template_url_service->search_terms_data())) {
    GURL url = default_provider->GenerateSearchURL(
        template_url_service->search_terms_data(), normalized_terms);
    if (url.is_valid()) {
      return url;
    }
  }

  return GURL(
      "https://www.google.com/search?q=" +
      base::EscapeQueryParamValue(base::UTF16ToUTF8(normalized_terms), true));
}

AutocompleteMatch DaoCommandBarView::CreateExactSearchMatch(
    const std::u16string& search_terms) const {
  const std::u16string normalized_terms = NormalizeSearchTerms(search_terms);
  AutocompleteMatch match(nullptr, 0, false,
                          AutocompleteMatchType::kSearchWhatYouTyped);
  match.fill_into_edit = normalized_terms;
  match.contents = normalized_terms;
  match.contents_class = {{0, AutocompleteMatch::ACMatchClassification::NONE}};
  match.destination_url = GetSearchUrl(normalized_terms);
  auto* service =
      TemplateURLServiceFactory::GetForProfile(browser_->GetProfile());
  const auto* provider = service ? service->GetDefaultSearchProvider() : nullptr;
  if (provider && provider->SupportsReplacement(service->search_terms_data())) {
    match.keyword = provider->keyword();
  }
  return match;
}

bool DaoCommandBarView::IsExactSearchMatch(
    const AutocompleteMatch& match,
    const std::u16string& search_terms) const {
  return AutocompleteMatch::IsSearchType(match.type) &&
         !match.from_keyword &&
         match.type != AutocompleteMatchType::kSearchOtherEngine &&
         !match.has_tab_match.value_or(false) &&
         match.destination_url.is_valid() &&
         NormalizeSearchTerms(match.fill_into_edit) ==
             NormalizeSearchTerms(search_terms);
}

std::u16string DaoCommandBarView::GetInlineAutocompletionForResult() const {
  if (ExperimentalRankingEnabled() || ArcStyleEnabled() ||
      !autocomplete_controller_ || selection_preview_active_ ||
      suppress_ghost_for_current_query_ || suggestion_rejected_ ||
      user_input_text_.empty()) {
    return std::u16string();
  }

  const SuggestionRow* selected_row = GetSelectedRow();
  if (selected_row && selected_row->kind == SuggestionRow::Kind::kCommand) {
    return std::u16string();
  }

  const AutocompleteMatch* default_match =
      GetSelectedVisibleAutocompleteMatch();
  if (!default_match || !default_match->allowed_to_be_default_match) {
    return std::u16string();
  }

  if (!IsAutocompleteResultStableForInlineAutocompletion()) {
    return std::u16string();
  }

  return InlineCompletionForMatch(*default_match, user_input_text_);
}

bool DaoCommandBarView::IsAutocompleteResultStableForInlineAutocompletion()
    const {
  if (autocomplete_update_type_for_testing_.has_value()) {
    // Mirror AutocompleteController::done(). kLastAsyncPassExceptDoc still
    // waits for the doc provider and can carry transient inline text.
    return *autocomplete_update_type_for_testing_ ==
               AutocompleteController::UpdateType::kNone ||
           *autocomplete_update_type_for_testing_ ==
               AutocompleteController::UpdateType::kSyncPassOnly ||
           *autocomplete_update_type_for_testing_ ==
               AutocompleteController::UpdateType::kLastAsyncPass ||
           *autocomplete_update_type_for_testing_ ==
               AutocompleteController::UpdateType::kStop ||
           *autocomplete_update_type_for_testing_ ==
               AutocompleteController::UpdateType::kMatchDeletion;
  }

  if (!autocomplete_controller_) {
    return false;
  }

  return autocomplete_controller_->done();
}

const AutocompleteMatch*
DaoCommandBarView::GetSelectedVisibleAutocompleteMatch() const {
  const SuggestionRow* row = GetSelectedRow();
  if (!row || row->kind != SuggestionRow::Kind::kAutocomplete) {
    return nullptr;
  }
  if (row->index >= 0 &&
      row->index < static_cast<int>(visible_matches_.size())) {
    return &visible_matches_[row->index];
  }

  return nullptr;
}

const DaoCommandBarView::SuggestionRow* DaoCommandBarView::GetSelectedRow()
    const {
  if (selected_index_ < 0 ||
      selected_index_ >= static_cast<int>(displayed_rows_.size())) {
    return nullptr;
  }
  return &displayed_rows_[selected_index_];
}

std::u16string DaoCommandBarView::GetSelectionPreviewText() const {
  if (selected_index_ < 0 ||
      selected_index_ >= visible_suggestion_count_) {
    return std::u16string();
  }

  const SuggestionRow* row = GetSelectedRow();
  if (!row) {
    return std::u16string();
  }
  if (row->kind == SuggestionRow::Kind::kAskAi) {
    return user_input_text_;
  }
  if (row->kind == SuggestionRow::Kind::kCommand) {
    return GetCommandTitle(row->index);
  }

  const AutocompleteMatch* selected_match =
      GetSelectedVisibleAutocompleteMatch();
  if (!selected_match ||
      IsExactSearchMatch(*selected_match, user_input_text_) ||
      selected_match->fill_into_edit.empty()) {
    return user_input_text_;
  }

  return selected_match->fill_into_edit;
}

void DaoCommandBarView::UpdateSelectionPreview() {
  if (ExperimentalRankingEnabled() || ArcStyleEnabled() ||
      selected_index_ < 0 || selected_index_ >= visible_suggestion_count_) {
    ClearSelectionPreview(true);
    return;
  }

  std::u16string preview = GetSelectionPreviewText();
  if (preview.empty()) {
    ClearSelectionPreview(true);
    return;
  }

  const bool preview_rejected =
      !selection_explicitly_changed_ &&
      (suppress_ghost_for_current_query_ ||
       suggestion_rejected_);
  if (preview_rejected) {
    ClearSelectionPreview(true);
    return;
  }

  selection_preview_text_ = std::move(preview);
  selection_preview_active_ = true;
  inline_autocompletion_.clear();

  updating_textfield_ = true;
  textfield_->SetText(selection_preview_text_);
  if (base::StartsWith(selection_preview_text_, user_input_text_,
                       base::CompareCase::SENSITIVE)) {
    textfield_->SetSelectedRange(gfx::Range(
        user_input_text_.length(), selection_preview_text_.length()));
  } else {
    textfield_->SetSelectedRange(
        gfx::Range(selection_preview_text_.length()));
  }
  updating_textfield_ = false;
}

void DaoCommandBarView::ClearSelectionPreview(bool restore_user_input) {
  const bool was_active = selection_preview_active_;
  selection_preview_active_ = false;
  selection_preview_text_.clear();

  if (!restore_user_input || !was_active || !textfield_) {
    return;
  }

  updating_textfield_ = true;
  textfield_->SetText(user_input_text_);
  textfield_->SetSelectedRange(gfx::Range(user_input_text_.length()));
  updating_textfield_ = false;
}

void DaoCommandBarView::AcceptSelectionPreview() {
  if (!selection_preview_active_) {
    return;
  }

  const std::u16string accepted_text = selection_preview_text_;
  FillInput(accepted_text);
}

void DaoCommandBarView::UpdateInlineAutocompletion() {
  // Replacing the Textfield contents while an IME composition is active can
  // cancel or corrupt the composition. The committed edit will start another
  // autocomplete request, so defer inline completion until that result tick.
  if (textfield_ && textfield_->IsIMEComposing()) {
    return;
  }

  std::u16string inline_autocompletion =
      GetInlineAutocompletionForResult();
  if (inline_autocompletion == inline_autocompletion_) {
    // Preserve a user-created selection such as Select All when an async
    // provider republishes the same completion.
    return;
  }

  const std::u16string previous_display_text =
      user_input_text_ + inline_autocompletion_;
  inline_autocompletion_ = std::move(inline_autocompletion);
  if (!textfield_ || selection_preview_active_) {
    return;
  }

  updating_textfield_ = true;
  if (inline_autocompletion_.empty()) {
    if (std::u16string(textfield_->GetText()) == previous_display_text) {
      textfield_->SetText(user_input_text_);
      textfield_->SetSelectedRange(gfx::Range(user_input_text_.length()));
    }
  } else {
    const std::u16string display_text =
        user_input_text_ + inline_autocompletion_;
    // Match Chromium's Omnibox model: the full completion lives in the
    // Textfield while a reversed selection keeps the caret at the end of the
    // user's typed prefix. This makes Select All, copy, and replacement edits
    // naturally include the completion. Pre-scrolling around that caret keeps
    // a long suffix from pushing the typed prefix out of view.
    SetTextAndSelectedRangeKeepingCaretVisible(
        textfield_, display_text,
        gfx::Range(display_text.length(), user_input_text_.length()));
  }
  updating_textfield_ = false;
}

void DaoCommandBarView::ClearInlineAutocompletion(bool restore_user_input) {
  if (inline_autocompletion_.empty()) {
    return;
  }

  const std::u16string display_text =
      user_input_text_ + inline_autocompletion_;
  inline_autocompletion_.clear();
  if (!restore_user_input || !textfield_ ||
      std::u16string(textfield_->GetText()) != display_text) {
    return;
  }

  updating_textfield_ = true;
  textfield_->SetText(user_input_text_);
  textfield_->SetSelectedRange(gfx::Range(user_input_text_.length()));
  updating_textfield_ = false;
}

void DaoCommandBarView::UpdateInputIcon() {
  if (!favicon_icon_) {
    return;
  }

  // Cancel any pending favicon request for the input icon
  icon_favicon_tracker_.TryCancelAll();
  pending_icon_favicon_url_ = GURL();

  const SkColor icon_color = SuggestionIconColor();

  if (const SuggestionRow* row = GetSelectedRow();
      row && row->kind == SuggestionRow::Kind::kCommand) {
    favicon_icon_->SetImage(ui::ImageModel::FromImageSkia(
        CreateLucideImageSkia(kCommands[row->index].icon, 18, icon_color)));
    favicon_icon_->SetVisible(true);
    return;
  }

  // Ask-AI row is selected: mirror the sparkle icon shown on that row into
  // the input-field icon so the glyph the user is about to commit is
  // visible before they press Enter.
  if (selected_index_ >= 0 && selected_index_ == ask_ai_row_index_) {
    favicon_icon_->SetImage(ui::ImageModel::FromImageSkia(
        CreateLucideImageSkia(LucideIcon::kSparkles, 18, icon_color)));
    favicon_icon_->SetVisible(true);
    return;
  }

  // If there's a selected autocomplete match, use its type.
  if (const AutocompleteMatch* selected_match =
          GetSelectedVisibleAutocompleteMatch()) {
    const AutocompleteMatch& match = *selected_match;
    bool is_search = AutocompleteMatch::IsSearchType(match.type);
    if (is_search) {
      favicon_icon_->SetImage(
          ui::ImageModel::FromImageSkia(gfx::CreateVectorIcon(
              vector_icons::kSearchChromeRefreshOldIcon, 18, icon_color)));
    } else {
      // Set page icon as immediate fallback, then try loading favicon
      favicon_icon_->SetImage(
          ui::ImageModel::FromImageSkia(gfx::CreateVectorIcon(
              omnibox::kPageChromeRefreshOldIcon, 18, icon_color)));

      if (match.destination_url.is_valid() &&
          match.destination_url.SchemeIsHTTPOrHTTPS()) {
        favicon::FaviconService* favicon_service =
            FaviconServiceFactory::GetForProfile(
                browser_->GetProfile(), ServiceAccessType::EXPLICIT_ACCESS);
        if (favicon_service) {
          pending_icon_favicon_url_ = match.destination_url;
          favicon_service->GetFaviconImageForPageURL(
              match.destination_url,
              base::BindOnce(&DaoCommandBarView::OnInputFaviconFetched,
                             base::Unretained(this), match.destination_url),
              &icon_favicon_tracker_);
        }
      }
    }
    favicon_icon_->SetVisible(true);
    return;
  }

  // Fallback: determine icon from input text
  if (user_input_text_.empty()) {
    favicon_icon_->SetImage(ui::ImageModel::FromImageSkia(gfx::CreateVectorIcon(
        vector_icons::kSearchChromeRefreshOldIcon, 18, icon_color)));
  } else if (LooksLikeURL(user_input_text_)) {
    favicon_icon_->SetImage(ui::ImageModel::FromImageSkia(gfx::CreateVectorIcon(
        omnibox::kPageChromeRefreshOldIcon, 18, icon_color)));
  } else {
    favicon_icon_->SetImage(ui::ImageModel::FromImageSkia(gfx::CreateVectorIcon(
        vector_icons::kSearchChromeRefreshOldIcon, 18, icon_color)));
  }
  favicon_icon_->SetVisible(true);
}

void DaoCommandBarView::OnInputFaviconFetched(
    const GURL& page_url,
    const favicon_base::FaviconImageResult& result) {
  // Ignore stale callbacks
  if (page_url != pending_icon_favicon_url_) {
    return;
  }
  pending_icon_favicon_url_ = GURL();

  if (result.image.IsEmpty() || !favicon_icon_) {
    return;  // Keep the vector icon fallback
  }

  gfx::ImageSkia favicon = result.image.AsImageSkia();
  favicon_icon_->SetImage(ui::ImageModel::FromImageSkia(
      gfx::ImageSkiaOperations::CreateResizedImage(
          favicon, skia::ImageOperations::RESIZE_BEST, gfx::Size(18, 18))));
}

void DaoCommandBarView::SetUserInputAndInlineAutocompletionForTesting(
    const std::u16string& user_input,
    const std::u16string& inline_autocompletion) {
  ClearSelectionPreview(false);
  user_input_text_ = user_input;
  inline_autocompletion_ = inline_autocompletion;
  suppress_ghost_for_current_query_ = false;
  suggestion_rejected_ = false;
  selected_index_ = -1;
  selection_explicitly_changed_ = false;
  autocomplete_start_count_for_testing_ = 0;
  ask_ai_row_index_ = -1;
  visible_matches_.clear();
  open_tab_targets_.clear();
  arc_tab_matches_.clear();

  const std::u16string display_text = user_input + inline_autocompletion;
  updating_textfield_ = true;
  if (inline_autocompletion.empty()) {
    textfield_->SetText(display_text);
    textfield_->SetSelectedRange(gfx::Range(user_input.length()));
  } else {
    SetTextAndSelectedRangeKeepingCaretVisible(
        textfield_, display_text,
        gfx::Range(display_text.length(), user_input.length()));
  }
  updating_textfield_ = false;
  textfield_->RequestFocus();

  UpdateInputIcon();
}

void DaoCommandBarView::SetAutocompleteMatchesForTesting(
    const ACMatches& matches) {
  autocomplete_update_type_for_testing_.reset();
  InitAutocompleteController();
  AutocompleteResult& result =
      const_cast<AutocompleteResult&>(autocomplete_controller_->result());
  result.Reset();
  result.AppendMatches(matches);
  UpdateSuggestions(CreateAutocompleteInput(user_input_text_));
  UpdateInlineAutocompletion();
}

void DaoCommandBarView::SetAutocompleteMatchesForTesting(
    const ACMatches& matches,
    bool autocomplete_done) {
  SetAutocompleteMatchesForTesting(
      matches, autocomplete_done
                   ? AutocompleteController::UpdateType::kLastAsyncPass
                   : AutocompleteController::UpdateType::kAsyncPass);
}

void DaoCommandBarView::SetAutocompleteMatchesForTesting(
    const ACMatches& matches,
    AutocompleteController::UpdateType update_type) {
  autocomplete_update_type_for_testing_ = update_type;
  InitAutocompleteController();
  AutocompleteResult& result =
      const_cast<AutocompleteResult&>(autocomplete_controller_->result());
  result.Reset();
  result.AppendMatches(matches);
  UpdateSuggestions(CreateAutocompleteInput(user_input_text_));
  UpdateInlineAutocompletion();
}

std::u16string DaoCommandBarView::GetVisibleSuggestionTitleForTesting(
    int index) const {
  if (index < 0 || index >= static_cast<int>(displayed_rows_.size())) {
    return std::u16string();
  }
  const SuggestionRow& row = displayed_rows_[index];
  if (row.kind == SuggestionRow::Kind::kCommand) {
    return GetCommandTitle(row.index);
  }
  if (row.kind == SuggestionRow::Kind::kAutocomplete) {
    return visible_matches_[row.index].contents;
  }
  return l10n_util::GetStringFUTF16(IDS_DAO_SUGGESTION_ASK_AI,
                                    user_input_text_);
}

bool DaoCommandBarView::IsVisibleSuggestionCommandForTesting(int index) const {
  return index >= 0 && index < static_cast<int>(displayed_rows_.size()) &&
         displayed_rows_[index].kind == SuggestionRow::Kind::kCommand;
}

bool DaoCommandBarView::HasVisibleCommandForTesting() const {
  return std::any_of(displayed_rows_.begin(), displayed_rows_.end(),
                     [](const SuggestionRow& row) {
                       return row.kind == SuggestionRow::Kind::kCommand;
                     });
}

bool DaoCommandBarView::IsVisibleSuggestionEnabledForTesting(int index) const {
  return index >= 0 && index < static_cast<int>(displayed_rows_.size()) &&
         displayed_rows_[index].enabled;
}

bool DaoCommandBarView::IsSelectedCommandForTesting() const {
  const SuggestionRow* row = GetSelectedRow();
  return row && row->kind == SuggestionRow::Kind::kCommand;
}

int DaoCommandBarView::GetSelectedCommandIdForTesting() const {
  return selected_command_id_;
}

int DaoCommandBarView::GetNextEnabledIndex(int start, int direction) const {
  if (displayed_rows_.empty()) {
    return -1;
  }
  int index = start < 0 && direction < 0 ? 0 : start;
  for (size_t i = 0; i < displayed_rows_.size(); ++i) {
    index = (index + direction + static_cast<int>(displayed_rows_.size())) %
            static_cast<int>(displayed_rows_.size());
    if (displayed_rows_[index].enabled) {
      return index;
    }
  }
  return -1;
}

void DaoCommandBarView::ExecuteSystemCommand(int command_index) {
  if (command_index < 0 ||
      command_index >= static_cast<int>(kCommands.size())) {
    return;
  }

  const CommandDefinition& command = kCommands[command_index];
  base::WeakPtr<content::WebContents> target = command_target_;
  const bool enabled = IsCommandEnabled(command_index);
  if (!enabled && command.action != CommandAction::kCopyCurrentLink) {
    return;
  }

  Hide();
  switch (command.action) {
    case CommandAction::kBrowserCommand:
      chrome::ExecuteCommand(browser_, command.command_id);
      return;
    case CommandAction::kCopyCurrentLink:
      CopyTabUrl(browser_, target.get());
      return;
    case CommandAction::kAgentSettings:
      chrome::ShowSettingsSubPage(browser_, "agent");
      return;
  }
}

void DaoCommandBarView::SetSelectedIndex(int index, bool user_initiated) {
  if (index >= 0 && (index >= static_cast<int>(displayed_rows_.size()) ||
                     !displayed_rows_[index].enabled)) {
    index = -1;
  }
  if (user_initiated) {
    command_selection_invalidated_ = false;
    selection_explicitly_changed_ = true;
    suppress_ghost_for_current_query_ = false;
    suggestion_rejected_ = false;
  }

  if (index != selected_index_) {
    // Deselect old
    if (selected_index_ >= 0 &&
        selected_index_ < static_cast<int>(suggestion_views_.size())) {
      suggestion_views_[selected_index_]->SetSelected(false);
    }

    selected_index_ = index;

    // Select new
    if (selected_index_ >= 0 &&
        selected_index_ < static_cast<int>(suggestion_views_.size())) {
      suggestion_views_[selected_index_]->SetSelected(true);
      suggestion_views_[selected_index_]->ScrollViewToVisible();
    }
  }

  selected_command_id_ = -1;
  if (const SuggestionRow* row = GetSelectedRow();
      row && row->kind == SuggestionRow::Kind::kCommand) {
    selected_command_id_ = row->index;
  }

  if (selection_explicitly_changed_) {
    UpdateSelectionPreview();
  } else {
    // Automatic highlighting can supply a selected inline suffix, but only an
    // explicit selection may replace the query with a full row preview.
    ClearSelectionPreview(true);
  }

  // Update the input icon to reflect the selected match type
  UpdateInputIcon();
}

void DaoCommandBarView::ApplySelectedSuggestion() {
  if (user_input_text_.empty()) {
    const auto* match = GetSelectedVisibleAutocompleteMatch();
    if (ArcStyleEnabled() && match &&
        match->type == AutocompleteMatchType::kOpenTab) {
      SwitchToOpenTab(*match);
      return;
    }
    Dismiss();
    return;
  }

  if (const SuggestionRow* row = GetSelectedRow();
      row && row->kind == SuggestionRow::Kind::kCommand && row->enabled) {
    ExecuteSystemCommand(row->index);
    return;
  }
  if (command_mode_) {
    return;
  }

  if (selected_index_ >= 0 && selected_index_ == ask_ai_row_index_) {
    SubmitAskAi(user_input_text_);
    return;
  }

  Navigate(GetSelectedVisibleAutocompleteMatch());
}

void DaoCommandBarView::SubmitAskAi(const std::u16string& prompt) {
  StopAutocomplete();
  dropdown_scroll_view_->SetVisible(false);
  visible_suggestion_count_ = 0;
  ask_ai_row_index_ = -1;

  // Cmd+T (new-tab mode) opens a fresh standalone agent question, so the
  // current page context is intentionally NOT attached. Cmd+L opens the
  // command bar over the current tab, so the page context IS attached
  // (the user is asking about the page they're on). Capture the mode now,
  // before the reset below clears it.
  const bool include_page_context = !is_new_tab_mode_;

  if (is_new_tab_mode_) {
    SetNewTabButtonHighlight(false);
    is_new_tab_mode_ = false;
  }

  SetVisible(false);
  SetWebContentEventProcessing(true);

  BrowserView* browser_view = BrowserView::GetBrowserViewForBrowser(browser_);
  if (browser_view && browser_view->dao_agent_sidebar()) {
    browser_view->dao_agent_sidebar()->ExpandAndSubmitPrompt(
        prompt, include_page_context);
    // Keep the right-side sidebar layout + address-bar chat-button state
    // in sync with the freshly-expanded agent panel.
    browser_view->InvalidateLayout();
    if (browser_view->dao_address_bar()) {
      browser_view->dao_address_bar()->SetChatButtonHighlighted(true);
    }
  }
}

void DaoCommandBarView::RecordShortcut(const AutocompleteMatch& match) {
  if (HasCredentials(match.destination_url) ||
      IsDataUrl(match.destination_url)) {
    return;
  }
  // Chromium cannot replay a search shortcut without its engine identity.
  if (AutocompleteMatch::IsSearchType(match.type) && match.keyword.empty()) {
    return;
  }
  // Unlike Chromium, which records after the navigation commits
  // successfully (ChromeOmniboxNavigationObserver), Dao records at
  // accept time. A shortcut for an occasionally failing navigation is
  // harmless — its relevance decays when unused.
  scoped_refptr<ShortcutsBackend> shortcuts_backend =
      ShortcutsBackendFactory::GetForProfile(browser_->GetProfile());
  // Can be null in incognito.
  if (!shortcuts_backend) {
    return;
  }
  shortcuts_backend->AddOrUpdateShortcut(user_input_text_, match);
}

tabs::TabHandle DaoCommandBarView::FindOpenTabTarget(
    const AutocompleteMatch& match) const {
  const bool arc_style = ArcStyleEnabled();
  auto* active_browser =
      arc_style ? browser_.get()
                : GetLastActiveBrowserWindowInterfaceWithAnyProfile();
  auto* active_contents = active_browser
                              ? active_browser->GetTabStripModel()
                                    ->GetActiveWebContents()
                              : nullptr;
  for (auto* candidate : GetAllBrowserWindowInterfaces()) {
    if (candidate->GetProfile() != browser_->GetProfile() ||
        candidate->IsDeleteScheduled() ||
        (arc_style && !IsArcTabWindow(candidate))) {
      continue;
    }
    auto* model = candidate->GetTabStripModel();
    for (int index = 0; index < model->count(); ++index) {
      auto* tab = model->GetTabAtIndex(index);
      auto* contents = tab->GetContents();
      if (contents != active_contents &&
          contents->GetLastCommittedURL() == match.destination_url &&
          (!arc_style || contents->GetVisibleURL() == match.destination_url) &&
          contents->GetTitle() == match.description) {
        return tab->GetHandle();
      }
    }
  }
  return tabs::TabHandle::Null();
}

tabs::TabHandle DaoCommandBarView::FindOpenTabTargetByUrl(
    const GURL& url) const {
  if (!url.is_valid()) {
    return tabs::TabHandle::Null();
  }
  auto* active_contents =
      browser_->GetTabStripModel()->GetActiveWebContents();
  auto find_in_window = [&](BrowserWindowInterface* candidate) {
    auto* model = candidate->GetTabStripModel();
    for (int index = 0; index < model->count(); ++index) {
      auto* tab = model->GetTabAtIndex(index);
      auto* contents = tab->GetContents();
      if (contents != active_contents && contents->GetVisibleURL() == url) {
        return tab->GetHandle();
      }
    }
    return tabs::TabHandle::Null();
  };
  // Prefer a matching tab already in the current window before migrating one.
  if (IsArcTabWindow(browser_)) {
    if (auto handle = find_in_window(browser_); handle.Get()) {
      return handle;
    }
  }
  for (auto* candidate : GetAllBrowserWindowInterfaces()) {
    if (candidate == browser_ ||
        candidate->GetProfile() != browser_->GetProfile() ||
        candidate->IsDeleteScheduled() || !IsArcTabWindow(candidate)) {
      continue;
    }
    if (auto handle = find_in_window(candidate); handle.Get()) {
      return handle;
    }
  }
  return tabs::TabHandle::Null();
}

void DaoCommandBarView::SwitchToOpenTab(const AutocompleteMatch& match) {
  const auto target = open_tab_targets_.find(
      std::make_pair(match.destination_url, match.description));
  const auto handle = target == open_tab_targets_.end()
                          ? tabs::TabHandle::Null()
                          : target->second;
  const AutocompleteMatch accepted_match = match;
  const bool from_new_tab_mode = is_new_tab_mode_;
  // Hide can publish autocomplete updates, so retain values before clearing.
  Hide();
  auto* tab = handle.Get();
  auto* target_browser = tab ? tab->GetBrowserWindowInterface() : nullptr;
  if (!target_browser || target_browser->IsDeleteScheduled() ||
      target_browser->GetProfile() != browser_->GetProfile() ||
      (ArcStyleEnabled() && !IsArcTabWindow(target_browser)) ||
      tab->GetContents()->GetVisibleURL() != accepted_match.destination_url) {
    return;
  }
  auto* model = target_browser->GetTabStripModel();
  const int index = model->GetIndexOfTab(tab);
  if (index < 0) {
    return;
  }
  if (!user_input_text_.empty()) {
    RecordShortcut(accepted_match);
  }
  if (from_new_tab_mode) {
    DaoSidebarUIHandler::MoveOpenTabToTopAndActivate(browser_, tab);
    return;
  }
  model->ActivateTabAt(index);
  if (target_browser->GetWindow()) {
    target_browser->GetWindow()->Activate();
  }
  tab->GetContents()->Focus();
}

void DaoCommandBarView::OnSuggestionClicked(int index) {
  SetSelectedIndex(index, true);
  ApplySelectedSuggestion();
}

void DaoCommandBarView::OnSuggestionRemoved(int index) {
  if (!autocomplete_controller_ || index < 0 ||
      index >= static_cast<int>(displayed_rows_.size())) {
    return;
  }
  const SuggestionRow& row = displayed_rows_[index];
  if (row.kind != SuggestionRow::Kind::kAutocomplete ||
      !visible_matches_[row.index].SupportsDeletion()) {
    return;
  }
  // Stopping and deleting can refresh the rows synchronously.
  const AutocompleteMatch match = visible_matches_[row.index];
  autocomplete_controller_->Stop(AutocompleteStopReason::kInteraction);
  ClearSelectionPreview(true);
  ClearInlineAutocompletion(true);
  selection_explicitly_changed_ = false;
  autocomplete_controller_->DeleteMatch(match);
  textfield_->RequestFocus();
}

void DaoCommandBarView::Navigate(const AutocompleteMatch* match) {
  const AutocompleteInput input = CreateAutocompleteInput(user_input_text_);
  const InputPrivacy privacy = GetInputPrivacy(input);
  const GURL& typed_url = TypedUrlForOpen(input, privacy);
  if (privacy == InputPrivacy::kCredentials &&
      (!typed_url.is_valid() ||
       (match && match->destination_url != typed_url))) {
    return;
  }
  if (privacy == InputPrivacy::kDataUrl &&
      (!selection_explicitly_changed_ || !match ||
       !match->destination_url.is_valid())) {
    return;
  }
  if (match && match->type == AutocompleteMatchType::kOpenTab &&
      privacy == InputPrivacy::kNormal) {
    SwitchToOpenTab(*match);
    return;
  }

  const bool use_match = match && match->destination_url.is_valid();
  GURL url = use_match ? match->destination_url : typed_url;
  if (!url.is_valid() && privacy == InputPrivacy::kNormal) {
    url = GetSearchUrl(user_input_text_);
  }
  if (!url.is_valid()) {
    Dismiss();
    return;
  }
  if (use_match && privacy == InputPrivacy::kNormal) {
    RecordShortcut(*match);
  }

  const bool from_new_tab_mode = is_new_tab_mode_;
  const auto transition =
      use_match ? match->transition : ui::PAGE_TRANSITION_TYPED;
  NavigateParams params(browser_, url,
                        ui::PageTransitionFromInt(
                            transition | ui::PAGE_TRANSITION_FROM_ADDRESS_BAR));
  params.url_typed_with_http_scheme =
      input.typed_url_had_http_scheme() && url == typed_url &&
      (!use_match || match->type == AutocompleteMatchType::kUrlWhatYouTyped);
  const bool switch_tab = use_match && match->has_tab_match.value_or(false);
  if (switch_tab && from_new_tab_mode) {
    const tabs::TabHandle target_handle = FindOpenTabTargetByUrl(url);
    Dismiss();
    if (tabs::TabInterface* target_tab = target_handle.Get();
        target_tab &&
        DaoSidebarUIHandler::MoveOpenTabToTopAndActivate(browser_,
                                                         target_tab)) {
      return;
    }
    params.disposition = WindowOpenDisposition::SWITCH_TO_TAB;
    params.path_behavior = NavigateParams::RESPECT;
    ::Navigate(&params);
    return;
  }
  if (switch_tab) {
    params.disposition = WindowOpenDisposition::SWITCH_TO_TAB;
    params.path_behavior = NavigateParams::RESPECT;
  } else if (from_new_tab_mode) {
    params.disposition = WindowOpenDisposition::NEW_FOREGROUND_TAB;
    params.tabstrip_index = 0;
    params.web_app_navigation_data.emplace();
    params.web_app_navigation_data->SetNavigationCapturingForceOff(true);
  }
  Dismiss();
  ::Navigate(&params);
  if (!switch_tab) {
    auto* view = BrowserView::GetBrowserViewForBrowser(browser_);
    if (view && view->GetActiveContentsWebView()) {
      view->GetActiveContentsWebView()->RequestFocus();
    }
  }
}

void DaoCommandBarView::CancelNewTab() {
  // No tab was created, just hide and clear highlight
  SetNewTabButtonHighlight(false);
  is_new_tab_mode_ = false;

  StopAutocomplete();
  dropdown_scroll_view_->SetVisible(false);
  visible_suggestion_count_ = 0;

  SetVisible(false);

  // Re-enable web content event processing
  SetWebContentEventProcessing(true);

  // Return focus to web contents
  BrowserView* browser_view =
      BrowserView::GetBrowserViewForBrowser(browser_);
  if (browser_view && browser_view->GetActiveContentsWebView()) {
    browser_view->GetActiveContentsWebView()->RequestFocus();
  }
}

void DaoCommandBarView::SetNewTabButtonHighlight(bool highlighted) {
  BrowserView* browser_view =
      BrowserView::GetBrowserViewForBrowser(browser_);
  if (browser_view && browser_view->dao_sidebar()) {
    browser_view->dao_sidebar()->SetNewTabButtonHighlight(highlighted);
  }
}

void DaoCommandBarView::SetWebContentEventProcessing(bool enabled) {
#if BUILDFLAG(IS_WIN)
  // Release the original Aura target even if the active tab has changed.
  if (blocked_web_contents_) {
    UnblockWebContentNativeEvents(blocked_web_contents_.get());
    blocked_web_contents_.reset();
  }
  if (!enabled) {
    auto* contents = browser_->tab_strip_model()->GetActiveWebContents();
    if (contents) {
      BlockWebContentNativeEvents(contents);
      blocked_web_contents_ = contents->GetWeakPtr();
    }
  }
#else
  auto* web_contents =
      browser_->tab_strip_model()->GetActiveWebContents();
  if (!web_contents) {
    return;
  }
  if (enabled) {
    UnblockWebContentNativeEvents(web_contents);
  } else {
    BlockWebContentNativeEvents(web_contents);
  }
#endif
}

// static
bool DaoCommandBarView::LooksLikeURL(const std::u16string& text) {
  std::string s = base::UTF16ToUTF8(text);

  // Starts with http:// or https://
  if (s.find("http://") == 0 || s.find("https://") == 0) {
    return true;
  }

  // Dao WebUI pages are entered through the Dao command bar, not Chromium's
  // native omnibox, so the local URL heuristic must recognize them directly.
  if (s.find("dao://") == 0 || s.find("chrome://") == 0 ||
      s.find("file://") == 0) {
    return true;
  }

  if (LooksLikeLocalFilePath(s)) {
    return true;
  }

  // Is localhost (with optional port)
  if (s.find("localhost") == 0) {
    return true;
  }

  // Contains a dot but no spaces (e.g. "github.com")
  if (s.find('.') != std::string::npos && s.find(' ') == std::string::npos) {
    return true;
  }

  return false;
}

}  // namespace dao
