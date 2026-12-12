// Copyright 2026 Dao Browser Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef DAO_BROWSER_UI_VIEWS_DAO_ADDRESS_BAR_VIEW_H_
#define DAO_BROWSER_UI_VIEWS_DAO_ADDRESS_BAR_VIEW_H_

#include <memory>
#include <string>
#include <vector>

#include "base/callback_list.h"
#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "chrome/browser/ui/tabs/tab_strip_model_observer.h"
#include "content/public/browser/web_contents_observer.h"
#include "third_party/skia/include/core/SkColor.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/views/view.h"
#include "ui/views/view_tracker.h"

class BrowserWindowInterface;
class TabStripModel;

namespace content {
class NavigationHandle;
}

namespace tabs {
class TabInterface;
}

namespace views {
class Button;
class Label;
}

namespace ui {
class MenuModel;
}

namespace dao {
class DaoControlCenterButton;
class DaoMcpControlBannerView;
class DaoPinnedExtensionsContainer;
struct DaoMcpServiceStatus;
}

namespace dao {

// A minimal address bar displayed at the top of the content area, showing
// the current page URL with host and path in different colors.
class DaoAddressBarView : public views::View,
                          public TabStripModelObserver,
                          public content::WebContentsObserver {
  METADATA_HEADER(DaoAddressBarView, views::View)

 public:
  static constexpr int kBarHeight = 30;

  explicit DaoAddressBarView(BrowserWindowInterface* browser);
  DaoAddressBarView(const DaoAddressBarView&) = delete;
  DaoAddressBarView& operator=(const DaoAddressBarView&) = delete;
  ~DaoAddressBarView() override;

  // TabStripModelObserver:
  void OnTabStripModelChanged(
      TabStripModel* tab_strip_model,
      const TabStripModelChange& change,
      const TabStripSelectionChange& selection) override;
  void OnTabChangedAt(tabs::TabInterface* tab,
                      TabChangeType change_type) override;

  // content::WebContentsObserver:
  void OnBackgroundColorChanged() override;
  void DidStartLoading() override;
  void DidStopLoading() override;
  void DidFinishNavigation(
      content::NavigationHandle* navigation_handle) override;
  void DidChangeVisibleSecurityState() override;
  void WebContentsDestroyed() override;

  // Called by the sidebar to update toggle button visibility.
  void SetSidebarCollapsed(bool collapsed);

  // Set the callback invoked when the toggle button is clicked.
  void set_toggle_callback(base::RepeatingClosure callback) {
    toggle_callback_ = std::move(callback);
  }

  // Update the chat button highlight to reflect agent sidebar state.
  void SetChatButtonHighlighted(bool highlighted);

  // Returns the control center button for popup anchoring.
  views::View* control_center_button() const;

  bool IsExtensionVisible(const std::string& extension_id) const;

  // Returns the URL pill bounds in address bar coordinates.
  gfx::Rect url_container_bounds() const;

  std::u16string GetHostTextForTesting() const;

  std::u16string GetPathTextForTesting() const;

  size_t GetBackHistoryMenuItemCountForTesting() const;

  size_t GetForwardHistoryMenuItemCountForTesting() const;

  views::Button* mcp_control_button_for_testing() const {
    return mcp_control_button_;
  }
  DaoMcpControlBannerView* mcp_control_popup_for_testing();

  // Returns rects of controls and status tooltips in address bar coordinates,
  // for hit-testing in the layout.
  std::vector<gfx::Rect> interactive_rects() const;

  // views::View:
  void Layout(PassKey) override;
  bool OnMousePressed(const ui::MouseEvent& event) override;
  void OnMouseMoved(const ui::MouseEvent& event) override;
  void OnMouseExited(const ui::MouseEvent& event) override;
  gfx::Size CalculatePreferredSize(const views::SizeBounds& available_size) const override;

 private:
  void UpdateURL();
  void UpdateSecurityButton();
  SkColor GetCurrentPageBackgroundColor() const;
  void UpdateBackgroundColor();
  void UpdateUrlTextColors(SkColor background_color);
  void UpdateToggleButtonColor();
  void UpdateNavButtonColors();
  void UpdateNavButtonEnabled();
  void UpdateStopRefreshButton();
  void UpdateMcpControlButton();
  void UpdateHighPerformanceIndicator(bool enabled);
  void CloseHighPerformancePopup();
  void CloseMcpControlPopup();
  void UpdateUrlContainerHover(bool hovered);
  void ObserveActiveWebContents();
  std::unique_ptr<ui::MenuModel> CreateHistoryMenuModel(bool forward) const;
  size_t GetHistoryMenuItemCountForTesting(bool forward) const;
  void OnToggleButtonPressed();
  void OnBackButtonPressed();
  void OnForwardButtonPressed();
  void OnStopRefreshButtonPressed();
  void OnSecurityButtonPressed();
  void OnHighPerformanceIndicatorPressed();
  void OnMcpControlButtonPressed();
  void OnMcpServiceStatusChanged(const DaoMcpServiceStatus& status);
  void OnChatButtonPressed();

  raw_ptr<BrowserWindowInterface> browser_;
  raw_ptr<TabStripModel> tab_strip_model_;
  raw_ptr<views::View> traffic_light_spacer_ = nullptr;
  raw_ptr<views::View> left_spacer_ = nullptr;
  raw_ptr<views::Button> sidebar_toggle_button_ = nullptr;
  raw_ptr<views::Button> back_button_ = nullptr;
  raw_ptr<views::Button> forward_button_ = nullptr;
  raw_ptr<views::Button> stop_refresh_button_ = nullptr;
  raw_ptr<DaoPinnedExtensionsContainer> pinned_extensions_ = nullptr;
  raw_ptr<views::Button> chat_button_ = nullptr;
  raw_ptr<views::Button> security_button_ = nullptr;
  raw_ptr<views::Button> high_performance_indicator_ = nullptr;
  raw_ptr<views::Button> mcp_control_button_ = nullptr;
  raw_ptr<views::View> url_container_ = nullptr;
  raw_ptr<views::Label> host_label_ = nullptr;
  raw_ptr<views::Label> path_label_ = nullptr;
  raw_ptr<DaoControlCenterButton> control_center_button_ = nullptr;
  views::ViewTracker high_performance_popup_tracker_;
  views::ViewTracker mcp_control_popup_tracker_;
  base::CallbackListSubscription mcp_service_subscription_;
  base::CallbackListSubscription high_performance_subscription_;
  base::RepeatingClosure toggle_callback_;
  bool sidebar_collapsed_ = false;
  bool url_hovered_ = false;
  bool is_loading_ = false;
};

}  // namespace dao

#endif  // DAO_BROWSER_UI_VIEWS_DAO_ADDRESS_BAR_VIEW_H_
