// Copyright 2026 Dao Browser Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "dao/browser/performance/dao_high_performance_tab_helper.h"

#include <optional>

#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/test/base/in_process_browser_test.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/render_process_host.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_contents_observer.h"
#include "content/public/test/browser_test.h"
#include "content/public/test/browser_test_utils.h"
#include "content/public/test/no_renderer_crashes_assertion.h"
#include "content/public/test/test_utils.h"
#include "dao/browser/performance/dao_high_performance_mode.h"
#include "net/dns/mock_host_resolver.h"
#include "net/test/embedded_test_server/embedded_test_server.h"
#include "url/gurl.h"

namespace dao {

class DaoHighPerformanceTabHelperTest : public InProcessBrowserTest,
                                        public content::WebContentsObserver {
 protected:
  void SetUpCommandLine(base::CommandLine* command_line) override {
    content::IsolateAllSitesForTesting(command_line);
  }

  void SetUpOnMainThread() override {
    host_resolver()->AddRule("*", "127.0.0.1");
    ASSERT_TRUE(embedded_test_server()->Start());
    Observe(browser()->tab_strip_model()->GetActiveWebContents());
    ASSERT_TRUE(content::NavigateToURL(
        web_contents(),
        embedded_test_server()->GetURL("a.test", "/title1.html")));
  }

  void AbortNavigationToOtherSite(bool expected_enabled) {
    enabled_before_abort_.reset();
    const GURL original_url = web_contents()->GetLastCommittedURL();
    content::NavigateToURLBlockUntilNavigationsComplete(
        web_contents(),
        embedded_test_server()->GetURL("b.test", "/title1.html"), 1,
        /*ignore_uncommitted_navigations=*/false);
    EXPECT_EQ(expected_enabled, enabled_before_abort_);
    EXPECT_EQ(original_url, web_contents()->GetLastCommittedURL());
  }

 private:
  void ReadyToCommitNavigation(content::NavigationHandle* handle) override {
    if (!handle->IsInPrimaryMainFrame() ||
        handle->GetURL().host() != "b.test") {
      return;
    }
    enabled_before_abort_ = DaoHighPerformanceMode::IsEnabled(web_contents());
    // Terminate only the destination renderer before it can acknowledge commit.
    auto* process = handle->GetRenderFrameHost()->GetProcess();
    ASSERT_NE(process, web_contents()->GetPrimaryMainFrame()->GetProcess());
    allow_renderer_crash_.emplace(process);
    ASSERT_TRUE(process->Shutdown(0));
  }

  std::optional<bool> enabled_before_abort_;
  std::optional<content::ScopedAllowRendererCrashes> allow_renderer_crash_;
};

IN_PROC_BROWSER_TEST_F(DaoHighPerformanceTabHelperTest,
                       AbortedCommitRestoresSiteState) {
  for (bool enabled : {false, true}) {
    SCOPED_TRACE(enabled);
    DaoHighPerformanceTabHelper::SetAlwaysEnabled(
        GetProfile(), GURL("https://a.test"), enabled);
    DaoHighPerformanceTabHelper::SetAlwaysEnabled(
        GetProfile(), GURL("https://b.test"), !enabled);
    ASSERT_EQ(enabled, DaoHighPerformanceMode::IsEnabled(web_contents()));

    AbortNavigationToOtherSite(!enabled);
    EXPECT_EQ(enabled, DaoHighPerformanceMode::IsEnabled(web_contents()));
  }
}

IN_PROC_BROWSER_TEST_F(DaoHighPerformanceTabHelperTest,
                       AbortedCommitPreservesManualTurnOff) {
  DaoHighPerformanceTabHelper::SetAlwaysEnabled(GetProfile(),
                                                GURL("https://a.test"), true);
  DaoHighPerformanceTabHelper::SetAlwaysEnabled(GetProfile(),
                                                GURL("https://b.test"), true);
  DaoHighPerformanceMode::SetEnabled(web_contents(), false);

  AbortNavigationToOtherSite(true);
  EXPECT_FALSE(DaoHighPerformanceMode::IsEnabled(web_contents()));
  EXPECT_TRUE(DaoHighPerformanceTabHelper::IsAlwaysEnabled(
      GetProfile(), GURL("https://a.test")));
}

}  // namespace dao
