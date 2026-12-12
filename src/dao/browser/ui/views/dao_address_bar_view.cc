// Copyright 2026 Dao Browser Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "dao/browser/ui/views/dao_address_bar_view.h"

#include <algorithm>
#include <memory>
#include <utility>

#include "base/functional/bind.h"
#include "base/location.h"
#include "base/memory/weak_ptr.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/single_thread_task_runner.h"
#include "base/time/time.h"
#include "build/build_config.h"
#include "chrome/browser/ssl/chrome_security_state_util.h"
#include "chrome/browser/ui/browser_commands.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/toolbar/back_forward_menu_model.h"
#include "chrome/browser/ui/view_ids.h"
#include "chrome/browser/ui/views/frame/browser_view.h"
#include "chrome/browser/ui/views/page_info/page_info_bubble_specification.h"
#include "chrome/browser/ui/views/page_info/page_info_bubble_view.h"
#include "components/strings/grit/components_strings.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/navigation_entry.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/render_widget_host_view.h"
#include "content/public/browser/web_contents.h"
#include "dao/browser/mcp/dao_mcp_service.h"
#include "dao/browser/performance/dao_high_performance_mode.h"
#include "dao/browser/strings/grit/dao_strings.h"
#include "dao/browser/ui/views/dao_agent_sidebar_view.h"
#include "dao/browser/ui/views/dao_colors.h"
#include "dao/browser/ui/views/dao_command_bar_view.h"
#include "dao/browser/ui/views/dao_control_center_button.h"
#include "dao/browser/ui/views/dao_lucide_icons.h"
#include "dao/browser/ui/views/dao_mcp_control_banner_view.h"
#include "dao/browser/ui/views/dao_pinned_extensions_container.h"
#include "dao/browser/ui/views/dao_system_dialog.h"
#include "dao/browser/ui/views/sidebar/dao_sidebar_view.h"
#include "ui/base/l10n/l10n_util.h"
#include "ui/base/accelerators/accelerator.h"
#include "ui/base/menu_source_utils.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/base/models/menu_model.h"
#include "ui/base/mojom/dialog_button.mojom.h"
#include "ui/base/mojom/menu_source_type.mojom-forward.h"
#include "ui/compositor/layer.h"
#include "ui/gfx/animation/linear_animation.h"
#include "ui/gfx/canvas.h"
#include "ui/gfx/font_list.h"
#include "ui/gfx/geometry/transform.h"
#include "ui/views/background.h"
#include "ui/views/border.h"
#include "ui/views/bubble/bubble_dialog_delegate_view.h"
#include "ui/views/controls/button/button.h"
#include "ui/views/controls/button/button_controller.h"
#include "ui/views/controls/label.h"
#include "ui/views/controls/menu/menu_item_view.h"
#include "ui/views/controls/menu/menu_model_adapter.h"
#include "ui/views/controls/menu/menu_runner.h"
#include "ui/views/layout/box_layout.h"
#include "ui/views/layout/flex_layout.h"
#include "ui/views/layout/flex_layout_types.h"
#include "ui/views/style/typography.h"
#include "ui/views/widget/widget.h"

namespace dao {

namespace {
constexpr SkColor kHostColorLightBg = SkColorSetARGB(230, 24, 18, 32);
constexpr SkColor kPathColorLightBg = SkColorSetARGB(140, 24, 18, 32);
constexpr SkColor kHostColorDarkBg = SkColorSetARGB(235, 255, 255, 255);
constexpr SkColor kPathColorDarkBg = SkColorSetARGB(150, 255, 255, 255);
constexpr int kUrlPillRadius = 8;
constexpr SkColor kUrlHoverBg = SkColorSetARGB(30, 0, 0, 0);
constexpr int kFontSize = 12;
constexpr int kNavButtonSize = 24;
constexpr int kNavIconSize = 14;
constexpr int kNavButtonRadius = 6;
constexpr SkColor kSecurityWarningColor = SkColorSetRGB(217, 48, 37);

}  // namespace

// A small icon button used for back/forward/stop/refresh/chat in the address bar.
class NavIconButton : public views::Button {
  METADATA_HEADER(NavIconButton, views::Button)

 public:
  using MenuModelFactory =
      base::RepeatingCallback<std::unique_ptr<ui::MenuModel>()>;

  NavIconButton(views::Button::PressedCallback callback,
                LucideIcon icon,
                const std::u16string& accessible_name)
      : Button(std::move(callback)), icon_(icon) {
    SetInstallFocusRingOnFocus(false);
    SetAccessibleName(accessible_name);
  }

  gfx::Size CalculatePreferredSize(
      const views::SizeBounds& available_size) const override {
    return gfx::Size(kNavButtonSize, kNavButtonSize);
  }

  void PaintButtonContents(gfx::Canvas* canvas) override {
    float icon_size = static_cast<float>(kNavIconSize);
    float ox = (width() - icon_size) / 2.0f;
    float oy = (height() - icon_size) / 2.0f;
    SkColor color = highlighted_ ? dao::SpaceActive()
                   : nav_enabled_ ? icon_color_
                   : disabled_color_;

    if (rotation_degrees_ != 0) {
      canvas->Save();
      gfx::Transform rotate;
      rotate.Translate(width() / 2.0f, height() / 2.0f);
      rotate.Rotate(rotation_degrees_);
      rotate.Translate(-width() / 2.0f, -height() / 2.0f);
      canvas->Transform(rotate);
      DrawLucideIcon(canvas, icon_,
                     gfx::RectF(ox, oy, icon_size, icon_size), color);
      canvas->Restore();
    } else {
      DrawLucideIcon(canvas, icon_,
                     gfx::RectF(ox, oy, icon_size, icon_size), color);
    }
  }

  void OnMouseEntered(const ui::MouseEvent& event) override {
    if (!nav_enabled_) return;
    Button::OnMouseEntered(event);
    SetBackground(views::CreateRoundedRectBackground(
        hover_bg_color_, kNavButtonRadius));
    SchedulePaint();
  }

  void OnMouseExited(const ui::MouseEvent& event) override {
    Button::OnMouseExited(event);
    SetBackground(nullptr);
    SchedulePaint();
  }

  void SetIconColor(SkColor color) {
    icon_color_ = color;
    // Compute disabled color: same hue but much lower opacity
    disabled_color_ = SkColorSetA(color, SkColorGetA(color) / 3);
    SchedulePaint();
  }

  void SetHoverBgColor(SkColor color) {
    if (hover_bg_color_ == color) return;
    hover_bg_color_ = color;
    if (background()) {
      // Refresh the active hover background with the new color.
      SetBackground(views::CreateRoundedRectBackground(
          hover_bg_color_, kNavButtonRadius));
      SchedulePaint();
    }
  }

