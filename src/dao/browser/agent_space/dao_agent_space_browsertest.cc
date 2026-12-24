// Copyright 2026 Dao Browser Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include <algorithm>
#include <atomic>
#include <optional>
#include <string>
#include <utility>

#include "base/auto_reset.h"
#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/memory/raw_ptr.h"
#include "base/run_loop.h"
#include "base/scoped_observation.h"
#include "base/strings/strcat.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/task/sequenced_task_runner.h"
#include "base/test/bind.h"
#include "base/test/run_until.h"
#include "base/test/test_future.h"
#include "base/test/values_test_util.h"
#include "base/threading/thread_restrictions.h"
#include "base/values.h"
#include "build/build_config.h"
#include "chrome/browser/autocomplete/tab_matcher_desktop.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/lifetime/application_lifetime_desktop.h"
#include "chrome/browser/lifetime/browser_shutdown.h"
#include "chrome/browser/profiles/keep_alive/profile_keep_alive_types.h"
#include "chrome/browser/profiles/keep_alive/scoped_profile_keep_alive.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/profiles/profile_manager.h"
#include "chrome/browser/profiles/profile_test_util.h"
#include "chrome/browser/search_engines/template_url_service_factory.h"
#include "chrome/browser/tab_list/constants.h"
#include "chrome/browser/tab_list/tab_list_interface.h"
#include "chrome/browser/ui/browser.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/browser_window/public/global_browser_collection.h"
#include "chrome/browser/ui/browser_window/public/profile_browser_collection.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/views/frame/browser_view.h"
#include "chrome/test/base/in_process_browser_test.h"
#include "chrome/test/base/ui_test_utils.h"
#include "components/javascript_dialogs/app_modal_dialog_controller.h"
#include "components/javascript_dialogs/app_modal_dialog_view.h"
#include "components/keep_alive_registry/keep_alive_types.h"
#include "components/keep_alive_registry/scoped_keep_alive.h"
#include "components/omnibox/browser/autocomplete_match.h"
#include "components/omnibox/browser/autocomplete_match_type.h"
#include "components/prefs/pref_service.h"
#include "components/tabs/public/tab_interface.h"
#include "content/public/browser/web_contents.h"
#include "content/public/test/browser_test.h"
#include "content/public/test/browser_test_utils.h"
#include "content/public/test/url_loader_interceptor.h"
#include "dao/browser/agent/dao_agent_lock_tab_helper.h"
#include "dao/browser/agent_space/dao_agent_space.h"
#include "dao/browser/agent_space/dao_agent_space_service.h"
#include "dao/browser/agent_space/dao_hidden_browser.h"
#include "dao/browser/automation/dao_browser_tool_types.h"
#include "dao/browser/dao_pref_names.h"
#include "dao/browser/mcp/dao_mcp_service.h"
#include "dao/browser/ui/views/dao_agent_cursor_view.h"
#include "dao/browser/ui/views/dao_command_bar_view.h"
#include "dao/browser/ui/views/dao_tab_identity.h"
#include "dao/browser/ui/webui/dao_sidebar_ui.h"
#include "net/dns/mock_host_resolver.h"
#include "services/network/test/test_utils.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "ui/base/base_window.h"
#include "ui/events/event.h"

#if BUILDFLAG(IS_MAC)
#include "ui/base/test/scoped_fake_nswindow_fullscreen.h"
#include "ui/views/widget/widget.h"
#include "ui/views/widget/widget_observer.h"
#endif

namespace dao {
namespace {

class DaoAgentSpaceBrowserTest : public InProcessBrowserTest {
 protected:
  void SetUpOnMainThread() override {
    InProcessBrowserTest::SetUpOnMainThread();
    host_resolver()->AddRule("*", "127.0.0.1");
    ASSERT_TRUE(embedded_test_server()->Start());
    service_ = DaoAgentSpaceService::GetForProfile(browser()->GetProfile());
    ASSERT_TRUE(service_);
  }

  void TearDownOnMainThread() override {
    for (DaoAgentSpace* space : service_->GetSpaces()) {
      service_->Stop(space->id());
    }
    service_ = nullptr;
    InProcessBrowserTest::TearDownOnMainThread();
  }

  std::string StartCall(std::string name,
                        base::DictValue arguments,
                        DaoAgentSpaceService::ResultCallback callback,
                        DaoAgentSpaceClient client = {
                            DaoToolClient::kDaoAgent, "test-client", "Test agent"}) {
    const std::string request_id = base::NumberToString(++next_request_id_);
    DaoBrowserToolCall call;
    call.request_id = request_id;
    call.name = std::move(name);
    call.arguments = std::move(arguments);
    service_->ExecuteTool(client, std::move(call), std::move(callback));
    return request_id;
  }

  DaoBrowserToolResult Call(std::string name,
                            base::DictValue arguments,
                            DaoToolClient client = DaoToolClient::kDaoAgent) {
    base::test::TestFuture<DaoBrowserToolResult> future;
    StartCall(std::move(name), std::move(arguments), future.GetCallback(),
              {client, "test-client", "Test agent"});
    return future.Take();
  }

  std::string CreateSpace(const GURL& url) {
    DaoBrowserToolResult result =
        Call("create_space",
             base::DictValue().Set("name", "Test task").Set("url", url.spec()));
    EXPECT_FALSE(result.error) << result.error->message;
    const std::string* space_id =
        result.data.is_dict() ? result.data.GetDict().FindString("space_id")
                              : nullptr;
    EXPECT_TRUE(space_id);
    return space_id ? *space_id : std::string();
  }

  DaoAgentSpace* Space(const std::string& space_id) {
    return service_->FindSpace(space_id);
  }

  base::Value Eval(const std::string& space_id, const std::string& code) {
    DaoBrowserToolResult result =
        Call("execute_script",
             base::DictValue().Set("space_id", space_id).Set("code", code));
    EXPECT_FALSE(result.error) << result.error->message;
    const base::Value* value =
        result.data.is_dict() ? result.data.GetDict().Find("result") : nullptr;
    return value ? value->Clone() : base::Value();
  }

  std::string EvalText(const std::string& space_id, const std::string& code) {
    base::Value value = Eval(space_id, code);
    return value.is_string() ? value.GetString() : value.DebugString();
  }

  bool WaitForLoad(const std::string& space_id) {
    return base::test::RunUntil([&] {
      DaoAgentSpace* space = Space(space_id);
      content::WebContents* contents =
          space ? space->GetCurrentContents() : nullptr;
      return contents && !contents->IsLoading() &&
             !contents->GetLastCommittedURL().is_empty();
    });
  }

  std::string ErrorCode(const DaoBrowserToolResult& result) {
    return result.error
               ? std::string(DaoToolErrorCodeToString(result.error->code))
               : std::string();
  }

