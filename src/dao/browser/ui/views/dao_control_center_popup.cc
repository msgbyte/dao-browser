// Copyright 2026 Dao Browser Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "dao/browser/ui/views/dao_control_center_popup.h"

#include "build/build_config.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/views/frame/browser_view.h"
#include "content/public/browser/web_contents.h"
#include "dao/browser/ui/views/dao_colors.h"
#include "dao/browser/ui/views/dao_native_util_mac.h"
#include "dao/browser/ui/views/dao_control_center_extensions_section.h"
#include "dao/browser/ui/views/dao_control_center_more_menu.h"
#include "dao/browser/ui/views/dao_control_center_qr_view.h"
#include "dao/browser/ui/views/dao_control_center_utility_section.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/compositor/layer.h"
#include "ui/events/keycodes/keyboard_codes.h"
#include "ui/gfx/canvas.h"
#include "ui/gfx/geometry/vector2d.h"
#include "ui/gfx/shadow_value.h"
#include "ui/gfx/skia_paint_util.h"
#include "ui/views/background.h"
#include "ui/views/controls/button/button.h"
#include "ui/views/layout/box_layout.h"
#include "ui/views/view_utils.h"

#if BUILDFLAG(IS_MAC)
#include "base/strings/utf_string_conversions.h"
#include "dao/browser/ui/views/dao_native_share_mac.h"
#include "ui/views/widget/widget.h"
#endif

#include "third_party/blink/public/common/input/web_input_event.h"
#include "third_party/blink/public/common/input/web_keyboard_event.h"

namespace dao {

namespace {

void PaintCardShadow(gfx::Canvas* canvas,
                     const gfx::Rect& card_bounds,
                     int corner_radius) {
  // Two-layer shadow using Chromium's DrawLooper: ambient + key light.
  gfx::ShadowValues shadows;
  // Ambient shadow — large, soft
  shadows.emplace_back(gfx::Vector2d(0, 0), 40, PopupShadowOuter());
  // Key shadow — tighter, darker, slight downward offset
  shadows.emplace_back(gfx::Vector2d(0, 4), 16, PopupShadowInner());

  cc::PaintFlags flags;
  flags.setAntiAlias(true);
  flags.setColor(SK_ColorTRANSPARENT);
  flags.setStyle(cc::PaintFlags::kFill_Style);
  flags.setLooper(gfx::CreateShadowDrawLooper(shadows));
  canvas->DrawRoundRect(gfx::RectF(card_bounds), corner_radius, flags);
}

void ClearButtonHoverState(views::View* root) {
  if (!root) {
    return;
  }
  if (auto* button = views::AsViewClass<views::Button>(root)) {
    button->SetBackground(nullptr);
    if (button->GetState() != views::Button::STATE_DISABLED) {
      button->SetState(views::Button::STATE_NORMAL);
    }
  }
  for (views::View* child : root->children()) {
    ClearButtonHoverState(child);
  }
}

// Background that paints the semi-transparent fill and hairline border on
// the card itself.
class CardBackground : public views::Background {
 public:
  CardBackground(SkColor fill_color, SkColor border_color, int radius)
      : fill_color_(fill_color), border_color_(border_color), radius_(radius) {}
  void Paint(gfx::Canvas* canvas, views::View* view) const override {
    gfx::RectF bounds(view->GetLocalBounds());
    cc::PaintFlags flags;
    flags.setColor(fill_color_);
    flags.setAntiAlias(true);
    flags.setStyle(cc::PaintFlags::kFill_Style);
    canvas->DrawRoundRect(bounds, radius_, flags);

    // Inset the 1px stroke by half a pixel so it stays inside the card's
    // rounded layer clip.
    bounds.Inset(0.5f);
    flags.setColor(border_color_);
    flags.setStyle(cc::PaintFlags::kStroke_Style);
    flags.setStrokeWidth(1.0f);
    canvas->DrawRoundRect(bounds, radius_ - 0.5f, flags);
  }