  void SetNavEnabled(bool enabled) {
    nav_enabled_ = enabled;
    SetEnabled(enabled);
    if (!enabled) {
      SetBackground(nullptr);
    }
    SchedulePaint();
  }

  void SetIcon(LucideIcon icon) {
    icon_ = icon;
    // Reset rotation when icon changes (e.g. refresh → stop).
    StopRotation();
    SchedulePaint();
  }

  void SetHighlighted(bool highlighted) {
    highlighted_ = highlighted;
    SchedulePaint();
  }

  // Enable press-rotation animation (e.g. for the refresh button).
  void SetAnimateOnPress(bool animate) { animate_on_press_ = animate; }

  void SetMenuModelFactory(MenuModelFactory menu_model_factory) {
    menu_model_factory_ = std::move(menu_model_factory);
  }

  bool highlighted() const { return highlighted_; }
  bool nav_enabled() const { return nav_enabled_; }

  // gfx::AnimationDelegate:
  void AnimationProgressed(const gfx::Animation* animation) override {
    rotation_degrees_ = 90.0 * animation->GetCurrentValue();
    SchedulePaint();
  }

  void AnimationEnded(const gfx::Animation* animation) override {
    // Keep rotation at 90° — don't reset. Reset happens on release or icon switch.
    rotation_degrees_ = 90.0;
    SchedulePaint();
  }

 protected:
  bool OnMousePressed(const ui::MouseEvent& event) override {
    if (event.IsOnlyRightMouseButton() && CanShowHistoryMenu(event.location())) {
      ShowDropDownMenu(ui::GetMenuSourceTypeForEvent(event),
                       /*suppress_next_click=*/false);
      return true;
    }

    if (event.IsOnlyLeftMouseButton() && CanShowHistoryMenu(event.location())) {
      y_position_on_lbuttondown_ = event.y();
      menu_show_factory_.InvalidateWeakPtrs();
      base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
          FROM_HERE,
          base::BindOnce(&NavIconButton::ShowDropDownMenu,
                         menu_show_factory_.GetWeakPtr(),
                         ui::GetMenuSourceTypeForEvent(event),
                         /*suppress_next_click=*/true),
          base::Milliseconds(500));
    }

    return Button::OnMousePressed(event);
  }

  bool OnMouseDragged(const ui::MouseEvent& event) override {
    bool result = Button::OnMouseDragged(event);
    if (menu_show_factory_.HasWeakPtrs() &&
        event.y() >
            y_position_on_lbuttondown_ +
                views::View::GetHorizontalDragThreshold()) {
      menu_show_factory_.InvalidateWeakPtrs();
      ShowDropDownMenu(ui::GetMenuSourceTypeForEvent(event),
                       /*suppress_next_click=*/true);
    }
    return result;
  }

  void OnMouseReleased(const ui::MouseEvent& event) override {
    Button::OnMouseReleased(event);
    menu_show_factory_.InvalidateWeakPtrs();
  }

  void OnMouseCaptureLost() override {
    menu_show_factory_.InvalidateWeakPtrs();
    Button::OnMouseCaptureLost();
  }

  void NotifyClick(const ui::Event& event) override {
    if (suppress_next_click_) {
      suppress_next_click_ = false;
      return;
    }
    Button::NotifyClick(event);
  }

  void StateChanged(ButtonState old_state) override {
    Button::StateChanged(old_state);
    if (!animate_on_press_) {
      return;
    }
    if (GetState() == STATE_PRESSED && icon_ == LucideIcon::kRotateCw) {
      // Animate icon rotation 0→90° on press.
      rotation_degrees_ = 0;
      rotation_animation_ = std::make_unique<gfx::LinearAnimation>(
          base::Milliseconds(120), 60,
          static_cast<gfx::AnimationDelegate*>(this));
      rotation_animation_->Start();
    } else if (old_state == STATE_PRESSED && GetState() != STATE_PRESSED) {
      // Released — snap rotation back.
      StopRotation();
      SchedulePaint();
    }
  }

 private:
  bool CanShowHistoryMenu(const gfx::Point& location) const {
    return GetEnabled() && !menu_model_factory_.is_null() &&
           HitTestPoint(location) && GetWidget();
  }

  void ShowDropDownMenu(ui::mojom::MenuSourceType source_type,
                        bool suppress_next_click) {
    menu_show_factory_.InvalidateWeakPtrs();
    if (menu_model_factory_.is_null() || !GetEnabled() || !GetWidget()) {
      return;
    }

    auto menu_model = menu_model_factory_.Run();
    if (!menu_model || menu_model->GetItemCount() == 0) {
      return;
    }

    suppress_next_click_ = suppress_next_click;
    SetState(STATE_PRESSED);

    history_menu_model_ = std::move(menu_model);
    history_menu_adapter_ = std::make_unique<views::MenuModelAdapter>(
        history_menu_model_.get(),
        base::BindRepeating(&NavIconButton::OnHistoryMenuClosed,
                            base::Unretained(this)));
    history_menu_adapter_->set_triggerable_event_flags(
        ui::EF_LEFT_MOUSE_BUTTON | ui::EF_MIDDLE_MOUSE_BUTTON);

    std::unique_ptr<views::MenuItemView> root =
        history_menu_adapter_->CreateMenu();
    history_menu_runner_ = std::make_unique<views::MenuRunner>(
        std::move(root), views::MenuRunner::HAS_MNEMONICS);
    history_menu_runner_->RunMenuAt(
        GetWidget(), nullptr, GetAnchorBoundsInScreen(),
        views::MenuAnchorPosition::kTopLeft, source_type);
  }

  void OnHistoryMenuClosed() {
    history_menu_runner_.reset();
    history_menu_adapter_.reset();
    history_menu_model_.reset();
    if (GetState() != STATE_DISABLED) {
      SetState(STATE_NORMAL);
    }
  }

  void StopRotation() {
    if (rotation_animation_) {
      rotation_animation_->Stop();
      rotation_animation_.reset();
    }
    rotation_degrees_ = 0;
  }

  LucideIcon icon_;
  SkColor icon_color_ = SkColorSetARGB(180, 100, 100, 100);
  SkColor disabled_color_ = SkColorSetARGB(60, 100, 100, 100);
  SkColor hover_bg_color_ = SkColorSetARGB(20, 0, 0, 0);
  bool nav_enabled_ = true;
  bool highlighted_ = false;
  bool animate_on_press_ = false;
  bool suppress_next_click_ = false;
  int y_position_on_lbuttondown_ = 0;
  double rotation_degrees_ = 0;
  std::unique_ptr<gfx::LinearAnimation> rotation_animation_;
  MenuModelFactory menu_model_factory_;
  std::unique_ptr<ui::MenuModel> history_menu_model_;
  std::unique_ptr<views::MenuModelAdapter> history_menu_adapter_;
  std::unique_ptr<views::MenuRunner> history_menu_runner_;
  base::WeakPtrFactory<NavIconButton> menu_show_factory_{this};
};