  raw_ptr<DaoAgentSpaceService> service_ = nullptr;
  int next_request_id_ = 0;
};

IN_PROC_BROWSER_TEST_F(DaoAgentSpaceBrowserTest,
                       RejectsExpiredConsentBeforeExecutingSpaceTools) {
  DaoAgentSpaceClient client{DaoToolClient::kMcp, "expiring-client", "Test"};
  client.authorization_deadline = base::TimeTicks::Now();
  DaoBrowserToolCall call;
  call.request_id = "expired-create";
  call.name = "create_space";
  call.arguments.Set("name", "Must not open");
  base::test::TestFuture<DaoBrowserToolResult> future;
  service_->ExecuteTool(client, std::move(call), future.GetCallback());
  EXPECT_EQ("AUTHORIZATION_DENIED", ErrorCode(future.Take()));
  EXPECT_EQ(0u, service_->GetActiveSpaceCount());
}

IN_PROC_BROWSER_TEST_F(DaoAgentSpaceBrowserTest,
                       CreatesHiddenWindowThatFindersSkip) {
  const size_t browsers_before =
      GlobalBrowserCollection::GetInstance()->GetSize();
  const std::string space_id =
      CreateSpace(embedded_test_server()->GetURL("/title1.html"));
  DaoAgentSpace* space = Space(space_id);
  ASSERT_TRUE(space);
  BrowserWindowInterface* space_browser = space->browser();
  ASSERT_TRUE(space_browser);

  EXPECT_EQ(browsers_before + 1,
            GlobalBrowserCollection::GetInstance()->GetSize());
  EXPECT_FALSE(space_browser->GetWindow()->IsVisible());
  EXPECT_TRUE(IsDaoHiddenBrowser(space_browser));
  EXPECT_NE(space_browser,
            GlobalBrowserCollection::GetInstance()->GetLastActiveBrowser());
  EXPECT_NE(space_browser,
            ProfileBrowserCollection::GetForProfile(browser()->GetProfile())
                ->FindTabbedBrowser(false));
  EXPECT_EQ(1, space->GetTabCount());
  EXPECT_EQ(1, TabListInterface::From(browser())->GetTabCount());
}

IN_PROC_BROWSER_TEST_F(DaoAgentSpaceBrowserTest,
                       SharesEightActiveSpacesAcrossClients) {
  const GURL blank("about:blank");
  for (int i = 0; i < 8; ++i) {
    ASSERT_FALSE(CreateSpace(blank).empty());
  }
  auto extra = Call("create_space", base::DictValue().Set("name", "Extra"),
                    DaoToolClient::kMcp);
  EXPECT_EQ("SPACE_LIMIT_REACHED", ErrorCode(extra));
  ASSERT_EQ(8u, service_->GetActiveSpaceCount());

  ASSERT_TRUE(service_->Stop(service_->GetSpaces().front()->id()));
  EXPECT_FALSE(CreateSpace(blank).empty());
  EXPECT_EQ(8u, service_->GetActiveSpaceCount());
}

IN_PROC_BROWSER_TEST_F(DaoAgentSpaceBrowserTest, AllowsTenTabsPerSpace) {
  const std::string id = CreateSpace(GURL("about:blank"));
  ASSERT_TRUE(Space(id));
  auto open_tab = [&](const std::string& space_id) {
    return Call("open_tab", base::DictValue().Set("space_id", space_id));
  };
  for (int i = 1; i < 10; ++i) {
    ASSERT_TRUE(open_tab(id).ok);
  }
  EXPECT_EQ("SPACE_LIMIT_REACHED", ErrorCode(open_tab(id)));
  EXPECT_EQ(10, Space(id)->GetTabCount());
  const std::string other_id = CreateSpace(GURL("about:blank"));
  EXPECT_TRUE(open_tab(other_id).ok);
}

IN_PROC_BROWSER_TEST_F(DaoAgentSpaceBrowserTest,
                       CommandBarIgnoresHiddenAndVisibleTaskTabs) {
  const GURL url = embedded_test_server()->GetURL("/title2.html");
  const std::string space_id = CreateSpace(url);
  ASSERT_TRUE(WaitForLoad(space_id));
  auto* profile = browser()->GetProfile();
  TabMatcherDesktop matcher(TemplateURLServiceFactory::GetForProfile(profile),
                            profile);
  auto* bar =
      BrowserView::GetBrowserViewForBrowser(browser())->dao_command_bar();
  AutocompleteMatch task(nullptr, 1000, false,
                         omnibox::AutocompleteMatchType::kOpenTab);
  task.destination_url = url;
  task.description = Space(space_id)->GetCurrentContents()->GetTitle();
  task.contents = task.fill_into_edit = u"Task tab";
  task.has_tab_match = true;

  for (bool visible : {false, true}) {
    SCOPED_TRACE(visible);
    if (visible) {
      ASSERT_TRUE(service_->ShowWindow(space_id));
      browser()->GetWindow()->Activate();
    }
    EXPECT_FALSE(matcher.IsTabOpenWithURL(url, nullptr));
    EXPECT_FALSE(std::ranges::contains(
        matcher.GetOpenTabs(nullptr, /*exclude_active_tab=*/false), url,
        &TabMatcher::TabWrapper::url));
    for (const char* strategy : {prefs::kCommandBarDefault,
                                 prefs::kCommandBarTypedFirst,
                                 prefs::kCommandBarArc}) {
      SCOPED_TRACE(strategy);
      profile->GetPrefs()->SetString(prefs::kDaoCommandBarSuggestionStrategy,
                                     strategy);
      bar->ShowForNewTab();
      EXPECT_EQ(0, bar->GetVisibleSuggestionCountForTesting());
      // Even a stale provider result must pass the window check.
      bar->SetUserInputAndInlineAutocompletionForTesting(u"task", u"");
      bar->SetAutocompleteMatchesForTesting({task}, true);
      for (int i = 0; i < bar->GetVisibleSuggestionCountForTesting(); ++i) {
        EXPECT_NE(task.contents, bar->GetVisibleSuggestionTitleForTesting(i));
      }
      bar->Hide();
    }
  }
}

IN_PROC_BROWSER_TEST_F(DaoAgentSpaceBrowserTest,
                       CommandBarSwitchesOnlyToUserTabsWithSameUrl) {
  auto* profile = browser()->GetProfile();
  profile->GetPrefs()->SetBoolean(prefs::kDaoAskAiEnabled, false);
  const GURL url = embedded_test_server()->GetURL("/title1.html");
  const std::string space_id = CreateSpace(url);
  ASSERT_TRUE(WaitForLoad(space_id));
  ASSERT_TRUE(service_->ShowWindow(space_id));
  browser()->GetWindow()->Activate();

  auto* bar =
      BrowserView::GetBrowserViewForBrowser(browser())->dao_command_bar();
  auto* tabs = browser()->tab_strip_model();
  auto* origin = tabs->GetActiveWebContents();
  AutocompleteMatch bookmark(nullptr, 1000, false,
                             omnibox::AutocompleteMatchType::kBookmarkTitle);
  bookmark.destination_url = url;
  bookmark.contents = bookmark.fill_into_edit = u"Handoff notes";
  bookmark.contents_class = {
      {0, AutocompleteMatch::ACMatchClassification::NONE}};
  bookmark.has_tab_match = true;
  AutocompleteMatch history = bookmark;
  history.type = omnibox::AutocompleteMatchType::kHistoryUrl;
  auto accept = [&](const AutocompleteMatch& match) {
    bar->SetUserInputAndInlineAutocompletionForTesting(u"handoff", u"");
    bar->SetAutocompleteMatchesForTesting({match}, true);
    if (bar->GetVisibleSuggestionTitleForTesting(0) != match.contents) {
      // Typed input first reserves the first row for a search.
      bar->HandleKeyEvent(nullptr, ui::KeyEvent(ui::EventType::kKeyPressed,
                                                ui::VKEY_DOWN, ui::EF_NONE));
    }
    ASSERT_EQ(match.contents, bar->GetVisibleSuggestionTitleForTesting(
                                  bar->GetSelectedIndexForTesting()));
    bar->HandleKeyEvent(nullptr, ui::KeyEvent(ui::EventType::kKeyPressed,
                                              ui::VKEY_RETURN, ui::EF_NONE));
  };
  for (const char* strategy : {prefs::kCommandBarDefault,
                               prefs::kCommandBarTypedFirst,
                               prefs::kCommandBarArc}) {
    SCOPED_TRACE(strategy);
    profile->GetPrefs()->SetString(prefs::kDaoCommandBarSuggestionStrategy,
                                   strategy);
    // Cmd+T must open the bookmark even with a stale URL-only tab flag.
    bar->ShowForNewTab();
    accept(bookmark);
    ASSERT_EQ(2, tabs->count());
    auto* opened = tabs->GetActiveWebContents();
    ASSERT_TRUE(content::WaitForLoadStop(opened));
    EXPECT_EQ(url, opened->GetLastCommittedURL());
    EXPECT_NE(opened, Space(space_id)->GetCurrentContents());

    // Cmd+L may now switch to the user's copy without another navigation.
    tabs->ActivateTabAt(tabs->GetIndexOfWebContents(origin));
    bar->Show();
    accept(history);
    EXPECT_EQ(opened, tabs->GetActiveWebContents());
    ASSERT_EQ(2, tabs->count());
    tabs->CloseWebContentsAt(tabs->GetIndexOfWebContents(opened),
                             TabCloseTypes::CLOSE_NONE);
  }
}

IN_PROC_BROWSER_TEST_F(DaoAgentSpaceBrowserTest,
                       ClosingTaskWindowKeepsSpaceRunning) {
  const std::string space_id =
      CreateSpace(embedded_test_server()->GetURL("/title1.html"));
  ASSERT_TRUE(WaitForLoad(space_id));
  DaoAgentSpace* space = Space(space_id);
  BrowserWindowInterface* space_browser = space->browser();
  Eval(space_id, "window.savedTaskState = 'still running'");

  for (bool take_over : {false, true}) {
    SCOPED_TRACE(take_over);
    ASSERT_TRUE(service_->ShowWindow(space_id));
    if (take_over) {
      ASSERT_TRUE(service_->TakeOver(space_id));
      EXPECT_EQ(DaoAgentSpaceState::kUserInControl, space->state());
    }
    EXPECT_TRUE(space_browser->GetWindow()->IsVisible());
    space_browser->GetWindow()->Close();
    ASSERT_TRUE(base::test::RunUntil([&] {
      return !space->browser() || !space->browser()->GetWindow()->IsVisible();
    }));
    ASSERT_EQ(space_browser, space->browser());
    EXPECT_EQ(DaoAgentSpaceState::kRunning, space->state());
    EXPECT_TRUE(IsDaoHiddenBrowser(space_browser));
    EXPECT_EQ(base::Value("still running"),
              Eval(space_id, "window.savedTaskState"));
    EXPECT_EQ(base::Value("visible"), Eval(space_id, "document.visibilityState"));
  }

  ASSERT_TRUE(service_->Stop(space_id));
  EXPECT_EQ(DaoAgentSpaceState::kStopped, space->state());
  ASSERT_TRUE(base::test::RunUntil([&] { return !space->browser(); }));
  EXPECT_EQ("SPACE_CLOSED",
            ErrorCode(Call("get_page_info",
                           base::DictValue().Set("space_id", space_id))));
}

#if BUILDFLAG(IS_MAC)
class ReopenTaskWindowOnFullscreenExit : public views::WidgetObserver {
 public:
  explicit ReopenTaskWindowOnFullscreenExit(DaoAgentSpace* space)
      : space_(space) {
    observation_.Observe(
        BrowserView::GetBrowserViewForBrowser(space->browser())->GetWidget());
  }

  bool reopened() const { return reopened_; }

  void OnWidgetShowStateChanged(views::Widget* widget) override {
    if (widget->IsFullscreen()) {
      return;
    }
    observation_.Reset();
    EXPECT_TRUE(widget->IsVisible());
    space_->ShowWindow();
    reopened_ = true;
  }

  void OnWidgetDestroying(views::Widget* widget) override {
    observation_.Reset();
  }

