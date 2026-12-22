// Copyright 2026 Dao Browser Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef DAO_BROWSER_UI_VIEWS_DAO_COMMAND_BAR_VIEW_H_
#define DAO_BROWSER_UI_VIEWS_DAO_COMMAND_BAR_VIEW_H_

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/scoped_observation.h"
#include "base/task/cancelable_task_tracker.h"
#include "build/build_config.h"
#include "chrome/browser/autocomplete/chrome_autocomplete_scheme_classifier.h"
#include "components/favicon_base/favicon_types.h"
#include "components/omnibox/browser/autocomplete_controller.h"
#include "components/omnibox/browser/autocomplete_match.h"
#include "components/tabs/public/tab_interface.h"
#include "dao/browser/ui/views/dao_lucide_icons.h"
#include "ui/gfx/range/range.h"
#include "ui/native_theme/native_theme.h"
#include "ui/native_theme/native_theme_observer.h"
#include "ui/views/controls/image_view.h"
#include "ui/views/controls/textfield/textfield_controller.h"
#include "ui/views/focus/focus_manager.h"
#include "ui/views/view.h"

class BrowserWindowInterface;

namespace content {
class WebContents;
}

namespace views {
class ScrollView;
class Textfield;
}

namespace dao {

class DaoSuggestionItemView;

class DaoCommandBarView : public views::View,
                          public views::TextfieldController,
                          public AutocompleteController::Observer,
                          public views::FocusChangeListener,
                          public ui::NativeThemeObserver {
  METADATA_HEADER(DaoCommandBarView, views::View)

 public:
  explicit DaoCommandBarView(BrowserWindowInterface* browser);
  DaoCommandBarView(const DaoCommandBarView&) = delete;
  DaoCommandBarView& operator=(const DaoCommandBarView&) = delete;
  ~DaoCommandBarView() override;

  // Show for Cmd+L: pre-fills current URL, Esc just hides.
  void Show();
  // Show for Cmd+T / new tab button: empty textfield, highlights the
  // new-tab button.  Esc dismisses without creating a tab.  Enter creates
  // a new tab and navigates.
  void ShowForNewTab();
  void Hide();

  // views::View:
  void Layout(PassKey) override;
  void OnPaint(gfx::Canvas* canvas) override;
  bool OnMousePressed(const ui::MouseEvent& event) override;
  void AddedToWidget() override;
  void RemovedFromWidget() override;

  // views::FocusChangeListener:
  void OnWillChangeFocus(views::View* focused_before,
                         views::View* focused_now) override;
  void OnDidChangeFocus(views::View* focused_before,
                        views::View* focused_now) override;

  // views::TextfieldController:
  bool HandleKeyEvent(views::Textfield* sender,
                      const ui::KeyEvent& key_event) override;
  void ContentsChanged(views::Textfield* sender,
                       const std::u16string& new_contents) override;
  void OnBeforeUserAction(views::Textfield* sender) override;
  void OnAfterUserAction(views::Textfield* sender) override;
  void OnBeforePaste(views::Textfield* sender,
                     base::OnceCallback<void(std::optional<std::u16string>)>
                         callback) override;
  void OnAfterPaste() override;

  // AutocompleteController::Observer:
  void OnResultChanged(AutocompleteController* controller,
                       bool default_match_changed) override;

  // ui::NativeThemeObserver:
  void OnNativeThemeUpdated(ui::NativeTheme* observed_theme) override;

  // URL detection heuristic (public for testing).
  static bool LooksLikeURL(const std::u16string& text);

  void SetUserInputAndInlineAutocompletionForTesting(
      const std::u16string& user_input,
      const std::u16string& inline_autocompletion);
  void SetAutocompleteMatchesForTesting(const ACMatches& matches);
  void SetAutocompleteMatchesForTesting(const ACMatches& matches,
                                        bool autocomplete_done);
  void SetAutocompleteMatchesForTesting(
      const ACMatches& matches,
      AutocompleteController::UpdateType update_type);
  const std::u16string& GetInlineAutocompletionForTesting() const {
    return inline_autocompletion_;
  }
  const std::u16string& GetUserInputTextForTesting() const {
    return user_input_text_;
  }
  const std::u16string& GetSelectionPreviewTextForTesting() const {
    return selection_preview_text_;
  }
  bool IsSelectionPreviewActiveForTesting() const {
    return selection_preview_active_;
  }
  int GetAutocompleteStartCountForTesting() const {
    return autocomplete_start_count_for_testing_;
  }
  int GetAutocompleteProviderTypesForTesting() const {
    return GetAutocompleteProviderTypesForCurrentMode();
  }
  int GetAskAiRowIndexForTesting() const { return ask_ai_row_index_; }
  int GetSelectedIndexForTesting() const { return selected_index_; }
  int GetVisibleSuggestionCountForTesting() const {
    return visible_suggestion_count_;
  }
  std::u16string GetVisibleSuggestionTitleForTesting(int index) const;
  bool IsVisibleSuggestionCommandForTesting(int index) const;
  bool HasVisibleCommandForTesting() const;
  bool IsVisibleSuggestionEnabledForTesting(int index) const;
  bool IsSelectedCommandForTesting() const;
  int GetSelectedCommandIdForTesting() const;

 private:
  static constexpr int kVisibleSuggestionRows = 5;

  struct SuggestionRow {
    enum class Kind { kAutocomplete, kAskAi, kCommand };

    Kind kind;
    int index;
    bool enabled = true;
  };

  void Navigate(const AutocompleteMatch* match);
  void SwitchToOpenTab(const AutocompleteMatch& match);
  bool IsEligibleTabWindow(const BrowserWindowInterface* window) const;
  tabs::TabHandle FindOpenTabTarget(const AutocompleteMatch& match) const;
  // Feeds the accepted input -> match association into the shortcuts
  // database so ShortcutsProvider ranks this destination higher for the
  // same prefix next time (mirrors ChromeOmniboxClient's behavior).
  void RecordShortcut(const AutocompleteMatch& match);
  void SubmitAskAi(const std::u16string& prompt);
  void DeferredRequestFocus();
  void Dismiss();
  void ApplyTheme();

  void CancelNewTab();
  void SetNewTabButtonHighlight(bool highlighted);
  void SetWebContentEventProcessing(bool enabled);

  void InitAutocompleteController();
  void StartAutocomplete(const std::u16string& text);
  void StopAutocomplete();
  void ClearSuggestions();
  void UpdateEmptySuggestions();
  void CollectArcTabMatches(const std::u16string& prefix);
  void UpdateSuggestions(const AutocompleteInput& input);
  void AddTypedInputSuggestion(const GURL& typed_url,
                               const url::Parsed& parts,
                               bool experimental);
  std::vector<int> GetMatchingCommandIndices(bool command_mode) const;
  bool IsCommandEnabled(int command_index) const;
  std::u16string GetCommandTitle(int command_index) const;
  std::u16string GetCommandDisabledReason(int command_index) const;
  void ExecuteSystemCommand(int command_index);
  int GetNextEnabledIndex(int start, int direction) const;
  void UpdateSelectionPreview();
  void ClearSelectionPreview(bool restore_user_input);
  void AcceptSelectionPreview();
  std::u16string GetSelectionPreviewText() const;
  void UpdateInlineAutocompletion();
  void ClearInlineAutocompletion(bool restore_user_input);
  void UpdateInputIcon();
  void FillInput(const std::u16string& text);

  // Derives inline completion from the current default action when no
  // selection preview is active. Returns the empty string when nothing applies
  // or suggested text is suppressed for the current query.
  std::u16string GetInlineAutocompletionForResult() const;
  bool IsAutocompleteResultStableForInlineAutocompletion() const;
  void OnInputFaviconFetched(const GURL& page_url,
                             const favicon_base::FaviconImageResult& result);
  void ApplySelectedSuggestion();
  void SetSelectedIndex(int index, bool user_initiated);
  void OnSuggestionClicked(int index);
  void OnSuggestionRemoved(int index);
  bool EnhancedSuggestionsEnabled() const;
  bool ExperimentalRankingEnabled() const;
  bool ArcStyleEnabled() const;
  bool AskAiEnabled() const;
  int GetAutocompleteProviderTypesForCurrentMode() const;
  const AutocompleteMatch* GetSelectedVisibleAutocompleteMatch() const;
  const SuggestionRow* GetSelectedRow() const;
  std::u16string GetIntentLabelForMatch(const AutocompleteMatch& match) const;
  GURL GetSearchUrl(const std::u16string& search_terms) const;
  AutocompleteInput CreateAutocompleteInput(const std::u16string& text) const;
  AutocompleteMatch CreateExactSearchMatch(
      const std::u16string& search_terms) const;
  bool IsExactSearchMatch(const AutocompleteMatch& match,
                          const std::u16string& search_terms) const;

  raw_ptr<BrowserWindowInterface> browser_;
  raw_ptr<views::View> shadow_view_ = nullptr;
  raw_ptr<views::View> glass_container_ = nullptr;
  raw_ptr<views::View> card_container_ = nullptr;
  raw_ptr<views::ImageView> favicon_icon_ = nullptr;
  raw_ptr<views::Textfield> textfield_ = nullptr;
  raw_ptr<views::ScrollView> dropdown_scroll_view_ = nullptr;
  raw_ptr<views::View> dropdown_container_ = nullptr;

  std::vector<raw_ptr<DaoSuggestionItemView>> suggestion_views_;
  std::vector<AutocompleteMatch> visible_matches_;
  ACMatches arc_tab_matches_;
  std::vector<SuggestionRow> displayed_rows_;
  // Keep each tab switch bound across asynchronous updates of one query.
  // URL-only matches have no title, distinct from an open tab with no title.
  std::map<std::pair<GURL, std::optional<std::u16string>>, tabs::TabHandle>
      open_tab_targets_;

  std::unique_ptr<AutocompleteController> autocomplete_controller_;
  std::unique_ptr<ChromeAutocompleteSchemeClassifier> scheme_classifier_;
  bool autocomplete_controller_uses_enhanced_suggestions_ = false;

  int selected_index_ = -1;
  // Tracks whether the highlighted row was reached through explicit keyboard
  // or pointer interaction. Automatic highlighting leaves this false so it
  // cannot write a preview into the textfield.
  bool selection_explicitly_changed_ = false;
  std::u16string user_input_text_;
  std::u16string selection_preview_text_;
  // Keep suggestions unselected after rejection until explicit selection,
  // a new query, or a new command bar session.
  bool suggestion_rejected_ = false;
  bool selection_preview_active_ = false;
  std::u16string inline_autocompletion_;
  bool updating_textfield_ = false;
  int visible_suggestion_count_ = 0;
  int autocomplete_start_count_for_testing_ = 0;
  std::optional<AutocompleteController::UpdateType>
      autocomplete_update_type_for_testing_;

  // True only for the unchanged query after deleting or rejecting suggested
  // text. It scopes Chromium's prevent-inline-autocomplete input flag to the
  // deletion request; a later insertion clears it so provider ranking remains
  // unchanged for the new query.
  bool suppress_ghost_for_current_query_ = false;

  struct TextEditState {
    size_t text_length;
    gfx::Range selection;
    bool has_suggestion;
  };
  std::optional<TextEditState> text_before_edit_;

  // Index inside suggestion_views_ of the synthetic "Ask AI" row, or -1
  // when the current input does not qualify (empty / looks like a URL). The
  // row is inserted after the top autocomplete match; Enter / click on it
  // routes to SubmitAskAi.
  int ask_ai_row_index_ = -1;
  int selected_command_id_ = -1;
  // Keeps async updates from silently substituting a different action after
  // the explicitly selected command disappears or becomes unavailable.
  bool command_selection_invalidated_ = false;
  bool command_mode_ = false;
  base::WeakPtr<content::WebContents> command_target_;
#if BUILDFLAG(IS_WIN)
  base::WeakPtr<content::WebContents> blocked_web_contents_;
#endif

  // When true, we are in "pre-new-tab" mode: no tab has been created yet.
  bool is_new_tab_mode_ = false;

  // Tracks the URL for the current input icon favicon request.
  GURL pending_icon_favicon_url_;
  base::CancelableTaskTracker icon_favicon_tracker_;

  base::ScopedObservation<ui::NativeTheme, ui::NativeThemeObserver>
      native_theme_observation_{this};

  base::WeakPtrFactory<DaoCommandBarView> weak_factory_{this};
};

}  // namespace dao

#endif  // DAO_BROWSER_UI_VIEWS_DAO_COMMAND_BAR_VIEW_H_