BEGIN_METADATA(NavIconButton)
END_METADATA

BEGIN_METADATA(DaoAddressBarView)
END_METADATA

DaoAddressBarView::DaoAddressBarView(BrowserWindowInterface* browser)
    : browser_(browser), tab_strip_model_(browser->tab_strip_model()) {
  SetBackground(views::CreateSolidBackground(SK_ColorWHITE));  // default

  // Top rounded corners (bottom corners are on the contents container)
  SetPaintToLayer();
  layer()->SetFillsBoundsOpaquely(false);
  layer()->SetRoundedCornerRadius(gfx::RoundedCornersF(
      dao::kContentCornerRadius, dao::kContentCornerRadius, 0, 0));
  layer()->SetIsFastRoundedCorner(true);

  auto* layout = SetLayoutManager(std::make_unique<views::FlexLayout>());
  layout->SetOrientation(views::LayoutOrientation::kHorizontal);
  layout->SetMainAxisAlignment(views::LayoutAlignment::kStart);
  layout->SetCrossAxisAlignment(views::LayoutAlignment::kCenter);
  layout->SetDefault(views::kMarginsKey, gfx::Insets::VH(0, 1));
#if BUILDFLAG(IS_WIN)
  // Narrow split panes must never place an action beneath window controls.
  layout->SetDefault(
      views::kFlexBehaviorKey,
      views::FlexSpecification(views::MinimumFlexSizeRule::kPreferredSnapToZero,
                               views::MaximumFlexSizeRule::kPreferred));
#endif

  gfx::FontList font({"system-ui"}, gfx::Font::NORMAL, kFontSize,
                      gfx::Font::Weight::NORMAL);

  // Traffic light spacer + toggle button (visible only when collapsed).
  // The spacer clears the macOS traffic lights (~70px), then the toggle
  // button sits right next to them.
  auto traffic_light_spacer = std::make_unique<views::View>();
  traffic_light_spacer->SetPreferredSize(gfx::Size(70, kBarHeight));
  traffic_light_spacer->SetVisible(false);
  traffic_light_spacer->SetProperty(views::kMarginsKey, gfx::Insets());
  traffic_light_spacer_ = AddChildView(std::move(traffic_light_spacer));

  auto toggle_btn = std::make_unique<NavIconButton>(
      base::BindRepeating(&DaoAddressBarView::OnToggleButtonPressed,
                          base::Unretained(this)),
      LucideIcon::kPanelLeftOpen,
      l10n_util::GetStringUTF16(IDS_DAO_SIDEBAR_TOGGLE_ACCESSIBLE_NAME));
  toggle_btn->SetTooltipText(
      l10n_util::GetStringFUTF16(
          IDS_DAO_SIDEBAR_TOGGLE_TOOLTIP,
          ui::Accelerator(ui::VKEY_S, ui::EF_PLATFORM_ACCELERATOR)
              .GetShortcutText()));
  toggle_btn->SetVisible(false);
  sidebar_toggle_button_ = AddChildView(std::move(toggle_btn));

  // Left spacer to balance the right-side button for URL centering
  auto left_spacer = std::make_unique<views::View>();
  left_spacer->SetPreferredSize(gfx::Size(4, 1));
  left_spacer->SetProperty(views::kMarginsKey, gfx::Insets());
  left_spacer_ = AddChildView(std::move(left_spacer));

  // Navigation buttons: back, forward, close
  auto back_btn = std::make_unique<NavIconButton>(
      base::BindRepeating(&DaoAddressBarView::OnBackButtonPressed,
                          base::Unretained(this)),
      LucideIcon::kArrowLeft, u"Go Back");
  back_btn->SetMenuModelFactory(base::BindRepeating(
      &DaoAddressBarView::CreateHistoryMenuModel, base::Unretained(this),
      /*forward=*/false));
  back_button_ = AddChildView(std::move(back_btn));

  auto forward_btn = std::make_unique<NavIconButton>(
      base::BindRepeating(&DaoAddressBarView::OnForwardButtonPressed,
                          base::Unretained(this)),
      LucideIcon::kArrowRight, u"Go Forward");
  forward_btn->SetMenuModelFactory(base::BindRepeating(
      &DaoAddressBarView::CreateHistoryMenuModel, base::Unretained(this),
      /*forward=*/true));
  forward_button_ = AddChildView(std::move(forward_btn));

  // Stop/Refresh button: shows X (stop) while loading, RotateCw (refresh) when loaded
  auto stop_refresh_btn = std::make_unique<NavIconButton>(
      base::BindRepeating(&DaoAddressBarView::OnStopRefreshButtonPressed,
                          base::Unretained(this)),
      LucideIcon::kRotateCw,
      l10n_util::GetStringUTF16(IDS_DAO_ADDRESS_BAR_RELOAD_ACCESSIBLE_NAME));
  stop_refresh_btn->SetAnimateOnPress(true);
  stop_refresh_button_ = AddChildView(std::move(stop_refresh_btn));

  // Left flex spacer — pushes URL pill toward center
  auto left_flex = std::make_unique<views::View>();
  left_flex->SetProperty(
      views::kFlexBehaviorKey,
      views::FlexSpecification(views::MinimumFlexSizeRule::kScaleToZero,
                               views::MaximumFlexSizeRule::kUnbounded)
          .WithWeight(1));
  left_flex->SetProperty(views::kMarginsKey, gfx::Insets());
  AddChildView(std::move(left_flex));

  auto security_btn = std::make_unique<NavIconButton>(
      base::BindRepeating(&DaoAddressBarView::OnSecurityButtonPressed,
                          base::Unretained(this)),
      LucideIcon::kShieldOff,
      l10n_util::GetStringUTF16(IDS_PAGE_INFO_NOT_SECURE_SUMMARY_SHORT));
  security_btn->SetTooltipText(l10n_util::GetStringUTF16(
      IDS_PAGE_INFO_NOT_SECURE_SUMMARY_SHORT));
  security_btn->SetIconColor(kSecurityWarningColor);
  security_btn->SetVisible(false);
  security_button_ = AddChildView(std::move(security_btn));

  auto high_performance_indicator = std::make_unique<NavIconButton>(
      base::BindRepeating(&DaoAddressBarView::OnHighPerformanceIndicatorPressed,
                          base::Unretained(this)),
      LucideIcon::kZap,
      l10n_util::GetStringUTF16(IDS_DAO_HIGH_PERFORMANCE_MODE_ENABLED));
  high_performance_indicator->SetProperty(
      views::kFlexBehaviorKey,
      views::FlexSpecification(views::MinimumFlexSizeRule::kPreferredSnapToZero,
                               views::MaximumFlexSizeRule::kPreferred));
  high_performance_indicator->SetTooltipText(
      l10n_util::GetStringUTF16(IDS_DAO_HIGH_PERFORMANCE_MODE_ENABLED));
  // Toggle before Cocoa asynchronously destroys a bubble closed by this press.
  high_performance_indicator->button_controller()->set_notify_action(
      views::ButtonController::NotifyAction::kOnPress);
  high_performance_indicator->SetVisible(false);
  high_performance_indicator_ =
      AddChildView(std::move(high_performance_indicator));

  auto mcp_control_btn = std::make_unique<NavIconButton>(
      base::BindRepeating(&DaoAddressBarView::OnMcpControlButtonPressed,
                          base::Unretained(this)),
      LucideIcon::kBot,
      l10n_util::GetStringUTF16(
          IDS_DAO_MCP_CONTROL_BUTTON_ACCESSIBLE_NAME));
  mcp_control_btn->SetTooltipText(l10n_util::GetStringUTF16(
      IDS_DAO_MCP_CONTROL_BUTTON_ACCESSIBLE_NAME));
  mcp_control_btn->SetVisible(false);
  mcp_control_button_ = AddChildView(std::move(mcp_control_btn));

  // URL pill: wraps host + path labels, sized to content, centered by spacers.
  url_container_ = AddChildView(std::make_unique<views::View>());
  // Shrink the URL before hiding status icons or action buttons.
  url_container_->SetProperty(
      views::kFlexBehaviorKey,
      views::FlexSpecification(views::MinimumFlexSizeRule::kScaleToZero,
                               views::MaximumFlexSizeRule::kPreferred)
          .WithOrder(2));
  auto* url_layout =
      url_container_->SetLayoutManager(std::make_unique<views::FlexLayout>());
  url_layout->SetOrientation(views::LayoutOrientation::kHorizontal);
  url_layout->SetCrossAxisAlignment(views::LayoutAlignment::kCenter);
  url_layout->SetInteriorMargin(gfx::Insets::VH(2, 8));
  url_container_->SetCanProcessEventsWithinSubtree(false);
  url_container_->SetProperty(views::kMarginsKey, gfx::Insets());
  url_container_->SetPaintToLayer();
  url_container_->layer()->SetFillsBoundsOpaquely(false);
  url_container_->layer()->SetRoundedCornerRadius(
      gfx::RoundedCornersF(kUrlPillRadius));
  url_container_->layer()->SetIsFastRoundedCorner(true);

  host_label_ = url_container_->AddChildView(std::make_unique<views::Label>());
  host_label_->SetFontList(font);
  host_label_->SetHorizontalAlignment(gfx::ALIGN_LEFT);
  host_label_->SetSubpixelRenderingEnabled(false);
  host_label_->SetCanProcessEventsWithinSubtree(false);

  path_label_ = url_container_->AddChildView(std::make_unique<views::Label>());
  path_label_->SetFontList(font);
  path_label_->SetHorizontalAlignment(gfx::ALIGN_LEFT);
  path_label_->SetSubpixelRenderingEnabled(false);
  path_label_->SetCanProcessEventsWithinSubtree(false);
  path_label_->SetProperty(
      views::kFlexBehaviorKey,
      views::FlexSpecification(views::MinimumFlexSizeRule::kScaleToMinimum,
                               views::MaximumFlexSizeRule::kPreferred));

  // Right flex spacer — pushes CC button to far right
  auto right_flex = std::make_unique<views::View>();
  right_flex->SetProperty(
      views::kFlexBehaviorKey,
      views::FlexSpecification(views::MinimumFlexSizeRule::kScaleToZero,
                               views::MaximumFlexSizeRule::kUnbounded)
          .WithWeight(1));
  right_flex->SetProperty(views::kMarginsKey, gfx::Insets());
  AddChildView(std::move(right_flex));

  // Pinned extension icons (between right spacer and chat button)
  pinned_extensions_ = AddChildView(
      std::make_unique<DaoPinnedExtensionsContainer>(browser));
  pinned_extensions_->SetProperty(views::kMarginsKey, gfx::Insets::VH(0, 2));

  // Chat button (opens agent sidebar)
  chat_button_ = AddChildView(std::make_unique<NavIconButton>(
      base::BindRepeating(&DaoAddressBarView::OnChatButtonPressed,
                          base::Unretained(this)),
      LucideIcon::kSparkles,
      l10n_util::GetStringUTF16(IDS_DAO_ASSISTANT_TOGGLE_ACCESSIBLE_NAME)));
  chat_button_->SetTooltipText(
      l10n_util::GetStringFUTF16(
          IDS_DAO_ASSISTANT_TOGGLE_TOOLTIP,
          ui::Accelerator(ui::VKEY_E, ui::EF_PLATFORM_ACCELERATOR)
              .GetShortcutText()));

  // Control center button (fixed at right edge)
  control_center_button_ = AddChildView(
      std::make_unique<DaoControlCenterButton>(browser));

  mcp_service_subscription_ = DaoMcpService::Get()->AddObserver(
      base::BindRepeating(&DaoAddressBarView::OnMcpServiceStatusChanged,
                          base::Unretained(this)));
  tab_strip_model_->AddObserver(this);
  ObserveActiveWebContents();
  UpdateURL();
  UpdateBackgroundColor();
}