 private:
  const raw_ptr<DaoAgentSpace> space_;
  bool reopened_ = false;
  base::ScopedObservation<views::Widget, views::WidgetObserver> observation_{this};
};

IN_PROC_BROWSER_TEST_F(DaoAgentSpaceBrowserTest,
                       HidingFullscreenTaskWindowExitsFullscreen) {
  ui::test::ScopedFakeNSWindowFullscreen fake_fullscreen_window;
  const std::string space_id =
      CreateSpace(embedded_test_server()->GetURL("/title1.html"));
  ASSERT_TRUE(WaitForLoad(space_id));
  DaoAgentSpace* space = Space(space_id);
  BrowserWindowInterface* space_browser = space->browser();
  Eval(space_id, "window.savedTaskState = 'still running'");

  for (bool use_close_button : {true, false}) {
    SCOPED_TRACE(use_close_button);
    ASSERT_TRUE(service_->TakeOver(space_id));
    EXPECT_EQ(DaoAgentSpaceState::kUserInControl, space->state());
    ui_test_utils::ToggleFullscreenModeAndWait(space_browser);
    ASSERT_TRUE(space_browser->GetWindow()->IsFullscreen());

    if (use_close_button) {
      space_browser->GetWindow()->Close();
    } else {
      ASSERT_TRUE(service_->HideWindow(space_id));
    }
    ASSERT_TRUE(base::test::RunUntil([&] {
      return !space->browser() || !space->IsWindowVisible();
    }));
    ASSERT_EQ(space_browser, space->browser());
    EXPECT_FALSE(space_browser->GetWindow()->IsFullscreen());
    EXPECT_EQ(DaoAgentSpaceState::kRunning, space->state());
    EXPECT_EQ(base::Value("still running"),
              Eval(space_id, "window.savedTaskState"));
    EXPECT_EQ(base::Value("visible"), Eval(space_id, "document.visibilityState"));

    ASSERT_TRUE(service_->ShowWindow(space_id));
    EXPECT_TRUE(space->IsWindowVisible());
    EXPECT_FALSE(space_browser->GetWindow()->IsFullscreen());
  }
}

IN_PROC_BROWSER_TEST_F(DaoAgentSpaceBrowserTest,
                       ReopeningDuringFullscreenExitCancelsHide) {
  ui::test::ScopedFakeNSWindowFullscreen fake_fullscreen_window;
  const std::string space_id =
      CreateSpace(embedded_test_server()->GetURL("/title1.html"));
  ASSERT_TRUE(WaitForLoad(space_id));
  DaoAgentSpace* space = Space(space_id);
  BrowserWindowInterface* space_browser = space->browser();
  ASSERT_TRUE(service_->TakeOver(space_id));
  ui_test_utils::ToggleFullscreenModeAndWait(space_browser);
  ASSERT_TRUE(space_browser->GetWindow()->IsFullscreen());

  // The fake native transition completes inside HideWindow(), before it returns.
  ReopenTaskWindowOnFullscreenExit reopen_on_exit(space);
  ASSERT_TRUE(service_->HideWindow(space_id));
  ASSERT_TRUE(base::test::RunUntil([&] { return reopen_on_exit.reopened(); }));
  EXPECT_EQ(space_browser, space->browser());
  EXPECT_FALSE(space_browser->GetWindow()->IsFullscreen());
  EXPECT_TRUE(space->IsWindowVisible());
  EXPECT_EQ(DaoAgentSpaceState::kUserInControl, space->state());
  base::test::TestFuture<DaoBrowserToolResult> pending;
  StartCall("get_page_info", base::DictValue().Set("space_id", space_id),
            pending.GetCallback());
  EXPECT_FALSE(pending.IsReady());
  ASSERT_TRUE(service_->Stop(space_id));
  EXPECT_EQ("SPACE_CLOSED", ErrorCode(pending.Take()));
}
#endif  // BUILDFLAG(IS_MAC)

IN_PROC_BROWSER_TEST_F(DaoAgentSpaceBrowserTest,
                       ClosingProfileWindowsStopsSpacesWithoutBeforeUnload) {
  auto user_browser = browser()->GetWeakPtr();
  for (bool with_callback : {false, true}) {
    SCOPED_TRACE(with_callback);
    ProfileManager* manager = g_browser_process->profile_manager();
    Profile& profile = profiles::testing::CreateProfileSync(
        manager, manager->GenerateNextProfileDirectoryPath());
    auto keep_alive = ScopedProfileKeepAlive::TryAcquire(
        &profile, ProfileKeepAliveOrigin::kBrowserWindow);
    ASSERT_TRUE(keep_alive);
    auto profile_browser = CreateBrowser(&profile)->GetWeakPtr();
    base::AutoReset<raw_ptr<DaoAgentSpaceService>> use_profile(
        &service_, DaoAgentSpaceService::GetForProfile(&profile));
    base::ScopedClosureRunner stop_spaces(base::BindOnce(
        [](DaoAgentSpaceService* service) {
          for (DaoAgentSpace* space : service->GetSpaces()) {
            service->Stop(space->id());
          }
        },
        base::Unretained(service_.get())));
    const std::string space_id =
        CreateSpace(embedded_test_server()->GetURL("/title1.html"));
    ASSERT_TRUE(WaitForLoad(space_id));
    DaoAgentSpace* space = Space(space_id);
    auto space_browser = space->browser()->GetWeakPtr();
    if (with_callback) {
      ASSERT_TRUE(service_->ShowWindow(space_id));
    }

    ASSERT_FALSE(browser_shutdown::IsTryingToQuit());
    if (with_callback) {
      base::test::TestFuture<const base::FilePath&> closed;
      chrome::CloseAllBrowsersWithProfile(
          &profile, /*skip_beforeunload=*/false,
          closed.GetRepeatingCallback(), base::NullCallback());
      EXPECT_EQ(profile.GetPath(), closed.Get());
    } else {
      chrome::CloseAllBrowsersWithProfile(&profile);
    }

    ASSERT_TRUE(base::test::RunUntil(
        [&] { return !space_browser && !profile_browser; }));
    EXPECT_EQ(DaoAgentSpaceState::kStopped, space->state());
    EXPECT_EQ("SPACE_CLOSED",
              ErrorCode(Call("get_page_info",
                             base::DictValue().Set("space_id", space_id))));
    EXPECT_TRUE(user_browser);
  }
}

IN_PROC_BROWSER_TEST_F(DaoAgentSpaceBrowserTest,
                       ClosingIncognitoProfileStopsCleanSpace) {
  DaoBrowserToolResult result =
      Call("create_space", base::DictValue()
                               .Set("name", "Clean task")
                               .Set("url", embedded_test_server()
                                               ->GetURL("/title1.html")
                                               .spec())
                               .Set("logins", false));
  ASSERT_FALSE(result.error) << result.error->message;
  const std::string space_id = *result.data.GetDict().FindString("space_id");
  ASSERT_TRUE(WaitForLoad(space_id));
  DaoAgentSpace* space = Space(space_id);
  auto space_browser = space->browser()->GetWeakPtr();
  Profile* profile = space_browser->GetProfile();
  ASSERT_TRUE(profile->IsOffTheRecord());

  chrome::CloseAllBrowsersWithIncognitoProfile(profile,
                                              /*skip_beforeunload=*/false);
  ASSERT_TRUE(base::test::RunUntil([&] { return !space_browser; }));
  EXPECT_EQ(DaoAgentSpaceState::kStopped, space->state());
  EXPECT_EQ("SPACE_CLOSED",
            ErrorCode(Call("get_page_info",
                           base::DictValue().Set("space_id", space_id))));
}

IN_PROC_BROWSER_TEST_F(DaoAgentSpaceBrowserTest,
                       ClosingAllWindowsWithoutQuittingStopsSpaces) {
  ScopedKeepAlive keep_alive(KeepAliveOrigin::PANEL_VIEW,
                            KeepAliveRestartOption::DISABLED);
  Profile* profile = browser()->GetProfile();
  auto profile_keep_alive = ScopedProfileKeepAlive::TryAcquire(
      profile, ProfileKeepAliveOrigin::kBrowserWindow);
  ASSERT_TRUE(profile_keep_alive);
  const std::string space_id =
      CreateSpace(embedded_test_server()->GetURL("/title1.html"));
  ASSERT_TRUE(WaitForLoad(space_id));
  DaoAgentSpace* space = Space(space_id);
  auto space_browser = space->browser()->GetWeakPtr();

  ASSERT_FALSE(browser_shutdown::IsTryingToQuit());
  chrome::CloseAllBrowsers();
  EXPECT_TRUE(base::test::RunUntil(
      [] { return GlobalBrowserCollection::GetInstance()->IsEmpty(); }));
  EXPECT_FALSE(browser_shutdown::IsTryingToQuit());
  EXPECT_FALSE(space_browser);
  EXPECT_EQ(DaoAgentSpaceState::kStopped, space->state());
  EXPECT_EQ("SPACE_CLOSED",
            ErrorCode(Call("get_page_info",
                           base::DictValue().Set("space_id", space_id))));

  // Keep the fixture's profile and services alive after closing every window.
  SetBrowser(CreateBrowser(profile));
}

IN_PROC_BROWSER_TEST_F(DaoAgentSpaceBrowserTest,
                       CancellingCloseAllWindowsKeepsSpacesRunning) {
  content::WebContents* contents =
      browser()->tab_strip_model()->GetActiveWebContents();
  ASSERT_TRUE(content::NavigateToURL(
      contents, embedded_test_server()->GetURL("/beforeunload.html")));
  content::PrepContentsForBeforeUnloadTest(contents);
  const std::string space_id =
      CreateSpace(embedded_test_server()->GetURL("/title1.html"));
  ASSERT_TRUE(WaitForLoad(space_id));
  DaoAgentSpace* space = Space(space_id);
  auto space_browser = space->browser()->GetWeakPtr();
  auto user_browser = browser()->GetWeakPtr();

  ASSERT_FALSE(browser_shutdown::IsTryingToQuit());
  chrome::CloseAllBrowsers();
  auto* dialog = ui_test_utils::WaitForAppModalDialog();
  ASSERT_TRUE(dialog);
  EXPECT_EQ(DaoAgentSpaceState::kRunning, space->state());
  dialog->view()->CancelAppModalDialog();
  base::RunLoop().RunUntilIdle();
  ASSERT_TRUE(content::ExecJs(contents, "window.onbeforeunload = null;"));

  EXPECT_TRUE(user_browser);
  EXPECT_TRUE(space_browser);
  EXPECT_EQ(DaoAgentSpaceState::kRunning, space->state());
  EXPECT_EQ(base::Value("visible"), Eval(space_id, "document.visibilityState"));
}

IN_PROC_BROWSER_TEST_F(DaoAgentSpaceBrowserTest,
                       ClosingTaskWindowWhileQuittingStopsSpace) {
  const std::string space_id =
      CreateSpace(embedded_test_server()->GetURL("/title1.html"));
  ASSERT_TRUE(WaitForLoad(space_id));
  DaoAgentSpace* space = Space(space_id);
  ASSERT_TRUE(service_->ShowWindow(space_id));

  const bool was_quitting = browser_shutdown::IsTryingToQuit();
  base::ScopedClosureRunner restore_quit_state(
      base::BindOnce(&browser_shutdown::SetTryingToQuit, was_quitting));
  browser_shutdown::SetTryingToQuit(true);
  space->browser()->GetWindow()->Close();
  ASSERT_TRUE(base::test::RunUntil([&] { return !space->browser(); }));
  EXPECT_EQ(DaoAgentSpaceState::kStopped, space->state());
}

// The hidden window must behave like a foreground one: visible to the page,
// rendering frames and running timers at full speed.
IN_PROC_BROWSER_TEST_F(DaoAgentSpaceBrowserTest, HiddenPagesRenderNormally) {
  const std::string space_id =
      CreateSpace(embedded_test_server()->GetURL("/title1.html"));
  ASSERT_TRUE(WaitForLoad(space_id));
  EXPECT_EQ(base::Value("visible"), Eval(space_id, "document.visibilityState"));
  Eval(space_id,
       "window.__frames = 0; (function tick() { window.__frames++; "
       "requestAnimationFrame(tick); })(); true");
  int frames = 0;
  for (int attempt = 0; attempt < 50 && frames <= 10; ++attempt) {
    base::RunLoop wait;
    base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
        FROM_HERE, wait.QuitClosure(), base::Milliseconds(100));
    wait.Run();
    // execute_script reports values as text.
    base::StringToInt(EvalText(space_id, "window.__frames"), &frames);
  }
  EXPECT_GT(frames, 10);
}

// Sign-ins carry over: a cookie the user's window set is sent from a space,
// while a clean space starts without it.
IN_PROC_BROWSER_TEST_F(DaoAgentSpaceBrowserTest,
                       SpacesShareSignInsUnlessClean) {
  ASSERT_TRUE(content::NavigateToURL(
      browser()->tab_strip_model()->GetActiveWebContents(),
      embedded_test_server()->GetURL("a.test", "/set-cookie?dao_login=1")));
  const GURL echo =
      embedded_test_server()->GetURL("a.test", "/echoheader?Cookie");

  const std::string signed_in = CreateSpace(echo);
  ASSERT_TRUE(WaitForLoad(signed_in));
  EXPECT_EQ(base::Value("dao_login=1"),
            Eval(signed_in, "document.body.innerText.trim()"));

  DaoBrowserToolResult clean =
      Call("create_space", base::DictValue()
                               .Set("name", "Clean task")
                               .Set("url", echo.spec())
                               .Set("logins", false));
  ASSERT_FALSE(clean.error) << clean.error->message;
  const std::string clean_id = *clean.data.GetDict().FindString("space_id");
  ASSERT_TRUE(WaitForLoad(clean_id));
  EXPECT_EQ(base::Value("None"),
            Eval(clean_id, "document.body.innerText.trim()"));
  EXPECT_TRUE(Space(clean_id)->browser()->GetProfile()->IsOffTheRecord());
}

// Single-page apps keep working: client-side routes are what tools report.
IN_PROC_BROWSER_TEST_F(DaoAgentSpaceBrowserTest, SinglePageRoutesWork) {
  const std::string space_id =
      CreateSpace(embedded_test_server()->GetURL("/title1.html"));
  ASSERT_TRUE(WaitForLoad(space_id));
  EXPECT_EQ(base::Value("/app/orders"),
            Eval(space_id,
                 "history.pushState({}, '', '/app/orders'); "
                 "location.pathname"));
  DaoBrowserToolResult info =
      Call("get_page_info", base::DictValue().Set("space_id", space_id));
  ASSERT_FALSE(info.error) << info.error->message;
  EXPECT_NE(std::string::npos, info.data.DebugString().find("/app/orders"))
      << info.data.DebugString();
}

// Media plays in a hidden window as it would on screen.
IN_PROC_BROWSER_TEST_F(DaoAgentSpaceBrowserTest, HiddenVideosPlay) {
  const std::string space_id =
      CreateSpace(embedded_test_server()->GetURL("/title1.html"));
  ASSERT_TRUE(WaitForLoad(space_id));
  Eval(space_id,
       "window.__video = document.createElement('video');"
       "__video.muted = true; __video.src = '/media/bigbuck.webm';"
       "document.body.appendChild(__video); __video.play(); true");
  double played = 0;
  for (int attempt = 0; attempt < 100 && played < 0.5; ++attempt) {
    base::RunLoop wait;
    base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
        FROM_HERE, wait.QuitClosure(), base::Milliseconds(100));
    wait.Run();
    base::StringToDouble(EvalText(space_id, "__video.currentTime"), &played);
  }
  EXPECT_GE(played, 0.5);
}