 private:
  SkColor fill_color_;
  SkColor border_color_;
  int radius_;
};

}  // namespace

BEGIN_METADATA(DaoControlCenterPopup)
END_METADATA

DaoControlCenterPopup::DaoControlCenterPopup(BrowserWindowInterface* browser)
    : browser_(browser) {
  SetPaintToLayer();
  layer()->SetFillsBoundsOpaquely(false);
  SetVisible(false);

  // Card container — frosted glass: backdrop blur + semi-transparent bg.
  card_ = AddChildView(std::make_unique<views::View>());
  card_->SetPaintToLayer();
  card_->layer()->SetFillsBoundsOpaquely(false);
  card_->layer()->SetRoundedCornerRadius(
      gfx::RoundedCornersF(kCardCornerRadius));
  card_->layer()->SetIsFastRoundedCorner(true);
  card_->layer()->SetBackgroundBlur(30);

  auto* card_layout =
      card_->SetLayoutManager(std::make_unique<views::BoxLayout>(
          views::BoxLayout::Orientation::kVertical,
          gfx::Insets(kCardPadding), 0));
  card_layout->set_cross_axis_alignment(
      views::BoxLayout::CrossAxisAlignment::kStretch);

  // Main panel: extensions tile above the utility tiles.
  main_panel_ = card_->AddChildView(std::make_unique<views::View>());
  auto* main_layout =
      main_panel_->SetLayoutManager(std::make_unique<views::BoxLayout>(
          views::BoxLayout::Orientation::kVertical, gfx::Insets(),
          kTileSpacing));
  main_layout->set_cross_axis_alignment(
      views::BoxLayout::CrossAxisAlignment::kStretch);

  // Extensions tile
  extensions_tile_ = main_panel_->AddChildView(std::make_unique<views::View>());
  auto* extensions_tile_layout =
      extensions_tile_->SetLayoutManager(std::make_unique<views::BoxLayout>(
          views::BoxLayout::Orientation::kVertical,
          gfx::Insets::TLBR(6, 6, 4, 6), 0));
  extensions_tile_layout->set_cross_axis_alignment(
      views::BoxLayout::CrossAxisAlignment::kStretch);
  extensions_section_ = extensions_tile_->AddChildView(
      std::make_unique<DaoControlCenterExtensionsSection>(browser_));

  // Utility tiles
  utility_section_ = main_panel_->AddChildView(
      std::make_unique<DaoControlCenterUtilitySection>(this));

  // QR view (hidden by default, replaces main content)
  qr_view_ = card_->AddChildView(
      std::make_unique<DaoControlCenterQrView>(this));
  qr_view_->SetVisible(false);

  // More menu (hidden by default, replaces main content)
  more_menu_ = card_->AddChildView(
      std::make_unique<DaoControlCenterMoreMenu>(this));
  more_menu_->SetVisible(false);

  // Close popup when tab changes
  browser_->tab_strip_model()->AddObserver(this);

  native_theme_observation_.Observe(ui::NativeTheme::GetInstanceForNativeUi());
  ApplyTheme();
}

std::unique_ptr<views::Background>
DaoControlCenterPopup::CreateCardBackground() {
  return std::make_unique<CardBackground>(ControlCenterCardBackground(),
                                          ControlCenterCardBorder(),
                                          kCardCornerRadius);
}

void DaoControlCenterPopup::ApplyTheme() {
  if (card_) {
    card_->SetBackground(CreateCardBackground());
  }
  if (extensions_tile_) {
    extensions_tile_->SetBackground(views::CreateRoundedRectBackground(
        ControlCenterTileBackground(), kTileCornerRadius));
  }
  if (extensions_section_) {
    extensions_section_->ApplyTheme();
  }
  if (utility_section_) {
    utility_section_->Refresh();
  }
  if (more_menu_) {
    more_menu_->ApplyTheme();
  }
}

void DaoControlCenterPopup::OnNativeThemeUpdated(
    ui::NativeTheme* observed_theme) {
  ApplyTheme();
  SchedulePaint();
}

DaoControlCenterPopup::~DaoControlCenterPopup() {
#if BUILDFLAG(IS_WIN)
  if (web_contents()) {
    UnblockWebContentNativeEvents(web_contents());
  }
#endif
  if (browser_ && browser_->tab_strip_model()) {
    browser_->tab_strip_model()->RemoveObserver(this);
  }
}

void DaoControlCenterPopup::ShowAt(const gfx::Point& anchor_bottom_right,
                                   DaoAddressBarView* address_bar) {
  anchor_ = anchor_bottom_right;
  ShowMainPanel();

  // Reorder to topmost child so hit-testing finds us first.
  if (parent()) {
    parent()->ReorderChildView(this, parent()->children().size());
  }

  SetVisible(true);

  // Stack all ancestor layers above siblings in compositor order.
  for (ui::Layer* l = layer(); l && l->parent(); l = l->parent()) {
    l->parent()->StackAtTop(l);
  }

  // Block web content's native NSView from stealing events.
  auto* web_contents =
      browser_->tab_strip_model()->GetActiveWebContents();
  if (web_contents) {
    BlockWebContentNativeEvents(web_contents);
  }

  if (!address_bar) {
    if (auto* view = BrowserView::GetBrowserViewForBrowser(browser_)) {
      address_bar = view->dao_address_bar();
    }
  }
  extensions_section_->Refresh(address_bar);

  content::WebContentsObserver::Observe(web_contents);
}

void DaoControlCenterPopup::Hide() {
  ClearButtonHoverState(card_);
  SetVisible(false);
#if BUILDFLAG(IS_WIN)
  // Aura blockers belong to individual WebContents. A tab switch has already
  // changed the active tab, so release the target observed when ShowAt ran.
  auto* web_contents = content::WebContentsObserver::web_contents();
#else
  auto* web_contents =
      browser_->tab_strip_model()->GetActiveWebContents();
#endif
  content::WebContentsObserver::Observe(nullptr);

  // Restore web content event processing.
  if (web_contents) {
    UnblockWebContentNativeEvents(web_contents);
  }
}

void DaoControlCenterPopup::ShowQrView() {
  ClearButtonHoverState(card_);
  if (main_panel_) main_panel_->SetVisible(false);
  if (more_menu_) more_menu_->SetVisible(false);
  if (qr_view_) {
    qr_view_->SetVisible(true);
    qr_view_->GenerateQrCode();
  }
  InvalidateLayout();
  SchedulePaint();
}

void DaoControlCenterPopup::ShowMoreMenu() {
  ClearButtonHoverState(card_);
  if (main_panel_) main_panel_->SetVisible(false);
  if (qr_view_) qr_view_->SetVisible(false);
  if (more_menu_) {
    more_menu_->Refresh();
    more_menu_->SetVisible(true);
  }
  InvalidateLayout();
  SchedulePaint();
}

void DaoControlCenterPopup::ShowMainPanel() {
  ClearButtonHoverState(card_);
  if (main_panel_) main_panel_->SetVisible(true);
  if (qr_view_) qr_view_->SetVisible(false);
  if (more_menu_) more_menu_->SetVisible(false);
  if (utility_section_) {
    utility_section_->Refresh();
  }
  InvalidateLayout();
  SchedulePaint();
}

void DaoControlCenterPopup::ShareCurrentPage(const gfx::Rect& anchor_rect) {
#if BUILDFLAG(IS_MAC)
  if (!browser_) {
    return;
  }
  auto* web_contents = browser_->tab_strip_model()->GetActiveWebContents();
  if (!web_contents) {
    return;
  }

  std::string url = web_contents->GetVisibleURL().spec();
  std::string title = web_contents->GetTitle().empty()
                          ? url
                          : base::UTF16ToUTF8(web_contents->GetTitle());

  BrowserView* browser_view = BrowserView::GetBrowserViewForBrowser(browser_);
  if (!browser_view || !browser_view->GetWidget()) {
    return;
  }

  dao::ShowNativeShareMac(url, title, browser_view->GetWidget()->GetNativeView(),
                          anchor_rect);
#else
  (void)anchor_rect;
#endif
}

void DaoControlCenterPopup::OnTabStripModelChanged(
    TabStripModel* tab_strip_model,
    const TabStripModelChange& change,
    const TabStripSelectionChange& selection) {
  if (selection.active_tab_changed()) {
    Hide();
  }
}

void DaoControlCenterPopup::PrimaryPageChanged(content::Page& page) {
  if (more_menu_) {
    more_menu_->Refresh();
  }
}

void DaoControlCenterPopup::DidGetUserInteraction(
    const blink::WebInputEvent& event) {
  if (blink::WebInputEvent::IsKeyboardEventType(event.GetType()) &&
      static_cast<const blink::WebKeyboardEvent&>(event).windows_key_code !=
          ui::VKEY_ESCAPE) {
    return;
  }
  Hide();
}

void DaoControlCenterPopup::Layout(PassKey) {
  int card_width = kCardWidth;
  // Measure at the fixed card width so the extensions grid can wrap.
  int card_height = card_->GetHeightForWidth(card_width);

  // Right-align the card so its right edge aligns with the anchor point's x.
  constexpr int kMargin = 16;
  int card_x = anchor_.x() - card_width;
  int card_y = anchor_.y();

  if (card_x < kMargin) card_x = kMargin;
  if (card_y + card_height > height() - kMargin) {
    card_height = std::max(100, height() - card_y - kMargin);
  }

  card_->SetBounds(card_x, card_y, card_width, card_height);
}

void DaoControlCenterPopup::OnPaintBackground(gfx::Canvas* canvas) {
  // Paint the drop shadow on the popup's own layer (not clipped by card's
  // rounded corner layer). The card bounds are in our coordinate space.
  if (card_ && card_->GetVisible()) {
    PaintCardShadow(canvas, card_->bounds(), kCardCornerRadius);
  }
}

bool DaoControlCenterPopup::OnMousePressed(const ui::MouseEvent& event) {
  gfx::Point point = event.location();
  if (card_ && !card_->bounds().Contains(point)) {
    Hide();
    return true;
  }
  // Click is inside the card — don't consume it so child views (buttons)
  // receive the event.
  return false;
}

}  // namespace dao