DaoAddressBarView::~DaoAddressBarView() {
  CloseHighPerformancePopup();
  CloseMcpControlPopup();
  if (tab_strip_model_) {
    tab_strip_model_->RemoveObserver(this);
  }
}

void DaoAddressBarView::OnTabStripModelChanged(
    TabStripModel* tab_strip_model,
    const TabStripModelChange& change,
    const TabStripSelectionChange& selection) {
  CloseMcpControlPopup();
  ObserveActiveWebContents();
  UpdateURL();
  UpdateBackgroundColor();
}

void DaoAddressBarView::OnTabChangedAt(tabs::TabInterface* tab,
                                       TabChangeType change_type) {
  // Only update if the changed tab is the active one
  if (tab_strip_model_ && tab == tab_strip_model_->GetActiveTab()) {
    if (change_type == TabChangeType::kLoadingOnly) {
      UpdateStopRefreshButton();
      return;
    }
    UpdateURL();
    UpdateBackgroundColor();
  }
}

void DaoAddressBarView::UpdateURL() {
  if (!tab_strip_model_) {
    host_label_->SetText(u"");
    path_label_->SetText(u"");
    return;
  }

  auto* web_contents = tab_strip_model_->GetActiveWebContents();
  if (!web_contents) {
    host_label_->SetText(u"");
    path_label_->SetText(u"");
    return;
  }

  GURL url = web_contents->GetVisibleURL();
  if (!url.is_valid()) {
    host_label_->SetText(u"");
    path_label_->SetText(u"");
    return;
  }

  // For non-standard schemes (about:blank, dao://, etc.), show full URL
  // in the host label with no path split.
  if (!url.SchemeIsHTTPOrHTTPS()) {
    host_label_->SetText(base::UTF8ToUTF16(url.spec()));
    path_label_->SetText(u"");
    return;
  }

  // Host part
  std::string host(url.host());
  if (url.has_port()) {
    host += ":";
    host += url.port();
  }
  host_label_->SetText(base::UTF8ToUTF16(host));

  // Path + query + fragment part
  std::string path_and_query(url.path());
  if (url.has_query()) {
    path_and_query += "?";
    path_and_query += url.query();
  }
  if (url.has_ref()) {
    path_and_query += "#";
    path_and_query += url.ref();
  }
  if (path_and_query == "/") {
    path_and_query.clear();
  }
  if (!path_and_query.empty()) {
    path_label_->SetText(base::UTF8ToUTF16(path_and_query));
  } else {
    path_label_->SetText(u"");
  }
}