// Nobody can see dialogs in a hidden window. Alerts let the page continue and
// are reported to the agent; confirm and prompt wait for the agent's answer
// instead of being cancelled, and block other tools until then.
IN_PROC_BROWSER_TEST_F(DaoAgentSpaceBrowserTest, AgentAnswersHiddenDialogs) {
  const std::string space_id =
      CreateSpace(embedded_test_server()->GetURL("/title1.html"));
  ASSERT_TRUE(WaitForLoad(space_id));

  DaoBrowserToolResult alert =
      Call("execute_script", base::DictValue()
                                 .Set("space_id", space_id)
                                 .Set("code", "alert('Saved'); 'after alert'"));
  ASSERT_FALSE(alert.error) << alert.error->message;
  EXPECT_EQ("after alert", *alert.data.GetDict().FindString("result"));
  const base::ListValue* dialogs = alert.data.GetDict().FindList("dialogs");
  ASSERT_TRUE(dialogs);
  ASSERT_EQ(1u, dialogs->size());
  EXPECT_EQ("Saved", *(*dialogs)[0].GetDict().FindString("message"));

  // A confirm stops the call that triggered it and every later page tool.
  DaoBrowserToolResult blocked =
      Call("execute_script",
           base::DictValue()
               .Set("space_id", space_id)
               .Set("code", "window.__answer = confirm('Delete it?'); true"));
  EXPECT_EQ("PAGE_DIALOG_OPEN", ErrorCode(blocked));
  ASSERT_TRUE(Space(space_id)->pending_dialog());
  EXPECT_EQ("confirm", Space(space_id)->pending_dialog()->type);
  EXPECT_EQ("PAGE_DIALOG_OPEN",
            ErrorCode(Call("get_page_info",
                           base::DictValue().Set("space_id", space_id))));

  DaoBrowserToolResult answer =
      Call("handle_dialog",
           base::DictValue().Set("space_id", space_id).Set("accept", true));
  ASSERT_FALSE(answer.error) << answer.error->message;
  EXPECT_FALSE(Space(space_id)->pending_dialog());
  EXPECT_EQ("true", EvalText(space_id, "window.__answer"));

  Call("execute_script",
       base::DictValue()
           .Set("space_id", space_id)
           .Set("code", "window.__name = prompt('Name?', 'Guest'); true"));
  ASSERT_TRUE(Space(space_id)->pending_dialog());
  ASSERT_FALSE(Call("handle_dialog", base::DictValue()
                                         .Set("space_id", space_id)
                                         .Set("accept", true)
                                         .Set("prompt_text", "Ada"))
                   .error);
  EXPECT_EQ("Ada", EvalText(space_id, "window.__name"));

  EXPECT_EQ(
      "INVALID_ARGUMENT",
      ErrorCode(Call(
          "handle_dialog",
          base::DictValue().Set("space_id", space_id).Set("accept", false))));
}

