// Copyright 2026 Dao Browser Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef DAO_BROWSER_UI_VIEWS_DAO_CONTROL_CENTER_POPUP_H_
#define DAO_BROWSER_UI_VIEWS_DAO_CONTROL_CENTER_POPUP_H_

#include <memory>

#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/scoped_observation.h"
#include "chrome/browser/ui/tabs/tab_strip_model_observer.h"
#include "content/public/browser/web_contents_observer.h"
#include "ui/native_theme/native_theme.h"
#include "ui/native_theme/native_theme_observer.h"
#include "ui/views/view.h"

class BrowserWindowInterface;

namespace gfx {
class Rect;
}

namespace views {
class Background;
}

namespace dao {

class DaoAddressBarView;
class DaoControlCenterExtensionsSection;
class DaoControlCenterUtilitySection;
class DaoControlCenterQrView;
class DaoControlCenterMoreMenu;

// A floating popup anchored below the control center button.
// Contains an extensions tile and utility tiles (dark mode, security, QR,
// Mini Dao, more). Has a transparent overlay that closes the popup when
// clicked.
class DaoControlCenterPopup : public views::View,
                               public TabStripModelObserver,
                               public content::WebContentsObserver,
                               public ui::NativeThemeObserver {
  METADATA_HEADER(DaoControlCenterPopup, views::View)

 public:
  explicit DaoControlCenterPopup(BrowserWindowInterface* browser);
  DaoControlCenterPopup(const DaoControlCenterPopup&) = delete;
  DaoControlCenterPopup& operator=(const DaoControlCenterPopup&) = delete;
  ~DaoControlCenterPopup() override;

  void ShowAt(const gfx::Point& anchor_bottom_right,
              DaoAddressBarView* address_bar = nullptr);
  void Hide();

  // Show the QR code sub-panel.
  void ShowQrView();
  // Show the more-menu sub-panel.
  void ShowMoreMenu();
  // Return to the main panel from a sub-panel.
  void ShowMainPanel();
  // Show the native share picker for the active page.
  void ShareCurrentPage(const gfx::Rect& anchor_rect);

  BrowserWindowInterface* browser() const { return browser_; }

  static std::unique_ptr<views::Background> CreateCardBackground();

  // Shared tile metrics for the main panel.
  static constexpr int kTileCornerRadius = 12;
  static constexpr int kTileSpacing = 8;

  // TabStripModelObserver:
  void OnTabStripModelChanged(
      TabStripModel* tab_strip_model,
      const TabStripModelChange& change,
      const TabStripSelectionChange& selection) override;

  // content::WebContentsObserver:
  void PrimaryPageChanged(content::Page& page) override;
  void DidGetUserInteraction(const blink::WebInputEvent& event) override;

  // ui::NativeThemeObserver:
  void OnNativeThemeUpdated(ui::NativeTheme* observed_theme) override;

  // views::View:
  void Layout(PassKey) override;
  void OnPaintBackground(gfx::Canvas* canvas) override;
  bool OnMousePressed(const ui::MouseEvent& event) override;

 private:
  static constexpr int kCardWidth = 320;
  static constexpr int kCardCornerRadius = 16;
  static constexpr int kCardPadding = 10;

  raw_ptr<BrowserWindowInterface> browser_;
  raw_ptr<views::View> card_ = nullptr;
  // Holds the extensions tile and utility tiles; hidden while a sub-panel is
  // shown.
  raw_ptr<views::View> main_panel_ = nullptr;
  raw_ptr<views::View> extensions_tile_ = nullptr;
  raw_ptr<DaoControlCenterExtensionsSection> extensions_section_ = nullptr;
  raw_ptr<DaoControlCenterUtilitySection> utility_section_ = nullptr;
  raw_ptr<DaoControlCenterQrView> qr_view_ = nullptr;
  raw_ptr<DaoControlCenterMoreMenu> more_menu_ = nullptr;

  // Anchor point: bottom-right of the button, in parent (BrowserView) coords.
  gfx::Point anchor_;

  void ApplyTheme();

  base::ScopedObservation<ui::NativeTheme, ui::NativeThemeObserver>
      native_theme_observation_{this};

  base::WeakPtrFactory<DaoControlCenterPopup> weak_factory_{this};
};

}  // namespace dao

#endif  // DAO_BROWSER_UI_VIEWS_DAO_CONTROL_CENTER_POPUP_H_