void DaoAddressBarView::UpdateSecurityButton() {
  bool visible = false;
  content::WebContents* web_contents =
      tab_strip_model_ ? tab_strip_model_->GetActiveWebContents() : nullptr;
  if (web_contents) {
    const security_state::SecurityLevel level =
        chrome_security_state::GetSecurityLevel(web_contents);
    visible = level == security_state::WARNING ||
              level == security_state::DANGEROUS;
  }
  static_cast<views::FlexLayout*>(url_container_->GetLayoutManager())
      ->SetInteriorMargin(visible ? gfx::Insets::TLBR(2, 4, 2, 8)
                                  : gfx::Insets::VH(2, 8));
  security_button_->SetVisible(visible);
}

bool DaoAddressBarView::OnMousePressed(const ui::MouseEvent& event) {
  // If the click lands on the control center button, let it handle it
  if (control_center_button_ && control_center_button_->GetVisible()) {
    gfx::Point pt = event.location();
    views::View::ConvertPointToTarget(this, control_center_button_, &pt);
    if (control_center_button_->HitTestPoint(pt)) {
      return false;  // Let the button handle the click
    }
  }
  // If the click lands on the sidebar toggle button, let it handle it
  if (sidebar_toggle_button_ && sidebar_toggle_button_->GetVisible()) {
    gfx::Point pt = event.location();
    views::View::ConvertPointToTarget(this, sidebar_toggle_button_, &pt);
    if (sidebar_toggle_button_->HitTestPoint(pt)) {
      return false;  // Let the button handle the click
    }
  }
  // If the click lands on any nav button, let it handle it
  for (views::Button* btn : {back_button_.get(), forward_button_.get(),
                              stop_refresh_button_.get(), security_button_.get(),
                              high_performance_indicator_.get(),
                              mcp_control_button_.get(), chat_button_.get()}) {
    if (btn && btn->GetVisible()) {
      gfx::Point pt = event.location();
      views::View::ConvertPointToTarget(this, btn, &pt);
      if (btn->HitTestPoint(pt)) {
        return false;
      }
    }
  }
  // If the click lands on any pinned extension icon, let it handle it
  if (pinned_extensions_ && pinned_extensions_->GetVisible()) {
    gfx::Point pt = event.location();
    views::View::ConvertPointToTarget(this, pinned_extensions_, &pt);
    if (pinned_extensions_->HitTestPoint(pt)) {
      return false;
    }
  }
  // Only clicking the URL pill opens the command bar; other empty areas
  // are left unhandled so the window can be dragged.
  if (url_container_ &&
      url_container_->GetMirroredBounds().Contains(event.location())) {
    BrowserView* browser_view =
        BrowserView::GetBrowserViewForBrowser(browser_);
    if (browser_view && browser_view->dao_command_bar()) {
      browser_view->dao_command_bar()->Show();
    }
    return true;
  }
  return false;
}

void DaoAddressBarView::OnMouseMoved(const ui::MouseEvent& event) {
  bool over_url = url_container_ && url_container_->GetVisible() &&
                  url_container_->GetMirroredBounds().Contains(event.location());
  UpdateUrlContainerHover(over_url);
}

void DaoAddressBarView::OnMouseExited(const ui::MouseEvent& event) {
  UpdateUrlContainerHover(false);
}

void DaoAddressBarView::UpdateUrlContainerHover(bool hovered) {
  if (url_hovered_ == hovered) {
    return;
  }
  url_hovered_ = hovered;
  if (url_container_) {
    if (hovered) {
      url_container_->SetBackground(
          views::CreateRoundedRectBackground(kUrlHoverBg, kUrlPillRadius));
    } else {
      url_container_->SetBackground(nullptr);
    }
  }
}

views::View* DaoAddressBarView::control_center_button() const {
  return control_center_button_;
}

bool DaoAddressBarView::IsExtensionVisible(
    const std::string& extension_id) const {
  auto* button = pinned_extensions_->GetButtonForExtension(extension_id);
  return button && !button->GetVisibleBounds().IsEmpty();
}

gfx::Size DaoAddressBarView::CalculatePreferredSize(
    const views::SizeBounds& available_size) const {
  return gfx::Size(0, kBarHeight);
}

void DaoAddressBarView::Layout(PassKey) {
  // All address bars, including split panes, avoid the same window controls.
  int right_inset = 0;
  if (auto* browser_view = BrowserView::GetBrowserViewForBrowser(browser_)) {
    gfx::Rect controls = browser_view->GetDaoWindowControlsBounds();
    controls = views::View::ConvertRectToTarget(browser_view, this, controls);
    if (controls.Intersects(GetLocalBounds())) {
      right_inset = width() - std::max(0, controls.x());
    }
  }
  auto* layout = static_cast<views::FlexLayout*>(GetLayoutManager());
  const auto margin = gfx::Insets::TLBR(0, 0, 0, right_inset);
  if (layout->interior_margin() != margin) {
    layout->SetInteriorMargin(margin);
  }
  LayoutSuperclass<views::View>(this);
}

void DaoAddressBarView::OnBackgroundColorChanged() {
  UpdateBackgroundColor();
}

SkColor DaoAddressBarView::GetCurrentPageBackgroundColor() const {
  if (tab_strip_model_) {
    auto* web_contents = tab_strip_model_->GetActiveWebContents();
    if (web_contents) {
      auto web_contents_color = web_contents->GetBackgroundColor();
      if (web_contents_color.has_value()) {
        return web_contents_color.value();
      }

      auto* rwhv = web_contents->GetRenderWidgetHostView();
      if (rwhv) {
        auto color = rwhv->GetBackgroundColor();
        if (color.has_value()) {
          return color.value();
        }
      }
    }
  }
  return SK_ColorWHITE;
}