IN_PROC_BROWSER_TEST_F(DaoAgentSpaceBrowserTest,
                       BrowserToolsStayInsideTheSpace) {
  const std::string space_id =
      CreateSpace(embedded_test_server()->GetURL("/title1.html"));
  ASSERT_TRUE(WaitForLoad(space_id));
  const int user_tabs = TabListInterface::From(browser())->GetTabCount();

  DaoBrowserToolResult opened = Call(
      "open_tab",
      base::DictValue()
          .Set("space_id", space_id)
          .Set("url", embedded_test_server()->GetURL("/title2.html").spec())
          .Set("label", "Open second page"));
  ASSERT_FALSE(opened.error) << opened.error->message;
  EXPECT_EQ(2, Space(space_id)->GetTabCount());
  EXPECT_EQ(user_tabs, TabListInterface::From(browser())->GetTabCount());
  ASSERT_TRUE(WaitForLoad(space_id));

  // A popup from a page in the space opens as a tab of the same hidden window.
  // Pages open popups from a click, which carries a user gesture.
  const size_t browsers = GlobalBrowserCollection::GetInstance()->GetSize();
  Eval(space_id,
       content::JsReplace(
           "document.body.innerHTML = $1; true",
           base::StrCat(
               {"<button onclick=\"window.open('",
                embedded_test_server()->GetURL("/title3.html").spec(),
                "', '_blank', 'popup,width=300')\">Open popup</button>"})));
  DaoBrowserToolResult found =
      Call("query_elements", base::DictValue()
                                 .Set("space_id", space_id)
                                 .Set("role", "button")
                                 .Set("name", "Open popup"));
  ASSERT_FALSE(found.error) << found.error->message;
  const base::DictValue& query = found.data.GetDict();
  const base::ListValue* matches = query.FindList("matches");
  ASSERT_TRUE(matches && !matches->empty()) << query.DebugString();
  base::DictValue click = base::DictValue().Set("space_id", space_id);
  click.Set("ref_id", *(*matches)[0].GetDict().FindString("ref_id"));
  for (const char* key : {"document_id", "snapshot_id"}) {
    if (const base::Value* value = query.Find(key)) {
      click.Set(key, value->Clone());
    }
  }
  DaoBrowserToolResult clicked = Call("click_by_ref", std::move(click));
  ASSERT_FALSE(clicked.error) << clicked.error->message;
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return Space(space_id)->GetTabCount() == 3; }));
  EXPECT_EQ(browsers, GlobalBrowserCollection::GetInstance()->GetSize());
  EXPECT_FALSE(Space(space_id)->browser()->GetWindow()->IsVisible());

  const auto& events = Space(space_id)->events();
  ASSERT_FALSE(events.empty());
  bool saw_label = false;
  for (const DaoAgentSpaceEvent& event : events) {
    saw_label |= event.label == "Open second page";
  }
  EXPECT_TRUE(saw_label);
}

IN_PROC_BROWSER_TEST_F(DaoAgentSpaceBrowserTest,
                       FailedClickKeepsCursorUntilControlEnds) {
  const std::string space_id =
      CreateSpace(embedded_test_server()->GetURL("/title1.html"));
  ASSERT_TRUE(WaitForLoad(space_id));
  DaoAgentSpace* space = Space(space_id);
  ASSERT_TRUE(space);
  ASSERT_TRUE(service_->ShowWindow(space_id));
  content::WebContents* contents = space->GetCurrentContents();
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return CanAnimateAgentCursorForTarget(contents); }));
  DaoAgentCursorView* cursor =
      BrowserView::GetBrowserViewForBrowser(space->browser())->dao_agent_cursor();
  ASSERT_TRUE(cursor);
  ASSERT_TRUE(base::test::RunUntil([&] { return cursor->is_visible(); }));

  DaoBrowserToolResult move =
      Call("move_cursor", base::DictValue()
                              .Set("space_id", space_id)
                              .Set("x", 140.0)
                              .Set("y", 100.0));
  ASSERT_FALSE(move.error);
  const gfx::PointF position = cursor->cursor_position_for_testing();
  cursor->PlayClickRipple();

  DaoBrowserToolResult click =
      Call("agent_click", base::DictValue()
                              .Set("space_id", space_id)
                              .Set("selector", "#missing-target"));
  EXPECT_EQ("INVALID_ARGUMENT", ErrorCode(click));
  EXPECT_EQ(DaoAgentSpaceState::kRunning, space->state());
  EXPECT_TRUE(DaoAgentLockTabHelper::IsLocked(contents));
  EXPECT_TRUE(cursor->is_visible());
  EXPECT_EQ(position, cursor->cursor_position_for_testing());
  EXPECT_FALSE(cursor->is_animating_for_testing());
  EXPECT_FALSE(cursor->target_frame_for_testing());

  ASSERT_TRUE(service_->TakeOver(space_id));
  EXPECT_FALSE(DaoAgentLockTabHelper::IsLocked(contents));
  EXPECT_EQ(DaoAgentSpaceState::kUserInControl, space->state());
  EXPECT_TRUE(base::test::RunUntil([&] { return !cursor->is_visible(); }));
}

IN_PROC_BROWSER_TEST_F(DaoAgentSpaceBrowserTest,
                       TakeOverBlocksAgentUntilHandBack) {
  const std::string space_id =
      CreateSpace(embedded_test_server()->GetURL("/title1.html"));
  ASSERT_TRUE(WaitForLoad(space_id));

  ASSERT_TRUE(service_->TakeOver(space_id));
  EXPECT_EQ(DaoAgentSpaceState::kUserInControl, Space(space_id)->state());
  base::test::TestFuture<DaoBrowserToolResult> action;
  StartCall("execute_script",
            base::DictValue().Set("space_id", space_id).Set(
                "code", "window.replayed = true"),
            action.GetCallback());
  EXPECT_FALSE(action.IsReady());

  DaoAgentSpaceClient client{DaoToolClient::kDaoAgent, "test-client", "Test"};
  base::test::TestFuture<DaoBrowserToolResult> cancelled;
  const std::string request_id =
      StartCall("get_page_info", base::DictValue().Set("space_id", space_id),
                cancelled.GetCallback(), client);
  service_->CancelTool(client, request_id);
  EXPECT_EQ("TOOL_CANCELLED", ErrorCode(cancelled.Take()));
  EXPECT_FALSE(action.IsReady());

  bool allowed = true;
  client.authorization_check =
      base::BindRepeating([](bool* flag) { return *flag; }, &allowed);
  base::test::TestFuture<DaoBrowserToolResult> revoked;
  StartCall("get_page_info", base::DictValue().Set("space_id", space_id),
            revoked.GetCallback(), client);
  allowed = false;

  ASSERT_TRUE(service_->HandBack(space_id));
  EXPECT_EQ("AUTHORIZATION_DENIED", ErrorCode(revoked.Take()));
  auto result = action.Take();
  ASSERT_TRUE(result.ok);
  EXPECT_EQ(true, result.data.GetDict().FindBool("interrupted"));
  EXPECT_EQ(false, result.data.GetDict().FindBool("success"));
  EXPECT_TRUE(result.data.GetDict().FindDict("user_changes"));
  EXPECT_EQ(false, content::EvalJs(Space(space_id)->GetCurrentContents(),
                                   "window.replayed === true"));
}

IN_PROC_BROWSER_TEST_F(DaoAgentSpaceBrowserTest,
                       RequestUserHelpSelectsBackgroundTargetOnce) {
  const std::string space_id =
      CreateSpace(embedded_test_server()->GetURL("/title1.html"));
  ASSERT_TRUE(WaitForLoad(space_id));
  DaoAgentSpace* space = Space(space_id);
  auto* first = space->GetActiveContents();
  auto opened = Call(
      "open_tab",
      base::DictValue()
          .Set("space_id", space_id)
          .Set("url", embedded_test_server()->GetURL("/title2.html").spec()));
  ASSERT_TRUE(opened.ok);
  ASSERT_TRUE(WaitForLoad(space_id));
  auto* target = space->GetCurrentContents();
  ASSERT_NE(first, target);
  ASSERT_EQ(first, space->GetActiveContents());

  auto args = base::DictValue()
                  .Set("space_id", space_id)
                  .Set("reason", "Verify your identity");
  base::test::TestFuture<DaoBrowserToolResult> help;
  StartCall("request_user_help", args.Clone(), help.GetCallback());
  EXPECT_EQ(target, space->GetActiveContents());
  EXPECT_EQ(target, space->GetPreviewContents());
  EXPECT_FALSE(space->IsWindowVisible());
  ASSERT_TRUE(service_->ShowWindow(space_id));
  EXPECT_EQ(target, space->GetActiveContents());

  // Another waiter must not undo the user's tab choice.
  space->ActivateTab(GetSidebarTabId(first));
  base::test::TestFuture<DaoBrowserToolResult> waiting;
  StartCall("request_user_help", args.Clone(), waiting.GetCallback());
  ASSERT_TRUE(service_->ShowWindow(space_id));
  EXPECT_EQ(first, space->GetActiveContents());
  ASSERT_TRUE(service_->HandBack(space_id));
  EXPECT_TRUE(help.Take().ok);
  EXPECT_TRUE(waiting.Take().ok);

  // An explicit tab takes precedence even when the window is already open.
  space->ActivateTab(GetSidebarTabId(target));
  args.Set("tab_id", GetSidebarTabId(first));
  base::test::TestFuture<DaoBrowserToolResult> explicit_help;
  StartCall("request_user_help", std::move(args), explicit_help.GetCallback());
  EXPECT_EQ(first, space->GetActiveContents());
  EXPECT_EQ(target, space->GetCurrentContents());
  ASSERT_TRUE(service_->HandBack(space_id));
  EXPECT_TRUE(explicit_help.Take().ok);
}

IN_PROC_BROWSER_TEST_F(DaoAgentSpaceBrowserTest,
                       RequestUserHelpRejectsMissingTab) {
  const std::string space_id =
      CreateSpace(embedded_test_server()->GetURL("/title1.html"));
  ASSERT_TRUE(WaitForLoad(space_id));
  DaoAgentSpace* space = Space(space_id);
  auto* first = space->GetActiveContents();
  auto* tabs = TabListInterface::From(space->browser());
  auto* tab = tabs->OpenTab(embedded_test_server()->GetURL("/title2.html"),
                            /*index=*/0, /*foreground=*/false);
  ASSERT_TRUE(tab);
  const std::string closed_id = GetSidebarTabId(tab->GetContents());
  tabs->CloseTab(tab->GetHandle());
  ASSERT_TRUE(base::test::RunUntil([&] { return !space->FindTab(closed_id); }));

  const std::string outside_id =
      GetSidebarTabId(browser()->tab_strip_model()->GetActiveWebContents());
  for (const auto& id : {closed_id, outside_id}) {
    base::test::TestFuture<DaoBrowserToolResult> help;
    StartCall("request_user_help",
              base::DictValue()
                  .Set("space_id", space_id)
                  .Set("tab_id", id)
                  .Set("reason", "Verify your identity"),
              help.GetCallback());
    ASSERT_TRUE(help.IsReady());
    EXPECT_EQ("TAB_NOT_FOUND", ErrorCode(help.Take()));
    EXPECT_EQ(DaoAgentSpaceState::kRunning, space->state());
    EXPECT_EQ(first, space->GetActiveContents());
    EXPECT_TRUE(space->handoff_message().empty());
  }
}

IN_PROC_BROWSER_TEST_F(DaoAgentSpaceBrowserTest,
                       RequestUserHelpRestoresTargetAfterHiddenPopup) {
  const std::string space_id =
      CreateSpace(embedded_test_server()->GetURL("/title1.html"));
  ASSERT_TRUE(WaitForLoad(space_id));
  DaoAgentSpace* space = Space(space_id);
  auto* target = space->GetActiveContents();
  base::test::TestFuture<DaoBrowserToolResult> help;
  StartCall("request_user_help",
            base::DictValue()
                .Set("space_id", space_id)
                .Set("tab_id", GetSidebarTabId(target))
                .Set("reason", "Review the order"),
            help.GetCallback());
  ASSERT_EQ(DaoAgentSpaceState::kUserInControl, space->state());

  // A late popup can become active before the user opens the task window.
  ASSERT_TRUE(content::ExecJs(target, "window.open('/title2.html');"));
  ASSERT_TRUE(base::test::RunUntil([&] { return space->GetTabCount() == 2; }));
  ASSERT_FALSE(space->IsWindowVisible());
  auto* popup = space->GetActiveContents();
  ASSERT_NE(target, popup);
  EXPECT_EQ(target, space->GetPreviewContents());
  ASSERT_TRUE(service_->ShowWindow(space_id));
  EXPECT_EQ(target, space->GetActiveContents());

  space->ActivateTab(GetSidebarTabId(popup));
  ASSERT_TRUE(service_->ShowWindow(space_id));
  EXPECT_EQ(popup, space->GetActiveContents());
  EXPECT_EQ(popup, space->GetPreviewContents());
  ASSERT_TRUE(service_->HandBack(space_id));
  EXPECT_TRUE(help.Take().ok);
}

IN_PROC_BROWSER_TEST_F(DaoAgentSpaceBrowserTest,
                       RequestUserHelpSelectsPendingDialogTab) {
  const std::string space_id =
      CreateSpace(embedded_test_server()->GetURL("/title1.html"));
  ASSERT_TRUE(WaitForLoad(space_id));
  DaoAgentSpace* space = Space(space_id);
  auto* dialog_tab = TabListInterface::From(space->browser())->OpenTab(
      embedded_test_server()->GetURL("/title2.html"), /*index=*/0,
      /*foreground=*/false);
  ASSERT_TRUE(dialog_tab);
  auto* contents = dialog_tab->GetContents();
  ASSERT_TRUE(content::WaitForLoadStop(contents));
  ASSERT_NE(contents, space->GetCurrentContents());
  ASSERT_NE(contents, space->GetActiveContents());
  content::ExecuteScriptAsync(contents, "confirm('Continue?')");
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return space->pending_dialog().has_value(); }));

  base::test::TestFuture<DaoBrowserToolResult> help;
  StartCall("request_user_help",
            base::DictValue().Set("space_id", space_id).Set(
                "reason", "Review the confirmation"),
            help.GetCallback());
  EXPECT_EQ(contents, space->GetActiveContents());
  EXPECT_EQ(DaoAgentSpaceHandoffReason::kHelpRequested, space->handoff_reason());
  EXPECT_EQ("Review the confirmation", space->handoff_message());
  EXPECT_TRUE(space->AnswerDialog(false, std::string()));
  ASSERT_TRUE(service_->HandBack(space_id));
  EXPECT_TRUE(help.Take().ok);
}

IN_PROC_BROWSER_TEST_F(DaoAgentSpaceBrowserTest,
                       RequestUserHelpWaitsForHandBackOrWindowHidden) {
  const GURL initial_url = embedded_test_server()->GetURL("/title1.html");
  const GURL user_url = embedded_test_server()->GetURL("/title2.html");
  const std::string space_id = CreateSpace(initial_url);
  ASSERT_TRUE(WaitForLoad(space_id));
  DaoAgentSpace* space = Space(space_id);
  BrowserWindowInterface* space_browser = space->browser();

  for (const std::string action : {"hand_back", "close", "hide"}) {
    SCOPED_TRACE(action);
    ASSERT_TRUE(content::NavigateToURL(space->GetCurrentContents(), initial_url));
    base::test::TestFuture<DaoBrowserToolResult> help;
    DaoBrowserToolCall call;
    call.request_id = "help-" + action;
    call.name = "request_user_help";
    call.arguments = base::DictValue()
                         .Set("space_id", space_id)
                         .Set("reason", "Sign in to continue");
    service_->ExecuteTool({DaoToolClient::kDaoAgent, "test-client", "Test"},
                          std::move(call), help.GetCallback());
    EXPECT_FALSE(help.IsReady());
    EXPECT_EQ(DaoAgentSpaceState::kUserInControl, space->state());
    EXPECT_EQ("Sign in to continue", space->handoff_message());
    base::test::TestFuture<DaoBrowserToolResult> waiting;
    StartCall("get_page_info", base::DictValue().Set("space_id", space_id),
              waiting.GetCallback());
    EXPECT_FALSE(waiting.IsReady());

    ASSERT_TRUE(service_->ShowWindow(space_id));
    ASSERT_TRUE(content::NavigateToURL(space->GetCurrentContents(), user_url));
    EXPECT_FALSE(help.IsReady());
    if (action == "hand_back") {
      ASSERT_TRUE(service_->HandBack(space_id));
    } else {
      if (action == "close") {
        space_browser->GetWindow()->Close();
      } else {
        ASSERT_TRUE(service_->HideWindow(space_id));
      }
      ASSERT_TRUE(base::test::RunUntil([&] {
        return !space->browser() || !space->IsWindowVisible();
      }));
    }
    ASSERT_EQ(space_browser, space->browser());
    ASSERT_TRUE(help.IsReady());
    ASSERT_TRUE(waiting.IsReady());
    EXPECT_EQ(true, waiting.Get().data.GetDict().FindBool("interrupted"));
    DaoBrowserToolResult result = help.Take();
    ASSERT_FALSE(result.error);
    const base::DictValue* changes = result.data.GetDict().FindDict("user_changes");
    ASSERT_TRUE(changes);
    const base::ListValue* navigated = changes->FindList("navigated_tabs");
    ASSERT_TRUE(navigated);
    ASSERT_EQ(1u, navigated->size());
    EXPECT_EQ(base::DictValue()
                  .Set("tab_id", GetSidebarTabId(space->GetCurrentContents()))
                  .Set("from", initial_url.spec())
                  .Set("to", user_url.spec()),
              (*navigated)[0].GetDict());
    EXPECT_EQ(DaoAgentSpaceState::kRunning, space->state());
    EXPECT_EQ(DaoAgentSpaceHandoffReason::kNone, space->handoff_reason());
    EXPECT_TRUE(space->handoff_message().empty());
    EXPECT_EQ(base::Value(user_url.spec()), Eval(space_id, "location.href"));
  }
}

IN_PROC_BROWSER_TEST_F(DaoAgentSpaceBrowserTest, FinishKeepsChosenTabs) {
  const GURL url = embedded_test_server()->GetURL("/title2.html");
  const std::string space_id = CreateSpace(url);
  ASSERT_TRUE(WaitForLoad(space_id));
  DaoAgentSpace* space = Space(space_id);
  const base::DictValue info = space->ToDict(false);
  const std::string tab_id = *info.FindString("tab_id");
  const int user_tabs = TabListInterface::From(browser())->GetTabCount();

  DaoBrowserToolResult finished =
      Call("finish_space", base::DictValue()
                               .Set("space_id", space_id)
                               .Set("keep", base::ListValue().Append(tab_id))
                               .Set("summary", "Found it"));
  ASSERT_FALSE(finished.error) << finished.error->message;
  EXPECT_EQ(DaoAgentSpaceState::kFinished, space->state());
  EXPECT_EQ(user_tabs + 1, TabListInterface::From(browser())->GetTabCount());
  ASSERT_TRUE(base::test::RunUntil([&] { return !space->browser(); }));
  const base::ListValue final_tabs = space->SerializeTabs();
  ASSERT_EQ(1u, final_tabs.size());
  EXPECT_EQ(url.spec(), *final_tabs[0].GetDict().FindString("url"));
  EXPECT_TRUE(service_->OpenResultTab(space_id, tab_id, browser()));
  EXPECT_EQ(user_tabs + 1, TabListInterface::From(browser())->GetTabCount());
  EXPECT_EQ(
      url,
      browser()->tab_strip_model()->GetActiveWebContents()->GetVisibleURL());

  DaoBrowserToolResult after =
      Call("get_page_info", base::DictValue().Set("space_id", space_id));
  EXPECT_EQ("SPACE_CLOSED", ErrorCode(after));
}