void DaoAddressBarView::UpdateBackgroundColor() {
  SkColor bg_color = GetCurrentPageBackgroundColor();
  SetBackground(views::CreateSolidBackground(bg_color));
  UpdateUrlTextColors(bg_color);

  // The bottom separator belongs to the expanded address bar chrome. Remove
  // the border entirely in the collapsed immersive layout so it collapses
  // together with the rest of the chrome.
  if (sidebar_collapsed_) {
    SetBorder(nullptr);
  } else {
    int r = SkColorGetR(bg_color);
    int g = SkColorGetG(bg_color);
    int b = SkColorGetB(bg_color);
    double luminance = 0.299 * r + 0.587 * g + 0.114 * b;
    SkColor separator_color = luminance < 128
                                  ? SkColorSetARGB(25, 255, 255, 255)
                                  : SkColorSetARGB(25, 0, 0, 0);
    SetBorder(views::CreateSolidSidedBorder(gfx::Insets::TLBR(0, 0, 1, 0),
                                            separator_color));
  }

  UpdateToggleButtonColor();
  UpdateNavButtonColors();
#if BUILDFLAG(IS_WIN)
  // Caption glyphs use this surface's contrast, but live in a separate layer.
  if (GetWidget()) {
    if (auto* button = GetWidget()->GetRootView()->GetViewByID(
            VIEW_ID_MINIMIZE_BUTTON)) {
      button->parent()->SchedulePaint();
    }
  }
#endif
  SchedulePaint();
}

void DaoAddressBarView::UpdateUrlTextColors(SkColor background_color) {
  if (!host_label_ || !path_label_) {
    return;
  }

  const int r = SkColorGetR(background_color);
  const int g = SkColorGetG(background_color);
  const int b = SkColorGetB(background_color);
  const double luminance = 0.299 * r + 0.587 * g + 0.114 * b;
  const bool dark_background = luminance < 128;

  host_label_->SetEnabledColor(
      dark_background ? kHostColorDarkBg : kHostColorLightBg);
  path_label_->SetEnabledColor(
      dark_background ? kPathColorDarkBg : kPathColorLightBg);
}

void DaoAddressBarView::ObserveActiveWebContents() {
  if (!tab_strip_model_) {
    return;
  }
  auto* web_contents = tab_strip_model_->GetActiveWebContents();
  if (web_contents != content::WebContentsObserver::web_contents()) {
    CloseHighPerformancePopup();
    high_performance_subscription_ = {};
    content::WebContentsObserver::Observe(web_contents);
    if (web_contents) {
      high_performance_subscription_ = DaoHighPerformanceMode::AddObserver(
          web_contents,
          base::BindRepeating(&DaoAddressBarView::UpdateHighPerformanceIndicator,
                              base::Unretained(this)));
    }
  }
  UpdateNavButtonEnabled();
  UpdateStopRefreshButton();
  UpdateSecurityButton();
  UpdateMcpControlButton();
  UpdateHighPerformanceIndicator(DaoHighPerformanceMode::IsEnabled(web_contents));
}

void DaoAddressBarView::WebContentsDestroyed() {
  high_performance_subscription_ = {};
  content::WebContentsObserver::Observe(nullptr);
  UpdateMcpControlButton();
  UpdateHighPerformanceIndicator(false);
}

std::unique_ptr<ui::MenuModel> DaoAddressBarView::CreateHistoryMenuModel(
    bool forward) const {
  if (!browser_ || !tab_strip_model_ ||
      !tab_strip_model_->GetActiveWebContents()) {
    return nullptr;
  }

  return std::make_unique<BackForwardMenuModel>(
      browser_,
      forward ? BackForwardMenuModel::ModelType::kForward
              : BackForwardMenuModel::ModelType::kBackward);
}

size_t DaoAddressBarView::GetHistoryMenuItemCountForTesting(
    bool forward) const {
  std::unique_ptr<ui::MenuModel> menu_model = CreateHistoryMenuModel(forward);
  return menu_model ? menu_model->GetItemCount() : 0;
}

size_t DaoAddressBarView::GetBackHistoryMenuItemCountForTesting() const {
  return GetHistoryMenuItemCountForTesting(/*forward=*/false);
}

size_t DaoAddressBarView::GetForwardHistoryMenuItemCountForTesting() const {
  return GetHistoryMenuItemCountForTesting(/*forward=*/true);
}

void DaoAddressBarView::SetSidebarCollapsed(bool collapsed) {
  if (sidebar_collapsed_ == collapsed) {
    return;
  }
  sidebar_collapsed_ = collapsed;

  // Update the bottom separator together with the collapsed chrome state.
  UpdateBackgroundColor();

  if (traffic_light_spacer_) {
#if BUILDFLAG(IS_MAC)
    // In fullscreen there are no traffic lights, so never show the spacer.
    bool fullscreen = GetWidget() && GetWidget()->IsFullscreen();
    traffic_light_spacer_->SetVisible(collapsed && !fullscreen);
#else
    traffic_light_spacer_->SetVisible(false);
#endif
  }
  if (left_spacer_) {
    left_spacer_->SetVisible(!collapsed);
  }

  if (sidebar_toggle_button_) {
    sidebar_toggle_button_->SetVisible(collapsed);
    if (collapsed) {
      UpdateToggleButtonColor();
    }
  }
}

void DaoAddressBarView::UpdateToggleButtonColor() {
  if (!sidebar_toggle_button_) {
    return;
  }
  // Adapt icon color to match the address bar background luminance
  SkColor bg_color = GetCurrentPageBackgroundColor();
  int r = SkColorGetR(bg_color);
  int g = SkColorGetG(bg_color);
  int b = SkColorGetB(bg_color);
  double luminance = 0.299 * r + 0.587 * g + 0.114 * b;
  bool dark_background = luminance < 128;
  SkColor icon_color = dark_background
      ? SkColorSetARGB(180, 255, 255, 255)  // dark bg → white icon
      : SkColorSetARGB(160, 0, 0, 0);       // light bg → dark icon
  SkColor hover_bg = dark_background
      ? SkColorSetARGB(20, 255, 255, 255)
      : SkColorSetARGB(20, 0, 0, 0);
  auto* toggle = static_cast<NavIconButton*>(sidebar_toggle_button_.get());
  toggle->SetIconColor(icon_color);
  toggle->SetHoverBgColor(hover_bg);
}

void DaoAddressBarView::OnToggleButtonPressed() {
  if (toggle_callback_) {
    toggle_callback_.Run();
    return;
  }
  // Fallback: directly toggle sidebar via BrowserView
  BrowserView* browser_view =
      BrowserView::GetBrowserViewForBrowser(browser_);
  if (browser_view && browser_view->dao_sidebar()) {
    browser_view->dao_sidebar()->ToggleCollapsed();
  }
}