IN_PROC_BROWSER_TEST_F(DaoAgentSpaceBrowserTest,
                       FinishWithoutKeptTabsPromotesExistingResults) {
  base::ScopedAllowBlockingForTesting allow_blocking;
  auto* profile = browser()->GetProfile();
  constexpr char kFolders[] =
      R"({"version":1,"items":[)"
      R"({"type":"folder","id":"work","name":"Work","collapsed":false,"children":[]},)"
      R"({"type":"folder","id":"dao-agent-results","name":"Saved","collapsed":true,"children":[]}]})";
  ASSERT_TRUE(DaoSidebarUIHandler::UpdateFolderData(profile, "", kFolders));

  for (bool finish : {false, true}) {
    const std::string id = CreateSpace(GURL("about:blank"));
    if (finish) {
      auto result = Call("finish_space", base::DictValue()
                                             .Set("space_id", id)
                                             .Set("keep", base::ListValue()));
      ASSERT_FALSE(result.error) << result.error->message;
    } else {
      ASSERT_TRUE(service_->Stop(id));
    }
    DaoSidebarUIHandler::WaitForFolderFileTasksForTesting();
    auto saved = DaoSidebarUIHandler::ReadFolderData(profile);
    ASSERT_TRUE(saved);
    const auto data = base::test::ParseJsonDict(*saved);
    const auto& items = *data.FindList("items");
    ASSERT_FALSE(items.empty());
    EXPECT_EQ(finish ? "dao-agent-results" : "work",
              *items.front().GetDict().FindString("id"));
  }
}

IN_PROC_BROWSER_TEST_F(DaoAgentSpaceBrowserTest,
                       ClosedTaskPagesCanBeReviewedAndReopened) {
  const GURL first = embedded_test_server()->GetURL("/title1.html");
  const GURL second = embedded_test_server()->GetURL("/title2.html");
  for (bool finish : {true, false}) {
    const std::string id = CreateSpace(first);
    ASSERT_TRUE(WaitForLoad(id));
    DaoAgentSpace* space = Space(id);
    const base::ListValue initial_tabs = space->SerializeTabs();
    const std::string first_tab_id =
        *initial_tabs[0].GetDict().FindString("tab_id");
    TabListInterface* task_tabs = TabListInterface::From(space->browser());
    task_tabs->OpenTab(second, tab_list::kNoTabIndex, /*foreground=*/true);
    content::WebContents* second_page = task_tabs->GetActiveTab()->GetContents();
    ASSERT_TRUE(content::WaitForLoadStop(second_page));
    ASSERT_EQ(second, second_page->GetLastCommittedURL());
    const base::ListValue open_tabs = space->SerializeTabs();
    if (finish) {
      auto finished =
          Call("finish_space", base::DictValue()
                                   .Set("space_id", id)
                                   .Set("keep", base::ListValue())
                                   .Set("summary", "Found both pages"));
      ASSERT_FALSE(finished.error) << finished.error->message;
    } else {
      ASSERT_TRUE(service_->Stop(id));
    }
    ASSERT_TRUE(base::test::RunUntil([&] { return !space->browser(); }));
    const base::DictValue data = space->ToDict(true);
    EXPECT_EQ(2, data.FindInt("tab_count"));
    const base::ListValue* final_tabs = data.FindList("tabs");
    ASSERT_TRUE(final_tabs);
    ASSERT_EQ(2u, final_tabs->size());
    EXPECT_EQ(open_tabs, *final_tabs);

    DaoAgentSpace restored(service_, "restored", "Task",
                           DaoToolClient::kDaoAgent, "Test", nullptr);
    restored.RestoreRecord(space->ToRecord());
    EXPECT_EQ(*final_tabs, restored.SerializeTabs());
    EXPECT_EQ(space->summary(), restored.summary());

    TabListInterface* user_tabs = TabListInterface::From(browser());
    const int before = user_tabs->GetTabCount();
    EXPECT_FALSE(service_->OpenResultTab(id, "unknown-tab", browser()));
    ASSERT_TRUE(service_->OpenResultTab(id, first_tab_id, browser()));
    EXPECT_EQ(before + 1, user_tabs->GetTabCount());
    content::WebContents* reopened = user_tabs->GetActiveTab()->GetContents();
    ASSERT_TRUE(content::WaitForLoadStop(reopened));
    EXPECT_EQ(first, reopened->GetLastCommittedURL());
    ASSERT_TRUE(service_->OpenResultTab(id, first_tab_id, browser()));
    EXPECT_EQ(before + 1, user_tabs->GetTabCount());
    EXPECT_EQ(reopened, user_tabs->GetActiveTab()->GetContents());

    ASSERT_TRUE(service_->Dismiss(id));
    EXPECT_FALSE(service_->OpenResultTab(id, first_tab_id, browser()));
    EXPECT_EQ(before + 1, user_tabs->GetTabCount());
  }
}

IN_PROC_BROWSER_TEST_F(DaoAgentSpaceBrowserTest,
                       RestoresPagesBeyondTheAgentTabLimitAfterTakeover) {
  base::ListValue tabs;
  for (int i = 0; i < DaoAgentSpaceService::kMaxTabsPerSpace; ++i) {
    tabs.Append(base::DictValue()
                    .Set("tab_id", base::NumberToString(i))
                    .Set("title", "Agent page")
                    .Set("url", "about:blank"));
  }
  tabs.Append(base::DictValue()
                  .Set("tab_id", "user-tab")
                  .Set("title", "Page opened during takeover")
                  .Set("url", "https://example.com/")
                  .Set("opened_by", "user")
                  .Set("active", true));

  DaoAgentSpace restored(service_, "restored", "Task", DaoToolClient::kDaoAgent,
                         "Test", nullptr);
  restored.RestoreRecord(base::DictValue().Set("tabs", tabs.Clone()));
  EXPECT_EQ(tabs, restored.SerializeTabs());
}

IN_PROC_BROWSER_TEST_F(DaoAgentSpaceBrowserTest,
                       RestoredTaskPagesValidateUrlsAndRespectCleanSpaces) {
  DaoAgentSpace restored(service_, "restored", "Task", DaoToolClient::kDaoAgent,
                         "Test", nullptr);
  base::DictValue record;
  restored.RestoreRecord(record);
  EXPECT_TRUE(restored.SerializeTabs().empty());
  record.Set("tabs", base::ListValue()
                         .Append("invalid")
                         .Append(base::DictValue().Set("tab_id", "incomplete"))
                         .Append(base::DictValue()
                                     .Set("tab_id", "unsafe")
                                     .Set("title", "Unsafe")
                                     .Set("url", "javascript:alert(1)")));
  restored.RestoreRecord(record);
  ASSERT_EQ(1u, restored.SerializeTabs().size());
  const int before = TabListInterface::From(browser())->GetTabCount();
  EXPECT_FALSE(restored.OpenResultTab(browser(), "unsafe"));
  EXPECT_EQ(before, TabListInterface::From(browser())->GetTabCount());

  restored.set_uses_logins(false);
  EXPECT_FALSE(restored.ToRecord().FindList("tabs"));
  record.Set("logins", false);
  restored.RestoreRecord(record);
  EXPECT_TRUE(restored.SerializeTabs().empty());
}

IN_PROC_BROWSER_TEST_F(DaoAgentSpaceBrowserTest, SpacesAreScopedToClient) {
  const std::string space_id =
      CreateSpace(embedded_test_server()->GetURL("/title1.html"));
  DaoBrowserToolResult other =
      Call("get_page_info", base::DictValue().Set("space_id", space_id),
           DaoToolClient::kMcp);
  EXPECT_EQ("SPACE_NOT_FOUND", ErrorCode(other));
  DaoBrowserToolResult listed =
      Call("list_spaces", base::DictValue(), DaoToolClient::kMcp);
  ASSERT_FALSE(listed.error);
  EXPECT_EQ(0, *listed.data.GetDict().FindInt("count"));
}

IN_PROC_BROWSER_TEST_F(DaoAgentSpaceBrowserTest,
                       SaveSkillRequiresDirectMcpConsent) {
  base::DictValue arguments;
  arguments.Set("skill_id", "publishing");
  arguments.Set("host", "example.com");
  arguments.Set("skill_md", "---\nname: Publishing\ndescription: Workflow\n"
                            "---\nSave the draft before publishing.\n");
  EXPECT_EQ("AUTHORIZATION_DENIED",
            ErrorCode(Call("save_skill", std::move(arguments),
                           DaoToolClient::kMcp)));

  DaoBrowserToolResult result = Call(
      "run_browser_script",
      base::DictValue().Set(
          "code",
          "try {\n"
          "  await dao.call('save_skill', {skill_id: 'publishing',\n"
          "    host: 'example.com', skill_md: '---\\nname: Publishing\\n' +\n"
          "      'description: Workflow\\n---\\nSave the draft.\\n'});\n"
          "  return 'unexpected success';\n"
          "} catch (e) { return e.code; }"),
      DaoToolClient::kMcp);
  ASSERT_FALSE(result.error);
  const std::string* code = result.data.GetDict().FindString("result");
  ASSERT_TRUE(code);
  EXPECT_EQ("AUTHORIZATION_DENIED", *code);
}