void DaoAddressBarView::OnBackButtonPressed() {
  if (!browser_) {
    return;
  }
  if (chrome::CanGoBack(browser_)) {
    chrome::GoBack(browser_, WindowOpenDisposition::CURRENT_TAB);
  }
}

void DaoAddressBarView::OnForwardButtonPressed() {
  if (!browser_) {
    return;
  }
  if (chrome::CanGoForward(browser_)) {
    chrome::GoForward(browser_, WindowOpenDisposition::CURRENT_TAB);
  }
}

void DaoAddressBarView::OnStopRefreshButtonPressed() {
  if (!tab_strip_model_) {
    return;
  }
  content::WebContents* contents = tab_strip_model_->GetActiveWebContents();
  if (!contents) {
    return;
  }
  if (is_loading_) {
    contents->Stop();
  } else {
    contents->GetController().Reload(content::ReloadType::NORMAL, true);
  }
}

void DaoAddressBarView::OnSecurityButtonPressed() {
  content::WebContents* contents =
      tab_strip_model_ ? tab_strip_model_->GetActiveWebContents() : nullptr;
  content::NavigationEntry* entry =
      contents ? contents->GetController().GetVisibleEntry() : nullptr;
  if (!entry || entry->IsInitialEntry() || !security_button_ || !GetWidget()) {
    return;
  }

  auto specification = PageInfoBubbleSpecification::Builder(
                           views::BubbleAnchor(security_button_),
                           GetWidget()->GetNativeWindow(), contents,
                           entry->GetVirtualURL())
                           .Build();
  views::BubbleDialogDelegateView* bubble =
      PageInfoBubbleView::CreatePageInfoBubble(std::move(specification));
  bubble->GetWidget()->Show();
}

void DaoAddressBarView::UpdateMcpControlButton() {
  const bool visible = DaoMcpService::Get()->IsTargetControlled(web_contents());
  mcp_control_button_->SetVisible(visible);
  if (!visible) {
    CloseMcpControlPopup();
  }
}

void DaoAddressBarView::UpdateHighPerformanceIndicator(bool enabled) {
  high_performance_indicator_->SetVisible(enabled);
  if (!enabled) {
    CloseHighPerformancePopup();
  }
}

void DaoAddressBarView::OnHighPerformanceIndicatorPressed() {
  if (auto* popup = high_performance_popup_tracker_.view();
      popup && popup->GetWidget() &&
      (!popup->GetWidget()->IsClosed() ||
       popup->GetWidget()->closed_reason() ==
           views::Widget::ClosedReason::kLostFocus)) {
    CloseHighPerformancePopup();
    return;
  }

  auto* contents = web_contents();
  if (!DaoHighPerformanceMode::IsEnabled(contents)) {
    return;
  }

  auto bubble = std::make_unique<views::BubbleDialogDelegate>(
      high_performance_indicator_, views::BubbleBorder::TOP_LEFT);
  bubble->SetTitle(
      l10n_util::GetStringUTF16(IDS_DAO_HIGH_PERFORMANCE_MODE_ENABLED));
  bubble->SetShowCloseButton(true);
  bubble->SetButtons(static_cast<int>(ui::mojom::DialogButton::kNone));
  bubble->set_fixed_width(320);

  auto body = std::make_unique<views::View>();
  auto* layout = body->SetLayoutManager(std::make_unique<views::BoxLayout>(
      views::BoxLayout::Orientation::kVertical, gfx::Insets(), 8));
  layout->set_cross_axis_alignment(
      views::BoxLayout::CrossAxisAlignment::kStretch);
  for (const auto& [message_id, color] :
       {std::pair(IDS_DAO_HIGH_PERFORMANCE_MODE_DESCRIPTION, TextPrimary()),
        std::pair(IDS_DAO_HIGH_PERFORMANCE_MODE_RESOURCE_USAGE,
                  TextSecondary())}) {
    auto label =
        std::make_unique<views::Label>(l10n_util::GetStringUTF16(message_id));
    label->SetHorizontalAlignment(gfx::ALIGN_LEFT);
    label->SetMultiLine(true);
    label->SetAutoColorReadabilityEnabled(false);
    label->SetEnabledColor(color);
    body->AddChildView(std::move(label));
  }
  body->AddChildView(CreateDaoDialogButton(
      base::BindRepeating(
          [](base::WeakPtr<content::WebContents> target) {
            if (target) {
              DaoHighPerformanceMode::SetEnabled(target.get(), false);
            }
          },
          contents->GetWeakPtr()),
      l10n_util::GetStringUTF16(IDS_DAO_HIGH_PERFORMANCE_MODE_TURN_OFF),
      std::nullopt, ui::ButtonStyle::kTonal));

  auto* popup = body.get();
  bubble->SetContentsView(std::move(body));
  auto* widget = views::BubbleDialogDelegate::CreateBubbleDeprecated(
      std::move(bubble), views::Widget::InitParams::NATIVE_WIDGET_OWNS_WIDGET);
  high_performance_popup_tracker_.SetView(popup);
  widget->Show();
}

void DaoAddressBarView::CloseHighPerformancePopup() {
  auto* popup = high_performance_popup_tracker_.view();
  high_performance_popup_tracker_.SetView(nullptr);
  if (popup && popup->GetWidget()) {
    popup->GetWidget()->Close();
  }
}

void DaoAddressBarView::OnMcpControlButtonPressed() {
  if (mcp_control_popup_tracker_.view()) {
    CloseMcpControlPopup();
    return;
  }

  if (!DaoMcpService::Get()->IsTargetControlled(web_contents())) {
    UpdateMcpControlButton();
    return;
  }

  auto popup =
      std::make_unique<DaoMcpControlBannerView>(mcp_control_button_, browser_);
  DaoMcpControlBannerView* popup_ptr = popup.get();
  views::Widget* widget = views::BubbleDialogDelegate::CreateBubbleDeprecated(
      std::move(popup),
      views::Widget::InitParams::NATIVE_WIDGET_OWNS_WIDGET);
  mcp_control_popup_tracker_.SetView(popup_ptr);
  widget->Show();
}

void DaoAddressBarView::CloseMcpControlPopup() {
  views::View* popup = mcp_control_popup_tracker_.view();
  mcp_control_popup_tracker_.SetView(nullptr);
  if (popup && popup->GetWidget()) {
    popup->GetWidget()->Close();
  }
}

void DaoAddressBarView::OnMcpServiceStatusChanged(const DaoMcpServiceStatus&) {
  UpdateMcpControlButton();
  auto* popup = views::AsViewClass<DaoMcpControlBannerView>(
      mcp_control_popup_tracker_.view());
  if (popup && !popup->UpdateConnections()) {
    CloseMcpControlPopup();
  }
}