IN_PROC_BROWSER_TEST_F(DaoAgentSpaceBrowserTest,
                       CountsOnlySuccessfulDaoLiteCreations) {
  std::atomic<int> events{0};
  content::URLLoaderInterceptor interceptor(base::BindLambdaForTesting(
      [&](content::URLLoaderInterceptor::RequestParams* params) {
        const auto& request = params->url_request;
        if (request.url != GURL("https://app.tianji.dev/api/application/send")) {
          return false;
        }
        EXPECT_EQ("POST", request.method);
        EXPECT_EQ(network::mojom::CredentialsMode::kOmit,
                  request.credentials_mode);
        auto body = base::test::ParseJsonDict(network::GetUploadData(request));
        EXPECT_TRUE(body.RemoveByDottedPath("payload.application"));
        EXPECT_EQ(base::test::ParseJsonDict(R"({
                    "type": "event",
                    "payload": {"name": "dao_lite_task_created", "data": {}}
                  })"),
                  body);
        ++events;
        // A failed delivery must not affect creation or local counters.
        content::URLLoaderInterceptor::WriteResponse(
            "HTTP/1.1 503 Service Unavailable\n\n", "", params->client.get());
        return true;
      }));

  auto* profile_prefs = browser()->GetProfile()->GetPrefs();
  profile_prefs->SetDict(prefs::kDaoMcpUsageStats, base::test::ParseJsonDict(R"({
    "totalCalls": 7, "toolCalls": {"create_space": 7}, "lastReset": 1234
  })"));
  auto tasks_created = [&] {
    return BuildDaoMcpUsageStats(profile_prefs)
        .FindDouble("liteTasksCreated")
        .value_or(-1);
  };
  EXPECT_EQ(0, tasks_created());
  ASSERT_TRUE(Call("create_space", base::DictValue().Set("name", "Agent")).ok);
  EXPECT_FALSE(Call("create_space", base::DictValue().Set("name", " "),
                    DaoToolClient::kMcp).ok);
  EXPECT_EQ(0, tasks_created());
  EXPECT_EQ(0, events.load());

  ASSERT_TRUE(Call("create_space", base::DictValue().Set("name", "Direct"),
                   DaoToolClient::kMcp).ok);
  EXPECT_EQ(1, tasks_created());
  auto script = Call("run_browser_script", base::DictValue().Set("code", R"JS(
    const a = await dao.createSpace('First');
    await a.status('Working');
    await dao.createSpace('Second', 'about:blank', {logins: false});
    await a.finish();
  )JS"), DaoToolClient::kMcp);
  ASSERT_TRUE(script.ok) << script.data.DebugString();
  EXPECT_EQ(3, tasks_created());
  ASSERT_TRUE(base::test::RunUntil([&] { return events.load() >= 3; }));
  EXPECT_EQ(3, events.load());

  // These calls went straight to the space service, bypassing MCP dispatch.
  const auto usage = BuildDaoMcpUsageStats(profile_prefs);
  EXPECT_EQ(7, usage.FindDouble("totalCalls"));
  EXPECT_EQ(7, usage.FindDoubleByDottedPath("toolCalls.create_space"));
  EXPECT_EQ(1234, usage.FindDouble("lastReset"));
  ResetDaoMcpUsageStats(profile_prefs, base::Time::Now());
  EXPECT_EQ(0, tasks_created());
}

IN_PROC_BROWSER_TEST_F(DaoAgentSpaceBrowserTest,
                       ClosingBeforeCreationReplyDoesNotCount) {
  base::test::TestFuture<DaoBrowserToolResult> future;
  StartCall("create_space", base::DictValue().Set("name", "Cancelled"),
            future.GetCallback(), {DaoToolClient::kMcp, "client", "Test"});
  ASSERT_EQ(1u, service_->GetActiveSpaceCount());
  ASSERT_TRUE(service_->Stop(service_->GetSpaces().back()->id()));
  EXPECT_EQ("SPACE_CLOSED", ErrorCode(future.Take()));
  EXPECT_EQ(0, BuildDaoMcpUsageStats(browser()->GetProfile()->GetPrefs())
                   .FindDouble("liteTasksCreated"));
}

IN_PROC_BROWSER_TEST_F(DaoAgentSpaceBrowserTest,
                       ExternalScriptUploadsGeneratedFilesWithoutPicker) {
  const auto url = embedded_test_server()->GetURL("/title1.html");
  auto result = Call(
      "run_browser_script",
      base::DictValue().Set(
          "code", base::StrCat({"const s = await dao.createSpace('Upload', '",
                                url.spec(), "');",
                                R"JS(
            await s.eval("document.body.innerHTML = '<input type=file hidden multiple>'");
            const field = (await s.find({role:'file', require_count:1})).matches[0];
            const selected = await s.upload(field, [
              {name: 'report.txt', text: 'Summary \u2713'},
              {name: 'attachment.bin', base64: 'AP8Q', mime_type: 'application/x-test'}
            ], {label: 'Attach the files'});
            return {id: s.id, selected};
          )JS"})),
      DaoToolClient::kMcp);
  ASSERT_TRUE(result.ok) << result.data.DebugString();
  const auto* data = result.data.GetDict().FindDict("result");
  ASSERT_TRUE(data) << result.data.DebugString();
  EXPECT_EQ(2, data->FindIntByDottedPath("selected.count"));
  auto* space = Space(*data->FindString("id"));
  ASSERT_TRUE(space);
  EXPECT_EQ(DaoAgentSpaceState::kRunning, space->state());
  EXPECT_FALSE(space->IsWindowVisible());
  auto* target = space->GetCurrentContents();
  EXPECT_EQ(true, content::EvalJs(target, R"JS(
    (async () => {
      const [report, attachment] = document.querySelector('input').files;
      const form = new FormData();
      form.append('report', report);
      form.append('attachment', attachment);
      const response = await fetch('/echo', {method: 'POST', body: form});
      const body = await response.text();
      return report.type === 'text/plain' && body.includes('filename="report.txt"') &&
          body.includes('Summary \u2713') && body.includes('filename="attachment.bin"') &&
          body.includes('Content-Type: application/x-test') &&
          Array.from(new Uint8Array(await attachment.arrayBuffer())).join() === '0,255,16';
    })()
  )JS"));
}

IN_PROC_BROWSER_TEST_F(DaoAgentSpaceBrowserTest, ScriptsDriveSpaces) {
  const GURL url = embedded_test_server()->GetURL("/title1.html");
  DaoBrowserToolResult result = Call(
      "run_browser_script",
      base::DictValue().Set(
          "code",
          base::StrCat({"const s = await dao.createSpace('Script task', '",
                        url.spec(),
                        "');\n"
                        "console.log('created', s.id);\n"
                        "const title = await s.eval('document.title');\n"
                        "return {id: s.id, title, sandboxed: "
                        "typeof chrome === 'undefined' || !chrome.send};"})));
  ASSERT_FALSE(result.error) << result.error->message;
  const base::DictValue& data = result.data.GetDict();
  ASSERT_TRUE(data.FindBool("success").value_or(false)) << data.DebugString();
  const base::DictValue* value = data.FindDict("result");
  ASSERT_TRUE(value);
  EXPECT_TRUE(value->FindBool("sandboxed").value_or(false));
  EXPECT_TRUE(Space(*value->FindString("id")));
  const base::ListValue* logs = data.FindList("logs");
  ASSERT_TRUE(logs && !logs->empty());
  EXPECT_TRUE(base::StartsWith((*logs)[0].GetString(), "created"));
}

// Scripts reach pages only through space tools: the sandbox page itself has
// no network, so it cannot use the user's cookies directly.
IN_PROC_BROWSER_TEST_F(DaoAgentSpaceBrowserTest, ScriptSandboxIsOffline) {
  const GURL url = embedded_test_server()->GetURL("/title1.html");
  DaoBrowserToolResult result =
      Call("run_browser_script",
           base::DictValue().Set("code", base::StrCat({"try {\n"
                                                       "  await fetch('",
                                                       url.spec(),
                                                       "');\n"
                                                       "  return 'online';\n"
                                                       "} catch (e) {\n"
                                                       "  return 'offline';\n"
                                                       "}"})));
  ASSERT_FALSE(result.error) << result.error->message;
  EXPECT_EQ("offline", *result.data.GetDict().FindString("result"));
}

IN_PROC_BROWSER_TEST_F(DaoAgentSpaceBrowserTest, ScriptSyntaxErrorsHaveLines) {
  DaoBrowserToolResult result =
      Call("run_browser_script",
           base::DictValue().Set("code", "const a = 1;\nconst = ;\nreturn a;"));
  ASSERT_TRUE(result.error);
  EXPECT_EQ(DaoToolErrorCode::kInvalidArgument, result.error->code);
  EXPECT_NE(std::string::npos, result.error->message.find("line 2"))
      << result.error->message;
}

IN_PROC_BROWSER_TEST_F(DaoAgentSpaceBrowserTest,
                       ScriptsReturnInterruptionToOriginalCallerOnHandBack) {
  const std::string space_id =
      CreateSpace(embedded_test_server()->GetURL("/title1.html"));
  ASSERT_TRUE(WaitForLoad(space_id));
  base::test::TestFuture<DaoBrowserToolResult> run;
  StartCall("run_browser_script",
            base::DictValue().Set("code", base::StrCat({
                "console.log('partial output');\n",
                "dao.saveFile('partial.txt', 'partial');\n",
                "await dao.space('", space_id,
                "').waitFor({role: 'button', name: 'Absent'}, {timeoutMs: 30000});\n",
                "return 'unreachable';"})),
            run.GetCallback());
  ASSERT_TRUE(base::test::RunUntil([&] {
    return std::ranges::any_of(Space(space_id)->events(), [](const auto& e) {
      return e.tool == "wait_for_element" && e.pending;
    });
  }));
  ASSERT_TRUE(service_->TakeOver(space_id));
  EXPECT_FALSE(run.IsReady());
  ASSERT_TRUE(service_->HandBack(space_id));
  auto result = run.Take();
  ASSERT_TRUE(result.ok);
  const auto& data = result.data.GetDict();
  ASSERT_TRUE(data.FindString("space_id"));
  EXPECT_EQ(space_id, *data.FindString("space_id"));
  EXPECT_EQ(true, data.FindBool("interrupted"));
  EXPECT_EQ(false, data.FindBool("success"));
  EXPECT_TRUE(data.FindDict("user_changes"));
  EXPECT_FALSE(data.contains("logs"));
  EXPECT_FALSE(data.contains("files"));
  EXPECT_FALSE(data.contains("result"));
}

}  // namespace
}  // namespace dao