void DaoAddressBarView::OnChatButtonPressed() {
  BrowserView* browser_view =
      BrowserView::GetBrowserViewForBrowser(browser_);
  if (browser_view && browser_view->dao_agent_sidebar()) {
    bool expanded = browser_view->dao_agent_sidebar()->Toggle();
    if (chat_button_) {
      static_cast<NavIconButton*>(chat_button_.get())->SetHighlighted(expanded);
    }
  }
}

void DaoAddressBarView::SetChatButtonHighlighted(bool highlighted) {
  if (chat_button_) {
    static_cast<NavIconButton*>(chat_button_.get())->SetHighlighted(highlighted);
  }
}

void DaoAddressBarView::UpdateNavButtonEnabled() {
  if (!tab_strip_model_) {
    return;
  }
  content::WebContents* contents = tab_strip_model_->GetActiveWebContents();
  bool can_back = browser_ && chrome::CanGoBack(browser_);
  bool can_forward = contents && contents->GetController().CanGoForward();

  if (back_button_) {
    static_cast<NavIconButton*>(back_button_.get())->SetNavEnabled(can_back);
  }
  if (forward_button_) {
    static_cast<NavIconButton*>(forward_button_.get())->SetNavEnabled(can_forward);
  }
}

void DaoAddressBarView::UpdateStopRefreshButton() {
  if (!tab_strip_model_ || !stop_refresh_button_) {
    return;
  }
  content::WebContents* contents = tab_strip_model_->GetActiveWebContents();
  const bool is_loading = contents && contents->ShouldShowLoadingUI();
  if (is_loading_ == is_loading) {
    return;
  }
  is_loading_ = is_loading;

  auto* btn = static_cast<NavIconButton*>(stop_refresh_button_.get());
  if (is_loading_) {
    btn->SetIcon(LucideIcon::kX);
    btn->SetAccessibleName(l10n_util::GetStringUTF16(
        IDS_DAO_ADDRESS_BAR_STOP_LOADING_ACCESSIBLE_NAME));
  } else {
    btn->SetIcon(LucideIcon::kRotateCw);
    btn->SetAccessibleName(
        l10n_util::GetStringUTF16(IDS_DAO_ADDRESS_BAR_RELOAD_ACCESSIBLE_NAME));
  }
}

void DaoAddressBarView::DidStartLoading() {
  UpdateStopRefreshButton();
}

void DaoAddressBarView::DidStopLoading() {
  UpdateStopRefreshButton();
  UpdateNavButtonEnabled();
}

void DaoAddressBarView::DidFinishNavigation(
    content::NavigationHandle* navigation_handle) {
  if (navigation_handle->IsInPrimaryMainFrame() &&
      navigation_handle->HasCommitted()) {
    UpdateURL();
    UpdateBackgroundColor();
  }
  UpdateNavButtonEnabled();
  UpdateStopRefreshButton();
}

void DaoAddressBarView::DidChangeVisibleSecurityState() {
  UpdateSecurityButton();
}

void DaoAddressBarView::UpdateNavButtonColors() {
  SkColor bg_color = GetCurrentPageBackgroundColor();
  int r = SkColorGetR(bg_color);
  int g = SkColorGetG(bg_color);
  int b = SkColorGetB(bg_color);
  double luminance = 0.299 * r + 0.587 * g + 0.114 * b;
  bool dark_background = luminance < 128;
  SkColor icon_color = dark_background
      ? SkColorSetARGB(180, 255, 255, 255)
      : SkColorSetARGB(160, 0, 0, 0);
  // Adaptive hover background: dark surfaces need white tint, light surfaces
  // need black tint, to keep the rounded highlight visible against any page.
  SkColor hover_bg = dark_background
      ? SkColorSetARGB(20, 255, 255, 255)
      : SkColorSetARGB(20, 0, 0, 0);

  for (views::Button* btn : {back_button_.get(), forward_button_.get(),
                              stop_refresh_button_.get(),
                              high_performance_indicator_.get(),
                              mcp_control_button_.get(), chat_button_.get()}) {
    if (btn) {
      auto* nav_btn = static_cast<NavIconButton*>(btn);
      nav_btn->SetIconColor(icon_color);
      nav_btn->SetHoverBgColor(hover_bg);
    }
  }
  if (security_button_) {
    static_cast<NavIconButton*>(security_button_.get())
        ->SetHoverBgColor(hover_bg);
  }
  if (control_center_button_) {
    control_center_button_->SetIconColor(icon_color);
    control_center_button_->SetHoverBackgroundColor(hover_bg);
  }
  if (pinned_extensions_) {
    pinned_extensions_->SetHoverBackgroundColor(hover_bg);
  }
}

gfx::Rect DaoAddressBarView::url_container_bounds() const {
  if (!url_container_) {
    return gfx::Rect();
  }
  return url_container_->GetMirroredBounds();
}

std::u16string DaoAddressBarView::GetHostTextForTesting() const {
  return host_label_ ? std::u16string(host_label_->GetText())
                     : std::u16string();
}

std::u16string DaoAddressBarView::GetPathTextForTesting() const {
  return path_label_ ? std::u16string(path_label_->GetText())
                     : std::u16string();
}

DaoMcpControlBannerView*
DaoAddressBarView::mcp_control_popup_for_testing() {
  return static_cast<DaoMcpControlBannerView*>(
      mcp_control_popup_tracker_.view());
}

std::vector<gfx::Rect> DaoAddressBarView::interactive_rects() const {
  std::vector<gfx::Rect> rects;
  // URL pill
  if (url_container_ && url_container_->GetVisible()) {
    rects.push_back(url_container_->GetMirroredBounds());
  }
  // Navigation buttons
  for (views::Button* btn : {back_button_.get(), forward_button_.get(),
                              stop_refresh_button_.get(), security_button_.get(),
                              high_performance_indicator_.get(),
                              mcp_control_button_.get(), chat_button_.get()}) {
    if (btn && btn->GetVisible()) {
      rects.push_back(btn->GetMirroredBounds());
    }
  }
  // Pinned extension buttons
  if (pinned_extensions_ && pinned_extensions_->GetVisible()) {
    for (const auto& rect : pinned_extensions_->GetButtonRects()) {
      gfx::Rect adjusted = rect;
      adjusted.Offset(
          pinned_extensions_->GetMirroredBounds().origin().OffsetFromOrigin());
      rects.push_back(adjusted);
    }
  }
  // Toggle button
  if (sidebar_toggle_button_ && sidebar_toggle_button_->GetVisible()) {
    rects.push_back(sidebar_toggle_button_->GetMirroredBounds());
  }
  // Control center button
  if (control_center_button_ && control_center_button_->GetVisible()) {
    rects.push_back(control_center_button_->GetMirroredBounds());
  }
  return rects;
}

}  // namespace dao
