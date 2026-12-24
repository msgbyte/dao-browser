// Copyright 2026 Dao Browser Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "dao/browser/automation/dao_page_tools.h"

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/run_loop.h"
#include "base/strings/strcat.h"
#include "base/strings/string_number_conversions.h"
#include "base/test/run_until.h"
#include "base/test/test_future.h"
#include "base/time/time.h"
#include "base/timer/elapsed_timer.h"
#include "base/timer/timer.h"
#include "base/types/expected.h"
#include "base/values.h"
#include "build/build_config.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/tab_list/tab_list_interface.h"
#include "chrome/browser/ui/browser_commands.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/browser_window/public/global_browser_collection.h"
#include "chrome/browser/ui/browser_tabstrip.h"
#include "chrome/browser/ui/browser_window.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/views/frame/browser_view.h"
#include "chrome/test/base/in_process_browser_test.h"
#include "chrome/test/base/ui_test_utils.h"
#include "components/tabs/public/tab_interface.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/test/browser_test.h"
#include "content/public/test/browser_test_utils.h"
#include "content/public/test/test_navigation_observer.h"
#include "dao/browser/agent/dao_agent_lock_tab_helper.h"
#include "dao/browser/automation/dao_agent_lease_manager.h"
#include "dao/browser/automation/dao_browser_automation_session.h"
#include "dao/browser/automation/dao_browser_tool_executor.h"
#include "dao/browser/automation/dao_browser_tool_types.h"
#include "dao/browser/automation/dao_devtools_client.h"
#include "dao/browser/strings/grit/dao_strings.h"
#include "dao/browser/ui/views/dao_agent_cursor_view.h"
#include "dao/browser/ui/views/dao_agent_sidebar_view.h"
#include "dao/browser/ui/webui/dao_agent_ui.h"
#include "net/dns/mock_host_resolver.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "ui/base/l10n/l10n_util.h"
#include "ui/base/page_transition_types.h"
#include "ui/views/controls/webview/webview.h"

namespace dao {
namespace {

template <typename T> T *FindDescendantViewOfClass(views::View *root) {
  if (!root) {
    return nullptr;
  }
  if (auto *view = views::AsViewClass<T>(root)) {
    return view;
  }
  for (views::View *child : root->children()) {
    if (auto *view = FindDescendantViewOfClass<T>(child)) {
      return view;
    }
  }
  return nullptr;
}

std::string CallAgentNativeField(content::WebContents *agent_contents,
                                 const std::string &method,
                                 const std::string &field,
                                 const std::string &params_json = "{}") {
  const std::string script = base::StrCat({
      R"JS(
    (async () => {
      const method = ')JS",
      method,
      R"JS(';
      const field = ')JS",
      field,
      R"JS(';
      const params = JSON.parse(')JS",
      params_json,
      R"JS(');
      const result = await new Promise(resolve => {
        const id = method + '_page_tools_browser_test_' +
            Math.random().toString(36).slice(2);
        const cr = window.cr || (window.cr = {});
        const previous = cr.webUIResponse;
        cr.webUIResponse = (callbackId, isSuccess, payload) => {
          if (callbackId !== id) {
            if (previous) {
              previous(callbackId, isSuccess, payload);
            }
            return;
          }
          cr.webUIResponse = previous;
          resolve({isSuccess, payload: payload || {}});
        };
        chrome.send(method, [id, params]);
      });
      const payload = result.payload || {};
      if (field === 'success') {
        return String(!!payload.success);
      }
      if (typeof payload[field] === 'boolean') {
        return String(payload[field]);
      }
      if (typeof payload[field] === 'number') {
        return String(payload[field]);
      }
      return String(payload[field] || payload.error || '');
    })()
  )JS"});
  return content::EvalJs(agent_contents, script).ExtractString();
}

class TestPageUiDelegate : public DaoPageTools::UiDelegate {
public:
  void MoveCursor(content::WebContents *target, double x, double y,
                  std::optional<gfx::RectF> target_bounds,
                  base::OnceCallback<void(bool)> callback) override {
    ++move_count_;
    last_position_ = gfx::PointF(x, y);
    last_target_bounds_ = target_bounds;
    if (respect_target_activation_ && !CanAnimateTarget(target)) {
      std::move(callback).Run(false);
      return;
    }
    ++animation_count_;
    if (hold_next_cursor_move_) {
      hold_next_cursor_move_ = false;
      pending_cursor_callback_ = std::move(callback);
      if (cursor_ready_) {
        std::move(cursor_ready_).Run();
      }
      return;
    }
    std::move(callback).Run(target != nullptr);
  }

  void PlayClickRipple(content::WebContents *target) override {
    if (target && (!respect_target_activation_ || CanAnimateTarget(target))) {
      ++ripple_count_;
    }
  }

  void CancelCursor(content::WebContents *target) override {
    if (target) {
      ++cancel_cursor_count_;
    }
    pending_cursor_callback_.Reset();
  }

  bool IsTargetLocked(content::WebContents *target) override {
    return DaoAgentLockTabHelper::IsLocked(target);
  }

  void LockTarget(content::WebContents *target) override {
    DaoAgentLockTabHelper::LockContents(target);
  }

  void UnlockTarget(content::WebContents *target) override {
    DaoAgentLockTabHelper::UnlockContents(target);
  }

  int move_count() const { return move_count_; }
  int animation_count() const { return animation_count_; }
  int ripple_count() const { return ripple_count_; }
  int cancel_cursor_count() const { return cancel_cursor_count_; }
  gfx::PointF last_position() const { return last_position_; }
  const std::optional<gfx::RectF> &last_target_bounds() const {
    return last_target_bounds_;
  }

  void RespectTargetActivation() { respect_target_activation_ = true; }

  void HoldNextCursorMove(base::OnceClosure ready) {
    hold_next_cursor_move_ = true;
    cursor_ready_ = std::move(ready);
  }

  void CompletePendingCursorMove(bool moved) {
    ASSERT_TRUE(pending_cursor_callback_);
    auto callback = std::move(pending_cursor_callback_);
    std::move(callback).Run(moved);
  }

private:
  bool CanAnimateTarget(content::WebContents *target) const {
    BrowserWindowInterface* browser =
        target ? GlobalBrowserCollection::GetInstance()
                 ->FindBrowserWithTab(target)
               : nullptr;
    BrowserView *browser_view =
        browser ? BrowserView::GetBrowserViewForBrowser(browser) : nullptr;
    return browser_view && browser_view->GetActiveWebContents() == target;
  }

  int move_count_ = 0;
  int animation_count_ = 0;
  int ripple_count_ = 0;
  int cancel_cursor_count_ = 0;
  gfx::PointF last_position_;
  std::optional<gfx::RectF> last_target_bounds_;
  bool respect_target_activation_ = false;
  bool hold_next_cursor_move_ = false;
  base::OnceClosure cursor_ready_;
  base::OnceCallback<void(bool)> pending_cursor_callback_;
};

class DaoMcpPageToolsBrowserTest : public InProcessBrowserTest {
protected:
  void SetUpOnMainThread() override {
    InProcessBrowserTest::SetUpOnMainThread();
    host_resolver()->AddRule("*", "127.0.0.1");
    ASSERT_TRUE(embedded_test_server()->Start());
    devtools_client_ = std::make_unique<DaoDevToolsClient>();
    executor_ = std::make_unique<DaoBrowserToolExecutor>(devtools_client_.get(),
                                                         &ui_delegate_);
  }

  void TearDownOnMainThread() override {
    executor_.reset();
    devtools_client_.reset();
    InProcessBrowserTest::TearDownOnMainThread();
  }

  GURL first_url() const {
    return embedded_test_server()->GetURL("/title2.html");
  }

  GURL second_url() const {
    return embedded_test_server()->GetURL("/title1.html");
  }

  std::unique_ptr<DaoBrowserAutomationSession> MakeSessionForActiveTab() {
    content::WebContents *target =
        browser()->tab_strip_model()->GetActiveWebContents();
    CHECK(target);
    return std::make_unique<DaoBrowserAutomationSession>(browser(), target);
  }

  DaoBrowserToolResult Execute(DaoBrowserAutomationSession *session,
                               std::string name,
                               base::DictValue arguments = base::DictValue(),
                               base::TimeDelta timeout = base::Seconds(5)) {
    DaoBrowserToolCall call;
    call.request_id =
        "page-browser-test-" + base::NumberToString(++request_id_);
    call.name = std::move(name);
    call.arguments = std::move(arguments);
    call.timeout = timeout;
    base::test::TestFuture<DaoBrowserToolResult> future;
    executor_->Execute(session, DaoToolClient::kMcp, std::move(call),
                       future.GetCallback());
    return future.Take();
  }

  content::WebContents *LoadAgentWebUi() {
    auto *sidebar =
        BrowserView::GetBrowserViewForBrowser(browser())->dao_agent_sidebar();
    CHECK(sidebar);
    auto *web_view = FindDescendantViewOfClass<views::WebView>(sidebar);
    CHECK(web_view);
    content::WebContents *agent_contents = web_view->GetWebContents();
    CHECK(agent_contents);

    const GURL agent_url("chrome://agent/");
    if (agent_contents->GetLastCommittedURL() != agent_url) {
      content::TestNavigationObserver observer(agent_contents);
      sidebar->Toggle();
      observer.Wait();
    } else if (!sidebar->is_expanded()) {
      sidebar->Toggle();
    }
    CHECK(content::WaitForLoadStop(agent_contents));
    CHECK(content::EvalJs(agent_contents, R"(
      (async () => {
        await customElements.whenDefined('dao-agent-app');
        return true;
      })()
    )")
              .ExtractBool());
    return agent_contents;
  }

  TestPageUiDelegate ui_delegate_;
  std::unique_ptr<DaoDevToolsClient> devtools_client_;
  std::unique_ptr<DaoBrowserToolExecutor> executor_;
  int request_id_ = 0;
};

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       RegistersExactlyTheEighteenSharedPageTools) {
  constexpr std::array<std::string_view, 18> kSharedPageTools = {
      "get_page_info",     "get_page_html",      "get_accessibility_tree",
      "query_elements",    "capture_screenshot", "click_element",
      "agent_click",       "click_by_ref",       "move_cursor",
      "highlight_element", "scroll_down",        "scroll_up",
      "scroll_to_element", "press_key_chord",    "type_text",
      "execute_script",    "fill_by_ref",        "wait_for_element",
  };

  for (std::string_view name : kSharedPageTools) {
    EXPECT_TRUE(DaoPageTools::Handles(name)) << name;
  }
  EXPECT_FALSE(DaoPageTools::Handles("resolve_element_context"));
  EXPECT_FALSE(DaoPageTools::Handles("list_tabs"));
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       UploadRejectsBadSourcesAndStaleOrInvalidInputs) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();
  auto* target = session->ResolveTarget().value();
  ASSERT_TRUE(content::ExecJs(target, R"(
    document.body.innerHTML = '<input id=upload type=file accept="image/png" hidden>';
  )"));
  auto query = Execute(session.get(), "query_elements",
                       base::DictValue().Set("role", "file"));
  ASSERT_TRUE(query.ok);
  const auto& data = query.data.GetDict();
  const auto* matches = data.FindList("matches");
  ASSERT_TRUE(matches && matches->size() == 1);
  const auto& input = (*matches)[0].GetDict();
  EXPECT_EQ(false, input.FindBool("visible"));
  EXPECT_EQ(false, input.FindBool("multiple"));
  EXPECT_EQ("image/png", *input.FindString("accept"));
  auto refs = base::DictValue()
                  .Set("document_id", *data.FindString("document_id"))
                  .Set("snapshot_id", *data.FindString("snapshot_id"))
                  .Set("ref_id", *input.FindString("ref_id"));
  auto file = base::DictValue().Set("name", "a.png").Set("base64", "AAE=");
  auto valid =
      refs.Clone().Set("files", base::ListValue().Append(file.Clone()));
  auto reject = [&](base::DictValue args) {
    auto result = Execute(session.get(), "upload_files", std::move(args));
    ASSERT_TRUE(result.error);
    EXPECT_EQ(DaoToolErrorCode::kInvalidArgument, result.error->code);
    EXPECT_EQ(0, content::EvalJs(target, "upload.files.length"));
  };
  reject(refs.Clone());
  reject(refs.Clone().Set("files", base::ListValue()));
  reject(refs.Clone().Set("paths", base::ListValue().Append("../a.png")));
  reject(valid.Clone().Set("paths", base::ListValue().Append("/tmp/a.png")));
  reject(valid.Clone().Set("document_id", "other"));
  reject(valid.Clone().Set("files", base::ListValue().Append(file.Clone().Set(
                                        "text", "ambiguous"))));
  reject(valid.Clone().Set(
      "files", base::ListValue().Append(file.Clone().Set("name", "../a.png"))));
  reject(valid.Clone().Set(
      "files", base::ListValue().Append(file.Clone().Set("base64", "%%%"))));
  reject(valid.Clone().Set(
      "files", base::ListValue().Append(
                   base::DictValue()
                       .Set("name", "large")
                       .Set("text", std::string(4 * 1024 * 1024 + 1, 'x')))));
  reject(valid.Clone().Set(
      "files", base::ListValue().Append(file.Clone()).Append(file.Clone())));
  ASSERT_TRUE(content::ExecJs(target, "upload.disabled = true"));
  reject(valid.Clone());
  ASSERT_TRUE(content::ExecJs(
      target, "upload.disabled = false; upload.webkitdirectory = true"));
  reject(valid.Clone());
  ASSERT_TRUE(content::ExecJs(target, "upload.webkitdirectory = false"));
  ASSERT_TRUE(content::ExecJs(target, R"(
    const group = document.body.appendChild(document.createElement('fieldset'));
    group.disabled = true;
    group.appendChild(upload);
  )"));
  reject(valid.Clone());
  ASSERT_TRUE(content::ExecJs(
      target, "upload.parentElement.disabled = false; upload.multiple = true"));
  base::ListValue files;
  for (int i = 0; i < 20; ++i) {
    files.Append(file.Clone());
  }
  reject(refs.Clone().Set("files", files.Clone().Append(file.Clone())));
  auto result = Execute(session.get(), "upload_files",
                        refs.Clone().Set("files", std::move(files)));
  ASSERT_TRUE(result.ok);
  EXPECT_EQ(20, content::EvalJs(target, "upload.files.length"));
  ASSERT_TRUE(content::ExecJs(target, "upload.value = ''"));
  ASSERT_TRUE(Execute(session.get(), "query_elements").ok);
  reject(valid.Clone());
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       UploadDeliversTheEntireInlineBudget) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();
  auto* target = session->ResolveTarget().value();
  ASSERT_TRUE(content::ExecJs(target, R"(
    document.body.innerHTML = '<input id=upload type=file>';
    window.selection = [];
    for (const name of ['input', 'change']) {
      document.addEventListener(name, e => selection.push(name + ':' + e.target.files.length));
    }
  )"));
  auto query = Execute(session.get(), "query_elements",
                       base::DictValue().Set("role", "file"));
  ASSERT_TRUE(query.ok);
  const auto& data = query.data.GetDict();
  const auto* matches = data.FindList("matches");
  ASSERT_TRUE(matches && matches->size() == 1);
  constexpr int kBytes = 4 * 1024 * 1024;
  auto file = base::DictValue()
                  .Set("name", "report.txt")
                  .Set("text", std::string(kBytes - 3, 'x') + "end");
  auto upload =
      Execute(session.get(), "upload_files",
              base::DictValue()
                  .Set("document_id", *data.FindString("document_id"))
                  .Set("snapshot_id", *data.FindString("snapshot_id"))
                  .Set("ref_id", *(*matches)[0].GetDict().FindString("ref_id"))
                  .Set("files", base::ListValue().Append(std::move(file))));
  ASSERT_TRUE(upload.ok) << upload.error->message;
  EXPECT_EQ("input:1,change:1", content::EvalJs(target, "selection.join(',')"));
  EXPECT_EQ(kBytes, content::EvalJs(target, "upload.files[0].size"));
  EXPECT_EQ("end", content::EvalJs(target, "upload.files[0].slice(-3).text()"));
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       QueryElementsSupportsGuardedClick) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();
  content::WebContents* target = session->ResolveTarget().value();
  ASSERT_TRUE(content::ExecJs(target, R"(
    window.__dao_guarded_clicks = 0;
    document.body.innerHTML =
        '<section aria-label="Story panel"><button>Old</button></section>' +
        '<section aria-label="Story panel"><button id="live">Open door</button></section>';
    document.getElementById('live').onclick = () => ++window.__dao_guarded_clicks;
  )"));

  DaoBrowserToolResult query = Execute(
      session.get(), "query_elements",
      base::DictValue()
          .Set("scope", base::DictValue()
                            .Set("selector", "[aria-label=\"Story panel\"]")
                            .Set("nth", "last"))
          .Set("role", "button")
          .Set("text", "Open door")
          .Set("text_match", "exact")
          .Set("visible", true)
          .Set("enabled", true)
          .Set("max_results", 3)
          .Set("require_count", 1));

  ASSERT_TRUE(query.ok) << query.error->message;
  const base::DictValue& data = query.data.GetDict();
  const base::ListValue* matches = data.FindList("matches");
  ASSERT_NE(nullptr, matches);
  ASSERT_EQ(1u, matches->size());
  const base::DictValue& match = (*matches)[0].GetDict();
  base::DictValue click_arguments;
  click_arguments.Set("ref_id", *match.FindString("ref_id"));
  click_arguments.Set("document_id", *data.FindString("document_id"));
  click_arguments.Set("snapshot_id", *data.FindString("snapshot_id"));
  click_arguments.Set(
      "preconditions",
      base::DictValue()
          .Set("url", first_url().spec())
          .Set("visible", true)
          .Set("enabled", true)
          .Set("text", "Open door")
          .Set("role", "button")
          .Set("ancestor_ref", *data.FindString("scope_ref_id")));

  ui_delegate_.RespectTargetActivation();
  DaoBrowserToolResult clicked =
      Execute(session.get(), "click_by_ref", click_arguments.Clone());
  ASSERT_TRUE(clicked.ok) << clicked.error->message;
  EXPECT_EQ(1, ui_delegate_.animation_count());
  EXPECT_EQ(1, ui_delegate_.ripple_count());
  EXPECT_EQ(
      1, content::EvalJs(target, "window.__dao_guarded_clicks").ExtractInt());
  const std::optional<gfx::RectF>& bounds = ui_delegate_.last_target_bounds();
  ASSERT_TRUE(bounds.has_value());
  EXPECT_TRUE(
      content::EvalJs(
          target,
          content::JsReplace(
              "(() => {"
              "  const r = document.getElementById('live')"
              "      .getBoundingClientRect();"
              "  return Math.abs(r.left - $1) < 0.5 &&"
              "      Math.abs(r.top - $2) < 0.5 &&"
              "      Math.abs(r.width - $3) < 0.5 &&"
              "      Math.abs(r.height - $4) < 0.5;"
              "})()",
              static_cast<double>(bounds->x()),
              static_cast<double>(bounds->y()),
              static_cast<double>(bounds->width()),
              static_cast<double>(bounds->height())))
          .ExtractBool());

  ASSERT_TRUE(content::ExecJs(
      target, "document.getElementById('live').textContent = 'Changed';"));
  DaoBrowserToolResult guarded =
      Execute(session.get(), "click_by_ref", click_arguments.Clone());
  ASSERT_FALSE(guarded.ok);
  EXPECT_EQ(DaoToolErrorCode::kInvalidArgument, guarded.error->code);
  EXPECT_EQ(1, ui_delegate_.move_count());
  EXPECT_EQ(1, ui_delegate_.ripple_count());
  EXPECT_EQ(
      1, content::EvalJs(target, "window.__dao_guarded_clicks").ExtractInt());

  ASSERT_TRUE(content::ExecJs(
      target, "document.getElementById('live').textContent = 'Open door';"));
  chrome::AddTabAt(browser(), second_url(), 1, true);
  content::WebContents* foreground =
      browser()->tab_strip_model()->GetActiveWebContents();
  ASSERT_TRUE(content::WaitForLoadStop(foreground));
  DaoBrowserToolResult background =
      Execute(session.get(), "click_by_ref", std::move(click_arguments));
  ASSERT_TRUE(background.ok) << background.error->message;
  EXPECT_EQ(2, ui_delegate_.move_count());
  EXPECT_EQ(1, ui_delegate_.animation_count());
  EXPECT_EQ(1, ui_delegate_.ripple_count());
  EXPECT_EQ(
      2, content::EvalJs(target, "window.__dao_guarded_clicks").ExtractInt());
  EXPECT_EQ(foreground, browser()->tab_strip_model()->GetActiveWebContents());
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       GuardedClickRevalidatesAfterCursorMove) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();
  content::WebContents* target = session->ResolveTarget().value();
  ASSERT_TRUE(content::ExecJs(target, R"(
    window.clicks = 0;
    document.body.innerHTML = '<button id="live">Continue</button>';
    document.getElementById('live').onclick = () => ++window.clicks;
  )"));
  auto query = Execute(
      session.get(), "query_elements",
      base::DictValue().Set("role", "button").Set("require_count", 1));
  ASSERT_TRUE(query.ok) << query.error->message;
  const auto& data = query.data.GetDict();
  DaoBrowserToolCall call;
  call.request_id = "guarded-animated-click";
  call.name = "click_by_ref";
  call.arguments = base::DictValue()
      .Set("ref_id",
           *(*data.FindList("matches"))[0].GetDict().FindString("ref_id"))
      .Set("document_id", *data.FindString("document_id"))
      .Set("snapshot_id", *data.FindString("snapshot_id"))
      .Set("preconditions", base::DictValue().Set("text", "Continue"));
  call.timeout = base::Seconds(5);
  ui_delegate_.HoldNextCursorMove(base::DoNothing());
  base::test::TestFuture<DaoBrowserToolResult> future;
  executor_->Execute(session.get(), DaoToolClient::kMcp, std::move(call),
                     future.GetCallback());
  ASSERT_TRUE(base::test::RunUntil([&] {
    return ui_delegate_.animation_count() == 1 || future.IsReady();
  }));
  ASSERT_FALSE(future.IsReady());
  EXPECT_EQ(0, content::EvalJs(target, "window.clicks").ExtractInt());
  EXPECT_EQ(0, ui_delegate_.ripple_count());
  ASSERT_TRUE(content::ExecJs(
      target, "document.getElementById('live').textContent = 'Delete';"));
  ui_delegate_.CompletePendingCursorMove(true);
  DaoBrowserToolResult result = future.Take();

  ASSERT_FALSE(result.ok);
  ASSERT_TRUE(result.error.has_value());
  EXPECT_EQ(DaoToolErrorCode::kInvalidArgument, result.error->code);
  EXPECT_EQ(0, content::EvalJs(target, "window.clicks").ExtractInt());
  EXPECT_EQ(0, ui_delegate_.ripple_count());
  EXPECT_EQ(1, ui_delegate_.cancel_cursor_count());
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       FillByRefReplacesTextAndRejectsChangedTargets) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();
  content::WebContents* target = session->ResolveTarget().value();
  ASSERT_TRUE(content::ExecJs(target, R"(
    document.body.innerHTML = '<input id="field" value="old"><input id="other">';
    window.inputs = [];
    document.getElementById('field').addEventListener('input', e => {
      window.inputs.push({value: e.target.value, trusted: e.isTrusted});
    });
  )"));
  auto query =
      Execute(session.get(), "query_elements",
              base::DictValue()
                  .Set("scope", base::DictValue().Set("selector", "#field"))
                  .Set("role", "textbox")
                  .Set("require_count", 1));
  ASSERT_TRUE(query.ok) << query.error->message;
  const auto& data = query.data.GetDict();
  base::DictValue args;
  args.Set("ref_id",
           *(*data.FindList("matches"))[0].GetDict().FindString("ref_id"));
  args.Set("document_id", *data.FindString("document_id"));
  args.Set("snapshot_id", *data.FindString("snapshot_id"));
  args.Set("text", "new text");
  args.Set("preconditions", base::DictValue().Set("role", "textbox"));
  auto filled = Execute(session.get(), "fill_by_ref", args.Clone());
  ASSERT_TRUE(filled.ok) << filled.error->message;
  EXPECT_TRUE(content::EvalJs(target, R"(
    document.getElementById('field').value === 'new text' &&
    window.inputs.length === 1 && window.inputs[0].trusted
  )")
                  .ExtractBool());
  args.Set("text", "");
  EXPECT_TRUE(Execute(session.get(), "fill_by_ref", args.Clone()).ok);
  EXPECT_EQ("",
            content::EvalJs(target, "document.getElementById('field').value"));

  ASSERT_TRUE(content::ExecJs(
      target, "document.getElementById('field').readOnly = true;"));
  args.Set("text", "blocked");
  EXPECT_FALSE(Execute(session.get(), "fill_by_ref", args.Clone()).ok);
  ASSERT_TRUE(content::ExecJs(target, R"(
    const field = document.getElementById('field');
    field.readOnly = false;
    document.getElementById('other').focus();
    field.onfocus = () => document.getElementById('other').focus();
  )"));
  EXPECT_FALSE(Execute(session.get(), "fill_by_ref", args.Clone()).ok);
  EXPECT_EQ("",
            content::EvalJs(target, "document.getElementById('other').value"));
  ASSERT_TRUE(content::ExecJs(target, R"(
    document.getElementById('field').onfocus = e => e.target.setAttribute('role', 'button');
  )"));
  EXPECT_FALSE(Execute(session.get(), "fill_by_ref", args.Clone()).ok);
  EXPECT_EQ("",
            content::EvalJs(target, "document.getElementById('field').value"));
  ASSERT_TRUE(Execute(session.get(), "get_accessibility_tree").ok);
  EXPECT_FALSE(Execute(session.get(), "fill_by_ref", std::move(args)).ok);
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       FillMovesCursorBeforeEditingAndRevalidates) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();
  content::WebContents* target = session->ResolveTarget().value();
  ASSERT_TRUE(content::ExecJs(target, R"(
    document.body.innerHTML = '<input id="field" value="original" '
      + 'style="position:fixed;left:80px;top:100px;width:200px;height:40px;'
      + 'box-sizing:border-box">';
  )"));
  auto query = Execute(session.get(), "query_elements",
                       base::DictValue().Set("role", "textbox"));
  ASSERT_TRUE(query.ok) << query.error->message;
  const auto& data = query.data.GetDict();
  base::DictValue args = base::DictValue()
      .Set("ref_id",
           *(*data.FindList("matches"))[0].GetDict().FindString("ref_id"))
      .Set("document_id", *data.FindString("document_id"))
      .Set("snapshot_id", *data.FindString("snapshot_id"))
      .Set("text", "replacement");
  for (bool moved : {false, true}) {
    ASSERT_TRUE(content::ExecJs(target, "field.readOnly = false;"));
    const int previous_moves = ui_delegate_.move_count();
    DaoBrowserToolCall call;
    call.request_id = "fill-cursor-revalidation";
    call.name = "fill_by_ref";
    call.arguments = args.Clone();
    call.timeout = base::Seconds(5);
    ui_delegate_.HoldNextCursorMove(base::DoNothing());
    base::test::TestFuture<DaoBrowserToolResult> future;
    executor_->Execute(session.get(), DaoToolClient::kMcp, std::move(call),
                       future.GetCallback());
    ASSERT_TRUE(base::test::RunUntil([&] {
      return ui_delegate_.move_count() == previous_moves + 1 || future.IsReady();
    }));
    ASSERT_FALSE(future.IsReady());
    EXPECT_EQ(gfx::PointF(180, 120), ui_delegate_.last_position());
    EXPECT_FALSE(ui_delegate_.last_target_bounds());
    EXPECT_EQ("original", content::EvalJs(target, "field.value"));
    ASSERT_TRUE(content::ExecJs(target, "field.readOnly = true;"));
    ui_delegate_.CompletePendingCursorMove(moved);
    EXPECT_FALSE(future.Take().ok);
    EXPECT_EQ("original", content::EvalJs(target, "field.value"));
    EXPECT_EQ(moved ? 1 : 0, ui_delegate_.cancel_cursor_count());
    EXPECT_EQ(0, ui_delegate_.ripple_count());
  }

  ASSERT_TRUE(content::ExecJs(target, "field.readOnly = false;"));
  EXPECT_TRUE(Execute(session.get(), "fill_by_ref", args.Clone()).ok);
  EXPECT_EQ("replacement", content::EvalJs(target, "field.value"));
  EXPECT_EQ(3, ui_delegate_.move_count());
  EXPECT_EQ(0, ui_delegate_.ripple_count());

  ui_delegate_.RespectTargetActivation();
  chrome::AddTabAt(browser(), second_url(), 1, true);
  content::WebContents* foreground =
      browser()->tab_strip_model()->GetActiveWebContents();
  ASSERT_TRUE(content::WaitForLoadStop(foreground));
  args.Set("text", "background");
  EXPECT_TRUE(Execute(session.get(), "fill_by_ref", std::move(args)).ok);
  EXPECT_EQ("background", content::EvalJs(target, "field.value"));
  EXPECT_EQ(3, ui_delegate_.animation_count());
  EXPECT_EQ(foreground, browser()->tab_strip_model()->GetActiveWebContents());
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       InputDispatchDoesNotWaitForCursorAnimation) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();
  content::WebContents* target = session->ResolveTarget().value();
  ASSERT_TRUE(content::ExecJs(target, R"(
    document.body.innerHTML = '<input id="field" style="position:fixed;'
      + 'left:80px;top:100px;width:200px;height:40px;box-sizing:border-box">';
    field.focus();
  )"));
  for (const std::string name : {"type_text", "press_key_chord"}) {
    SCOPED_TRACE(name);
    ui_delegate_.HoldNextCursorMove(base::DoNothing());
    base::DictValue args = name == "type_text"
                              ? base::DictValue().Set("text", "Dao")
                              : base::DictValue().Set("keys", "x");
    DaoBrowserToolCall call;
    call.request_id = "input-cursor-" + name;
    call.name = name;
    call.arguments = std::move(args);
    call.timeout = base::Seconds(5);
    base::test::TestFuture<DaoBrowserToolResult> future;
    executor_->Execute(session.get(), DaoToolClient::kMcp, std::move(call),
                       future.GetCallback());
    ASSERT_TRUE(base::test::RunUntil([&] {
      return content::EvalJs(target, "field.value").ExtractString() ==
             (name == "type_text" ? "Dao" : "Daox");
    }));
    EXPECT_FALSE(future.IsReady());
    EXPECT_EQ(gfx::PointF(180, 120), ui_delegate_.last_position());
    EXPECT_EQ(name == "type_text" ? "Dao" : "Daox",
              content::EvalJs(target, "field.value"));
    ui_delegate_.CompletePendingCursorMove(true);
    auto result = future.Take();
    ASSERT_TRUE(result.ok) << result.error->message;
  }
  EXPECT_EQ(2, ui_delegate_.move_count());
  EXPECT_EQ(0, ui_delegate_.ripple_count());
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       InputCursorClipsToScrollContainer) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();
  content::WebContents* target = session->ResolveTarget().value();
  ASSERT_TRUE(content::ExecJs(target, R"(
    document.body.innerHTML = '<div style="position:fixed;left:40px;top:40px;'
      + 'width:320px;height:160px;overflow:hidden"><textarea id="field" '
      + 'style="display:block;margin:0;width:300px;height:1200px;'
      + 'box-sizing:border-box">original</textarea></div>';
  )"));
  auto query = Execute(session.get(), "query_elements",
                       base::DictValue().Set("role", "textbox"));
  ASSERT_TRUE(query.ok) << query.error->message;
  const auto& data = query.data.GetDict();
  auto result = Execute(session.get(), "fill_by_ref", base::DictValue()
      .Set("ref_id",
           *(*data.FindList("matches"))[0].GetDict().FindString("ref_id"))
      .Set("document_id", *data.FindString("document_id"))
      .Set("snapshot_id", *data.FindString("snapshot_id"))
      .Set("text", "replacement"));
  ASSERT_TRUE(result.ok) << result.error->message;
  EXPECT_EQ(gfx::PointF(190, 120), ui_delegate_.last_position());
  EXPECT_EQ("replacement", content::EvalJs(target, "field.value"));
  EXPECT_TRUE(content::EvalJs(target,
      "document.elementFromPoint(190, 120) === field").ExtractBool());
  EXPECT_TRUE(Execute(session.get(), "type_text",
                      base::DictValue().Set("text", "!")).ok);
  EXPECT_EQ(gfx::PointF(190, 120), ui_delegate_.last_position());
  EXPECT_EQ("replacement!", content::EvalJs(target, "field.value"));
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       InputCursorUsesLayoutClippingAncestors) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();
  content::WebContents* target = session->ResolveTarget().value();
  for (const std::string position : {"fixed", "absolute"}) {
    SCOPED_TRACE(position);
    ASSERT_TRUE(content::ExecJs(target, content::JsReplace(R"(
      document.body.innerHTML = '<div style="overflow:hidden;width:1px;height:1px">'
        + '<input id="field" style="left:80px;top:100px;width:200px;height:40px;'
        + 'box-sizing:border-box"></div>';
      field.style.position = $1;
      field.focus();
    )", position)));
    EXPECT_TRUE(Execute(session.get(), "type_text",
                        base::DictValue().Set("text", "Dao")).ok);
    EXPECT_EQ(gfx::PointF(180, 120), ui_delegate_.last_position());
    EXPECT_EQ("Dao", content::EvalJs(target, "field.value"));
    EXPECT_TRUE(content::EvalJs(target,
        "document.elementFromPoint(180, 120) === field").ExtractBool());
  }
  ASSERT_TRUE(content::ExecJs(target, R"(
    document.body.innerHTML = '<div id="host"><textarea id="field" '
      + 'style="display:block;width:300px;height:1200px;box-sizing:border-box">'
      + '</textarea></div>';
    host.attachShadow({mode:'open'}).innerHTML = '<div style="position:fixed;'
      + 'left:40px;top:40px;width:320px;height:160px;overflow:hidden">'
      + '<slot></slot></div>';
    field.focus();
  )"));
  EXPECT_TRUE(Execute(session.get(), "type_text",
                      base::DictValue().Set("text", "slotted")).ok);
  EXPECT_EQ(gfx::PointF(190, 120), ui_delegate_.last_position());
  EXPECT_EQ("slotted", content::EvalJs(target, "field.value"));
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       InputCursorFollowsSameOriginAndCrossOriginFrames) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();
  content::WebContents* target = session->ResolveTarget().value();
  for (bool cross_origin : {false, true}) {
    SCOPED_TRACE(cross_origin);
    ASSERT_TRUE(content::ExecJs(target, R"(
      document.body.innerHTML = '<iframe id="embedded" style="position:fixed;'
        + 'left:40px;top:40px;width:600px;height:400px;border:4px solid;padding:8px 12px;'
        + 'transform:scale(.75);transform-origin:0 0"></iframe>';
    )"));
    ASSERT_TRUE(content::NavigateIframeToURL(
        target, "embedded", cross_origin ? embedded_test_server()->GetURL(
            "b.test", "/title1.html") : first_url()));
    content::RenderFrameHost* child =
        content::ChildFrameAt(target->GetPrimaryMainFrame(), 0);
    ASSERT_TRUE(child);
    ASSERT_TRUE(content::ExecJs(child, R"(
      document.body.innerHTML = '<input id="field" style="position:absolute;'
        + 'left:20px;top:20px;width:100px;height:30px;box-sizing:border-box">';
      field.focus();
    )"));
    ASSERT_TRUE(base::test::RunUntil(
        [&] { return target->GetFocusedFrame() == child; }));
    auto result = Execute(session.get(), "type_text",
                          base::DictValue().Set("text", "Dao"));
    ASSERT_TRUE(result.ok) << result.error->message;
    EXPECT_EQ(gfx::PointF(104.5f, 75.25f), ui_delegate_.last_position());
    EXPECT_EQ("Dao", content::EvalJs(child, "field.value"));
    EXPECT_TRUE(Execute(session.get(), "press_key_chord",
                        base::DictValue().Set("keys", "x")).ok);
    EXPECT_EQ(gfx::PointF(104.5f, 75.25f), ui_delegate_.last_position());
    EXPECT_EQ("Daox", content::EvalJs(child, "field.value"));
    ASSERT_TRUE(content::ExecJs(child, content::JsReplace(R"(
      (async () => {
        document.body.innerHTML = '';
        const frame = document.createElement('iframe');
        frame.style = 'position:absolute;left:30px;top:25px;width:300px;'
          + 'height:200px;border:2px solid;padding:4px 8px';
        const loaded = new Promise(resolve => frame.onload = resolve);
        frame.src = $1;
        document.body.append(frame);
        await loaded;
      })()
    )", embedded_test_server()->GetURL("a.test", "/title2.html"))));
    content::RenderFrameHost* nested = content::ChildFrameAt(child, 0);
    ASSERT_TRUE(nested);
    ASSERT_TRUE(content::ExecJs(nested, R"(
      document.body.innerHTML = '<input id="field" style="position:absolute;'
        + 'left:20px;top:20px;width:100px;height:30px;box-sizing:border-box">';
      field.focus();
    )"));
    ASSERT_TRUE(base::test::RunUntil(
        [&] { return target->GetFocusedFrame() == nested; }));
    EXPECT_TRUE(Execute(session.get(), "type_text",
                        base::DictValue().Set("text", "nested")).ok);
    EXPECT_EQ(gfx::PointF(134.5f, 98.5f), ui_delegate_.last_position());
    EXPECT_EQ("nested", content::EvalJs(nested, "field.value"));
  }
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       AgentBackgroundFeedbackPreservesForegroundCursor) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  content::WebContents* target =
      browser()->tab_strip_model()->GetActiveWebContents();
  chrome::AddTabAt(browser(), second_url(), 1, true);
  ASSERT_TRUE(content::WaitForLoadStop(
      browser()->tab_strip_model()->GetActiveWebContents()));
  DaoAgentCursorView* cursor =
      BrowserView::GetBrowserViewForBrowser(browser())->dao_agent_cursor();
  ASSERT_TRUE(cursor);
  cursor->ShowAtCenter();
  const gfx::PointF position = cursor->cursor_position_for_testing();
  DaoAgentUIHandler handler;
  base::test::TestFuture<bool> moved;
  handler.MoveCursor(target, 100, 100, std::nullopt, moved.GetCallback());
  EXPECT_FALSE(moved.Get());
  EXPECT_TRUE(cursor->is_visible());
  EXPECT_EQ(position, cursor->cursor_position_for_testing());
  handler.PlayClickRipple(target);
  EXPECT_TRUE(cursor->is_visible());
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       CompletedActionKeepsResultDuringCursorFeedback) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();
  content::WebContents* target = session->ResolveTarget().value();
  ASSERT_TRUE(content::ExecJs(target, R"(
    document.body.innerHTML = '<button id="button">Continue</button>';
    window.clicks = 0;
    button.onclick = () => ++window.clicks;
  )"));
  ui_delegate_.HoldNextCursorMove(base::DoNothing());
  DaoBrowserToolCall call;
  call.request_id = "completed-action-cursor";
  call.name = "click_element";
  call.arguments = base::DictValue().Set("selector", "#button");
  call.timeout = base::Seconds(5);
  base::test::TestFuture<DaoBrowserToolResult> future;
  executor_->Execute(session.get(), DaoToolClient::kMcp, std::move(call),
                     future.GetCallback());
  ASSERT_TRUE(base::test::RunUntil([&] {
    return content::EvalJs(target, "window.clicks").ExtractInt() == 1 &&
           devtools_client_->pending_command_count_for_testing() == 0;
  }));
  EXPECT_FALSE(future.IsReady());
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), second_url()));
  ui_delegate_.CompletePendingCursorMove(false);
  auto result = future.Take();
  ASSERT_TRUE(result.ok) << result.error->message;
  EXPECT_EQ(0u, executor_->page_cursor_count_for_testing());
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       CancelInputDuringCursorFeedbackCompletesOnce) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();
  content::WebContents* target = session->ResolveTarget().value();
  ASSERT_TRUE(content::ExecJs(target, R"(
    document.body.innerHTML = '<input id="field">';
    field.focus();
  )"));
  ui_delegate_.HoldNextCursorMove(base::DoNothing());
  DaoBrowserToolCall call;
  call.request_id = "cancel-input-cursor";
  call.name = "type_text";
  call.arguments = base::DictValue().Set("text", "Dao");
  call.timeout = base::Seconds(5);
  base::test::TestFuture<DaoBrowserToolResult> future;
  executor_->Execute(session.get(), DaoToolClient::kMcp, std::move(call),
                     future.GetCallback());
  ASSERT_TRUE(base::test::RunUntil([&] {
    return content::EvalJs(target, "field.value").ExtractString() == "Dao" &&
           devtools_client_->pending_command_count_for_testing() == 0;
  }));
  EXPECT_FALSE(future.IsReady());
  executor_->Cancel("cancel-input-cursor");
  auto result = future.Take();
  ASSERT_FALSE(result.ok);
  ASSERT_TRUE(result.error);
  EXPECT_EQ(DaoToolErrorCode::kToolCancelled, result.error->code);
  executor_->Cancel("cancel-input-cursor");
  EXPECT_EQ(1, ui_delegate_.cancel_cursor_count());
  EXPECT_EQ(0u, executor_->page_cursor_count_for_testing());
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       PageActionsShowCursorAtTheirTargets) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();
  content::WebContents* target = session->ResolveTarget().value();
  ASSERT_TRUE(content::ExecJs(target, R"(
    document.body.innerHTML = '<button id="button" style="position:absolute;'
      + 'left:80px;top:1800px;width:200px;height:40px">Continue</button>';
    document.body.style.height = '3000px';
    window.clicks = 0;
    button.onclick = () => ++window.clicks;
  )"));
  EXPECT_TRUE(Execute(session.get(), "scroll_down",
                      base::DictValue().Set("amount", 100)).ok);
  EXPECT_EQ(1, ui_delegate_.move_count());
  EXPECT_TRUE(Execute(session.get(), "scroll_up",
                      base::DictValue().Set("amount", 100)).ok);
  EXPECT_EQ(2, ui_delegate_.move_count());
  EXPECT_TRUE(Execute(session.get(), "scroll_to_element",
                      base::DictValue().Set("selector", "#button")).ok);
  EXPECT_EQ(3, ui_delegate_.move_count());
  const double center_y = content::EvalJs(target, R"(
    button.getBoundingClientRect().top + 20
  )").ExtractDouble();
  EXPECT_EQ(gfx::PointF(180, center_y), ui_delegate_.last_position());
  EXPECT_TRUE(Execute(session.get(), "click_element",
                      base::DictValue().Set("selector", "#button")).ok);
  EXPECT_EQ(4, ui_delegate_.move_count());
  EXPECT_EQ(1, content::EvalJs(target, "window.clicks"));
  EXPECT_TRUE(Execute(session.get(), "highlight_element",
                      base::DictValue().Set("selector", "#button")).ok);
  EXPECT_EQ(5, ui_delegate_.move_count());
  EXPECT_EQ(gfx::PointF(180, center_y), ui_delegate_.last_position());
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       FillByRefHonorsBeforeInputCancellation) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();
  content::WebContents* target = session->ResolveTarget().value();
  ASSERT_TRUE(content::ExecJs(target, R"(
    document.body.innerHTML = '<input id="field" value="old">';
    window.beforeInputs = [];
    window.inputs = [];
    const field = document.getElementById('field');
    field.onbeforeinput = e => {
      window.beforeInputs.push({
        cancelable: e.cancelable, inputType: e.inputType, data: e.data
      });
      e.preventDefault();
    };
    field.oninput = e => window.inputs.push(e.isTrusted);
  )"));
  auto query =
      Execute(session.get(), "query_elements",
              base::DictValue()
                  .Set("scope", base::DictValue().Set("selector", "#field"))
                  .Set("role", "textbox")
                  .Set("require_count", 1));
  ASSERT_TRUE(query.ok) << query.error->message;
  const auto& data = query.data.GetDict();
  base::DictValue args;
  args.Set("ref_id",
           *(*data.FindList("matches"))[0].GetDict().FindString("ref_id"));
  args.Set("document_id", *data.FindString("document_id"));
  args.Set("snapshot_id", *data.FindString("snapshot_id"));

  for (const char* text : {"replacement", ""}) {
    SCOPED_TRACE(text);
    args.Set("text", text);
    EXPECT_FALSE(Execute(session.get(), "fill_by_ref", args.Clone()).ok);
    EXPECT_EQ("old", content::EvalJs(target,
                                     "document.getElementById('field').value"));
    EXPECT_EQ(0, content::EvalJs(target, "window.inputs.length"));
  }
  // The cancelable beforeinput hook is synthetic; editor input stays trusted.
  EXPECT_TRUE(content::EvalJs(target, R"(
    window.beforeInputs.length === 2 &&
    window.beforeInputs.every(e => e.cancelable) &&
    window.beforeInputs[0].inputType === 'insertText' &&
    window.beforeInputs[0].data === 'replacement' &&
    window.beforeInputs[1].inputType === 'deleteContentBackward' &&
    window.beforeInputs[1].data === null
  )")
                  .ExtractBool());

  ASSERT_TRUE(content::ExecJs(target, R"(
    document.getElementById('field').onbeforeinput = e => {
      e.target.setSelectionRange(0, 0);
    };
  )"));
  args.Set("text", "replacement");
  auto filled = Execute(session.get(), "fill_by_ref", args.Clone());
  ASSERT_TRUE(filled.ok) << filled.error->message;
  EXPECT_EQ("replacement",
            content::EvalJs(target, "document.getElementById('field').value"));
  args.Set("text", "");
  auto cleared = Execute(session.get(), "fill_by_ref", std::move(args));
  ASSERT_TRUE(cleared.ok) << cleared.error->message;
  EXPECT_EQ("",
            content::EvalJs(target, "document.getElementById('field').value"));
  EXPECT_TRUE(content::EvalJs(target, R"(
    window.inputs.length === 2 && window.inputs.every(Boolean)
  )")
                  .ExtractBool());
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       FillByRefRevalidatesAfterBeforeInput) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();
  content::WebContents* target = session->ResolveTarget().value();
  for (const char* change :
       {"focus", "readonly", "disabled", "type", "role", "detach"}) {
    SCOPED_TRACE(change);
    ASSERT_TRUE(content::ExecJs(target, content::JsReplace(R"(
      document.body.innerHTML = '<input id="field" value="old">' +
          '<input id="other" value="untouched">';
      window.field = document.getElementById('field');
      window.beforeInputCount = 0;
      window.inputCount = 0;
      window.field.oninput = () => ++window.inputCount;
      window.field.onbeforeinput = e => {
        ++window.beforeInputCount;
        switch ($1) {
          case 'focus': document.getElementById('other').focus(); break;
          case 'readonly': e.target.readOnly = true; break;
          case 'disabled': e.target.disabled = true; break;
          case 'type': e.target.type = 'button'; break;
          case 'role': e.target.setAttribute('role', 'button'); break;
          case 'detach': e.target.remove(); break;
        }
      };
    )",
                                                           change)));
    auto query =
        Execute(session.get(), "query_elements",
                base::DictValue()
                    .Set("scope", base::DictValue().Set("selector", "#field"))
                    .Set("role", "textbox")
                    .Set("require_count", 1));
    ASSERT_TRUE(query.ok) << query.error->message;
    const auto& data = query.data.GetDict();
    base::DictValue args;
    args.Set("ref_id",
             *(*data.FindList("matches"))[0].GetDict().FindString("ref_id"));
    args.Set("document_id", *data.FindString("document_id"));
    args.Set("snapshot_id", *data.FindString("snapshot_id"));
    args.Set("text", "replacement");
    args.Set("preconditions", base::DictValue().Set("role", "textbox"));
    EXPECT_FALSE(Execute(session.get(), "fill_by_ref", std::move(args)).ok);
    EXPECT_EQ(1, content::EvalJs(target, "window.beforeInputCount"));
    EXPECT_EQ(0, content::EvalJs(target, "window.inputCount"));
    EXPECT_EQ("old", content::EvalJs(target, "window.field.value"));
    EXPECT_EQ(
        "untouched",
        content::EvalJs(target, "document.getElementById('other').value"));
  }
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       FillByRefReplacesRichTextAndVerifiesLogicalLines) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();
  content::WebContents* target = session->ResolveTarget().value();
  for (const char* mode : {"true", "", "plaintext-only"}) {
    SCOPED_TRACE(mode);
    ASSERT_TRUE(content::ExecJs(target, content::JsReplace(R"(
      document.body.innerHTML = '<div id="field" aria-label="Description">' +
          '<p>old <strong>description<br></strong>second line</p>' +
          '<p>last line</p></div>';
      window.field = document.getElementById('field');
      field.setAttribute('contenteditable', $1);
      window.inputs = [];
      field.oninput = e => inputs.push(e.isTrusted);
    )",
                                                         mode)));
    std::string previous = "old description\nsecond line\nlast line";
    for (const char* text : {"one\ntwo\n\nthree\n", "\none\n", "\n\n",
                            "  one  two  ", "", "replacement"}) {
      SCOPED_TRACE(text);
      auto query = Execute(session.get(), "query_elements",
                           base::DictValue()
                               .Set("role", "textbox")
                               .Set("editable", true)
                               .Set("require_count", 1));
      ASSERT_TRUE(query.ok) << query.error->message;
      const auto& data = query.data.GetDict();
      const auto& match = (*data.FindList("matches"))[0].GetDict();
      ASSERT_EQ(previous, *match.FindString("value"));
      EXPECT_EQ("Description", *match.FindString("name"));
      base::DictValue args;
      args.Set("ref_id", *match.FindString("ref_id"));
      args.Set("document_id", *data.FindString("document_id"));
      args.Set("snapshot_id", *data.FindString("snapshot_id"));
      args.Set("text", text);
      args.Set("preconditions", base::DictValue()
                                    .Set("role", "textbox")
                                    .Set("name", "Description")
                                    .Set("value", previous));
      auto filled = Execute(session.get(), "fill_by_ref", args.Clone());
      ASSERT_TRUE(filled.ok) << filled.error->message;
      const int input_count =
          content::EvalJs(target, "inputs.length").ExtractInt();
      EXPECT_GT(input_count, 0);
      EXPECT_TRUE(content::EvalJs(target, "inputs.every(Boolean)").ExtractBool());
      // Repeating the same replacement must not emit another input event.
      args.Set("preconditions", base::DictValue().Set("value", text));
      EXPECT_TRUE(Execute(session.get(), "fill_by_ref", args.Clone()).ok);
      EXPECT_EQ(input_count, content::EvalJs(target, "inputs.length"));
      previous = text;
    }
  }
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       FillByRefClearsEmbeddedRichContent) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();
  content::WebContents* target = session->ResolveTarget().value();
  for (const char* html : {"<img width='80' height='40' alt='Diagram'>", "<hr>"}) {
    SCOPED_TRACE(html);
    for (const char* behavior : {"clear", "restore", "cancel"}) {
      SCOPED_TRACE(behavior);
      ASSERT_TRUE(content::ExecJs(target, content::JsReplace(R"(
        document.body.innerHTML = '<div id="field" contenteditable="true" ' +
            'style="min-height:40px"></div>';
        window.field = document.getElementById('field');
        field.innerHTML = $1;
        window.inputs = [];
        field.oninput = e => {
          inputs.push(e.isTrusted);
          if ($2 === 'restore') field.innerHTML = $1;
        };
        field.onbeforeinput = e => {
          if ($2 === 'cancel') e.preventDefault();
        };
      )",
                                                           html, behavior)));
      auto query = Execute(session.get(), "query_elements",
                           base::DictValue().Set("editable", true).Set(
                               "require_count", 1));
      ASSERT_TRUE(query.ok) << query.error->message;
      const auto& data = query.data.GetDict();
      base::DictValue args;
      args.Set("ref_id",
               *(*data.FindList("matches"))[0].GetDict().FindString("ref_id"));
      args.Set("document_id", *data.FindString("document_id"));
      args.Set("snapshot_id", *data.FindString("snapshot_id"));
      args.Set("text", "");
      auto cleared = Execute(session.get(), "fill_by_ref", args.Clone());
      const bool clear = std::string(behavior) == "clear";
      EXPECT_EQ(clear, cleared.ok);
      const int count = content::EvalJs(target, "inputs.length").ExtractInt();
      if (std::string(behavior) == "cancel") {
        EXPECT_EQ(0, count);
      } else {
        EXPECT_GT(count, 0);
      }
      EXPECT_TRUE(content::EvalJs(target, "inputs.every(Boolean)").ExtractBool());
      EXPECT_EQ(!clear, content::EvalJs(target, "!!field.querySelector('img,hr')")
                            .ExtractBool());
      if (clear) {
        EXPECT_TRUE(Execute(session.get(), "fill_by_ref", args.Clone()).ok);
        EXPECT_EQ(count, content::EvalJs(target, "inputs.length"));
      }
    }
  }
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       FillByRefRespectsRichTextWhitespace) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();
  content::WebContents* target = session->ResolveTarget().value();
  const struct {
    const char* html;
    const char* white_space;
    const char* value;
  } cases[] = {
      {"\n  <p>one</p>\n  <p>two</p>\n", "normal", "one\ntwo"},
      {"\n  <p>one</p>\n  <p><br></p>\n  <p>two<br>\n  </p>\n", "normal",
       "one\n\ntwo"},
      {"<p>one <strong>line<br></strong>\n </p>\n<p>two</p>", "normal",
       "one line\ntwo"},
      {"  one <b>  two </b> <i> three  </i> ", "normal", "one two three"},
      {"  one  \n\n two  ", "nowrap", "one two"},
      {"  one  \n\n two  ", "pre", "  one  \n\n two  "},
      {"  one  \n\n two  ", "pre-wrap", "  one  \n\n two  "},
      {"  one  \n\n two  ", "break-spaces", "  one  \n\n two  "},
      {"  one  \n\n two  ", "pre-line", "one\n\ntwo"},
      {"<span style='white-space:pre-wrap'>  one  </span>  two", "normal",
       "  one   two"},
  };
  for (const auto& test : cases) {
    SCOPED_TRACE(test.white_space);
    SCOPED_TRACE(test.html);
    ASSERT_TRUE(content::ExecJs(target, content::JsReplace(R"(
      document.body.innerHTML = '<div id="field" contenteditable="true"></div>';
      window.field = document.getElementById('field');
      field.innerHTML = $1;
      field.style.whiteSpace = $2;
      window.inputs = [];
      field.oninput = e => inputs.push(e.isTrusted);
    )",
                                                         test.html,
                                                         test.white_space)));
    auto query = Execute(session.get(), "query_elements",
                         base::DictValue().Set("editable", true).Set(
                             "require_count", 1));
    ASSERT_TRUE(query.ok) << query.error->message;
    const auto& data = query.data.GetDict();
    const auto& match = (*data.FindList("matches"))[0].GetDict();
    EXPECT_EQ(test.value, *match.FindString("value"));
    base::DictValue args;
    args.Set("ref_id", *match.FindString("ref_id"));
    args.Set("document_id", *data.FindString("document_id"));
    args.Set("snapshot_id", *data.FindString("snapshot_id"));
    args.Set("text", "  replacement  \n  second  line  ");
    args.Set("preconditions", base::DictValue().Set("value", test.value));
    auto filled = Execute(session.get(), "fill_by_ref", args.Clone());
    ASSERT_TRUE(filled.ok) << filled.error->message;
    const int count = content::EvalJs(target, "inputs.length").ExtractInt();
    EXPECT_GT(count, 0);
    EXPECT_TRUE(content::EvalJs(target, "inputs.every(Boolean)").ExtractBool());
    args.Set("preconditions",
             base::DictValue().Set("value", "  replacement  \n  second  line  "));
    EXPECT_TRUE(Execute(session.get(), "fill_by_ref", args.Clone()).ok);
    EXPECT_EQ(count, content::EvalJs(target, "inputs.length"));
  }
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       FillByRefRejectsRichTextCancellationAndTargetChanges) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();
  content::WebContents* target = session->ResolveTarget().value();
  for (const char* change : {"cancel", "focus", "readonly", "disabled",
                            "editable", "role", "detach", "value"}) {
    SCOPED_TRACE(change);
    for (const char* text : {"replacement", ""}) {
      SCOPED_TRACE(text);
      ASSERT_TRUE(content::ExecJs(target, content::JsReplace(R"(
        document.body.innerHTML = '<div id="field" contenteditable="true">old</div>' +
            '<input id="other" value="untouched">';
        window.field = document.getElementById('field');
        window.inputCount = 0;
        field.oninput = () => ++window.inputCount;
        field.onbeforeinput = e => {
          switch ($1) {
            case 'cancel': e.preventDefault(); break;
            case 'focus': document.getElementById('other').focus(); break;
            case 'readonly': field.setAttribute('aria-readonly', 'true'); break;
            case 'disabled': field.setAttribute('aria-disabled', 'true'); break;
            case 'editable': field.contentEditable = 'false'; break;
            case 'role': field.setAttribute('role', 'button'); break;
            case 'detach': field.remove(); break;
            case 'value': field.textContent = 'changed'; break;
          }
        };
      )",
                                                           change)));
      auto query =
          Execute(session.get(), "query_elements",
                  base::DictValue()
                      .Set("scope", base::DictValue().Set("selector", "#field"))
                      .Set("editable", true)
                      .Set("require_count", 1));
      ASSERT_TRUE(query.ok) << query.error->message;
      const auto& data = query.data.GetDict();
      base::DictValue args;
      args.Set("ref_id",
               *(*data.FindList("matches"))[0].GetDict().FindString("ref_id"));
      args.Set("document_id", *data.FindString("document_id"));
      args.Set("snapshot_id", *data.FindString("snapshot_id"));
      args.Set("text", text);
      args.Set("preconditions", base::DictValue()
                                    .Set("role", "textbox")
                                    .Set("value", "old"));
      EXPECT_FALSE(Execute(session.get(), "fill_by_ref", std::move(args)).ok);
      EXPECT_EQ(0, content::EvalJs(target, "inputCount"));
      EXPECT_EQ(std::string(change) == "value" ? "changed" : "old",
                content::EvalJs(target, "field.textContent"));
      EXPECT_EQ("untouched",
                content::EvalJs(target, "document.getElementById('other').value"));
    }
  }
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       WaitForElementPreservesRefsUntilMatched) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();
  content::WebContents* target = session->ResolveTarget().value();
  ASSERT_TRUE(content::ExecJs(target, R"(
    document.body.innerHTML = '<button id="later" disabled>Ready</button>';
    setTimeout(() => document.getElementById('later').disabled = false, 250);
  )"));
  auto waited = Execute(session.get(), "wait_for_element",
                        base::DictValue()
                            .Set("role", "button")
                            .Set("text", "Ready")
                            .Set("visible", true)
                            .Set("enabled", true)
                            .Set("timeout_ms", 2000));
  ASSERT_TRUE(waited.ok) << waited.error->message;
  EXPECT_EQ(1, waited.data.GetDict().FindInt("count"));
  const std::string snapshot = *waited.data.GetDict().FindString("snapshot_id");
  auto timed_out = Execute(session.get(), "wait_for_element",
                           base::DictValue()
                               .Set("role", "button")
                               .Set("text", "Missing")
                               .Set("timeout_ms", 150));
  ASSERT_FALSE(timed_out.ok);
  EXPECT_EQ(DaoToolErrorCode::kToolTimeout, timed_out.error->code);
  EXPECT_EQ(snapshot,
            content::EvalJs(
                target,
                "document.documentElement.getAttribute('data-dao-snapshot')"));
  ASSERT_TRUE(content::ExecJs(
      target,
      "setTimeout(() => document.getElementById('later').remove(), 250);"));
  auto absent = Execute(session.get(), "wait_for_element",
                        base::DictValue()
                            .Set("role", "button")
                            .Set("text", "Ready")
                            .Set("require_count", 0)
                            .Set("timeout_ms", 2000));
  ASSERT_TRUE(absent.ok) << absent.error->message;
  EXPECT_EQ(0, absent.data.GetDict().FindInt("count"));
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       WaitForElementCancelsOnStopAndNavigation) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();
  for (bool navigate : {false, true}) {
    DaoBrowserToolCall call;
    call.request_id = "pending-element-wait";
    call.name = "wait_for_element";
    call.arguments = base::DictValue()
                         .Set("role", "button")
                         .Set("text", "Missing")
                         .Set("timeout_ms", 30000);
    base::test::TestFuture<DaoBrowserToolResult> future;
    ASSERT_TRUE(executor_->Execute(session.get(), DaoToolClient::kMcp,
                                   std::move(call), future.GetCallback()));
    if (navigate) {
      ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), second_url()));
    } else {
      executor_->Cancel("pending-element-wait");
    }
    auto result = future.Take();
    EXPECT_FALSE(result.ok);
    EXPECT_EQ(0u, executor_->pending_count_for_testing());
    EXPECT_EQ(0u, executor_->page_operation_count_for_testing());
  }
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       QueryElementsRejectsStaleRefScope) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();
  content::WebContents* target = session->ResolveTarget().value();
  ASSERT_TRUE(content::ExecJs(target, R"(
    document.body.innerHTML =
        '<section id="first"><button>First</button></section>' +
        '<section id="second"><button>Second</button></section>';
  )"));

  DaoBrowserToolResult first = Execute(
      session.get(), "query_elements",
      base::DictValue()
          .Set("scope", base::DictValue().Set("selector", "#first"))
          .Set("role", "button")
          .Set("require_count", 1));
  ASSERT_TRUE(first.ok) << first.error->message;
  const base::DictValue& first_data = first.data.GetDict();
  const std::string stale_ref = *first_data.FindString("scope_ref_id");
  const std::string stale_document = *first_data.FindString("document_id");
  const std::string stale_snapshot = *first_data.FindString("snapshot_id");

  DaoBrowserToolResult second = Execute(
      session.get(), "query_elements",
      base::DictValue()
          .Set("scope", base::DictValue().Set("selector", "#second"))
          .Set("role", "button")
          .Set("require_count", 1));
  ASSERT_TRUE(second.ok) << second.error->message;

  DaoBrowserToolResult stale = Execute(
      session.get(), "query_elements",
      base::DictValue()
          .Set("scope", base::DictValue()
                            .Set("ref_id", stale_ref)
                            .Set("document_id", stale_document)
                            .Set("snapshot_id", stale_snapshot))
          .Set("role", "button")
          .Set("require_count", 1));

  ASSERT_FALSE(stale.ok);
  EXPECT_EQ(DaoToolErrorCode::kInvalidArgument, stale.error->code);
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       GetPageInfoReturnsNormalizedTargetData) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();

  DaoBrowserToolResult result = Execute(session.get(), "get_page_info");

  ASSERT_TRUE(result.ok) << result.error->message;
  ASSERT_TRUE(result.data.is_dict());
  EXPECT_EQ(first_url().spec(), *result.data.GetDict().FindString("url"));
  EXPECT_EQ("Title Of Awesomeness", *result.data.GetDict().FindString("title"));
  EXPECT_FALSE(result.data.GetDict().FindString("tab_id")->empty());
  ASSERT_TRUE(result.target.has_value());
  EXPECT_EQ(first_url().spec(), result.target->url);
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       ExecuteScriptUsesPinnedTarget) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();
  chrome::AddTabAt(browser(), second_url(), 1, true);
  ASSERT_TRUE(content::WaitForLoadStop(
      browser()->tab_strip_model()->GetActiveWebContents()));
  browser()->tab_strip_model()->ActivateTabAt(1);

  DaoBrowserToolResult result =
      Execute(session.get(), "execute_script",
              base::DictValue().Set("code", "document.title"));

  ASSERT_TRUE(result.ok) << result.error->message;
  ASSERT_TRUE(result.data.is_dict());
  EXPECT_EQ("Title Of Awesomeness",
            *result.data.GetDict().FindString("result"));
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       ForegroundCursorAnimatesAndClickRipples) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();
  content::WebContents *target = session->ResolveTarget().value();
  ASSERT_TRUE(content::ExecJs(
      target,
      "window.__dao_clicks=0;document.body.style.minHeight='500px';"
      "document.body.addEventListener('click',()=>window.__dao_clicks++);"));
  ui_delegate_.RespectTargetActivation();
  base::RunLoop cursor_ready;
  ui_delegate_.HoldNextCursorMove(cursor_ready.QuitClosure());
  DaoBrowserToolCall call;
  call.request_id = "foreground-animated-click";
  call.name = "agent_click";
  call.arguments = base::DictValue().Set("selector", "body");
  call.timeout = base::Seconds(5);
  base::test::TestFuture<DaoBrowserToolResult> future;
  executor_->Execute(session.get(), DaoToolClient::kMcp, std::move(call),
                     future.GetCallback());
  cursor_ready.Run();

  EXPECT_FALSE(future.IsReady());
  EXPECT_EQ(1, ui_delegate_.animation_count());
  ui_delegate_.CompletePendingCursorMove(true);
  DaoBrowserToolResult result = future.Take();

  ASSERT_TRUE(result.ok) << result.error->message;
  EXPECT_EQ(1, ui_delegate_.ripple_count());
  EXPECT_EQ(1, content::EvalJs(target, "window.__dao_clicks").ExtractInt());
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       BackgroundCursorIsNoopAndClickStaysPinned) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();
  content::WebContents *target = session->ResolveTarget().value();
  ASSERT_TRUE(content::ExecJs(
      target,
      "window.__dao_clicks=0;document.body.style.minHeight='500px';"
      "document.body.addEventListener('click',()=>window.__dao_clicks++);"));
  chrome::AddTabAt(browser(), second_url(), 1, true);
  content::WebContents *foreground =
      browser()->tab_strip_model()->GetActiveWebContents();
  ASSERT_TRUE(content::WaitForLoadStop(foreground));
  ASSERT_NE(target, foreground);
  ui_delegate_.RespectTargetActivation();

  DaoBrowserToolResult moved =
      Execute(session.get(), "move_cursor",
              base::DictValue().Set("x", 10).Set("y", 20));
  ASSERT_TRUE(moved.ok) << moved.error->message;
  EXPECT_EQ(0, ui_delegate_.animation_count());

  DaoBrowserToolResult clicked =
      Execute(session.get(), "agent_click",
              base::DictValue().Set("selector", "body"));
  ASSERT_TRUE(clicked.ok) << clicked.error->message;
  EXPECT_EQ(0, ui_delegate_.animation_count());
  EXPECT_EQ(0, ui_delegate_.ripple_count());
  EXPECT_EQ(1, content::EvalJs(target, "window.__dao_clicks").ExtractInt());
  EXPECT_EQ(foreground, browser()->tab_strip_model()->GetActiveWebContents());
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       BackgroundClickReportsDevToolsFailure) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();
  chrome::AddTabAt(browser(), second_url(), 1, true);
  ASSERT_TRUE(content::WaitForLoadStop(
      browser()->tab_strip_model()->GetActiveWebContents()));
  ui_delegate_.RespectTargetActivation();

  devtools_client_->SetCommandCallbackForTesting(base::BindRepeating(
      [](DaoDevToolsClient* client, const std::string& method) {
        if (method == "Input.dispatchMouseEvent") {
          client->Detach();
        }
      },
      devtools_client_.get()));
  DaoBrowserToolResult result =
      Execute(session.get(), "agent_click",
              base::DictValue().Set("selector", "body"));
  devtools_client_->SetCommandCallbackForTesting(
      DaoDevToolsClient::CommandCallbackForTesting());

  ASSERT_FALSE(result.ok);
  ASSERT_TRUE(result.error.has_value());
  EXPECT_EQ(DaoToolErrorCode::kToolCancelled, result.error->code);
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       TabSwitchDuringCursorMoveDoesNotLeakRipple) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();
  content::WebContents *target = session->ResolveTarget().value();
  ASSERT_TRUE(content::ExecJs(
      target,
      "window.__dao_clicks=0;document.body.style.minHeight='500px';"
      "document.body.addEventListener('click',()=>window.__dao_clicks++);"));
  ui_delegate_.RespectTargetActivation();
  base::RunLoop cursor_ready;
  ui_delegate_.HoldNextCursorMove(cursor_ready.QuitClosure());
  DaoBrowserToolCall call;
  call.request_id = "tab-switch-during-cursor-move";
  call.name = "agent_click";
  call.arguments = base::DictValue().Set("selector", "body");
  call.timeout = base::Seconds(5);
  base::test::TestFuture<DaoBrowserToolResult> future;
  executor_->Execute(session.get(), DaoToolClient::kMcp, std::move(call),
                     future.GetCallback());
  cursor_ready.Run();

  chrome::AddTabAt(browser(), second_url(), 1, true);
  content::WebContents *foreground =
      browser()->tab_strip_model()->GetActiveWebContents();
  ASSERT_TRUE(content::WaitForLoadStop(foreground));
  ui_delegate_.CompletePendingCursorMove(false);
  DaoBrowserToolResult result = future.Take();

  ASSERT_TRUE(result.ok) << result.error->message;
  EXPECT_EQ(1, ui_delegate_.animation_count());
  EXPECT_EQ(0, ui_delegate_.ripple_count());
  EXPECT_EQ(1, content::EvalJs(target, "window.__dao_clicks").ExtractInt());
  EXPECT_EQ(foreground, browser()->tab_strip_model()->GetActiveWebContents());
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       CaptureScreenshotReturnsNativeMedia) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();

  DaoBrowserToolResult result = Execute(session.get(), "capture_screenshot");

  ASSERT_TRUE(result.ok) << result.error->message;
  ASSERT_TRUE(result.media.has_value());
  EXPECT_EQ("image/jpeg", result.media->mime_type);
  EXPECT_FALSE(result.media->data.empty());
  ASSERT_TRUE(result.data.is_dict());
  EXPECT_EQ("jpeg", *result.data.GetDict().FindString("format"));
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       ValidationPrecedesTargetEligibility) {
  ASSERT_TRUE(
      ui_test_utils::NavigateToURL(browser(), GURL("chrome://version")));
  auto session = MakeSessionForActiveTab();

  DaoBrowserToolResult result =
      Execute(session.get(), "click_element", base::DictValue());

  ASSERT_FALSE(result.ok);
  ASSERT_TRUE(result.error.has_value());
  EXPECT_EQ(DaoToolErrorCode::kInvalidArgument, result.error->code);
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       IneligiblePinnedTargetDoesNotFallback) {
  ASSERT_TRUE(
      ui_test_utils::NavigateToURL(browser(), GURL("chrome://version")));
  auto session = MakeSessionForActiveTab();
  chrome::AddTabAt(browser(), first_url(), 1, true);
  ASSERT_TRUE(content::WaitForLoadStop(
      browser()->tab_strip_model()->GetActiveWebContents()));

  DaoBrowserToolResult result = Execute(session.get(), "get_page_info");

  ASSERT_FALSE(result.ok);
  ASSERT_TRUE(result.error.has_value());
  EXPECT_EQ(DaoToolErrorCode::kTargetForbidden, result.error->code);
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       CancelAllCompletesPendingCdpExactlyOnce) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  ASSERT_TRUE(devtools_client_->AttachTo(
      browser()->tab_strip_model()->GetActiveWebContents()));

  int callback_count = 0;
  std::optional<DaoToolError> callback_error;
  base::DictValue params;
  params.Set("expression", "new Promise(() => {})");
  params.Set("awaitPromise", true);
  devtools_client_->SendCommand(
      "Runtime.evaluate", std::move(params),
      base::BindOnce(
          [](int *count, std::optional<DaoToolError> *error,
             DaoDevToolsClient::CommandResult result) {
            ++*count;
            if (!result.has_value()) {
              *error = std::move(result).error();
            }
          },
          &callback_count, &callback_error));

  devtools_client_->CancelAll(MakeDaoToolError(DaoToolErrorCode::kToolCancelled,
                                               "Cancelled by browser test."));
  devtools_client_->CancelAll(MakeDaoToolError(DaoToolErrorCode::kToolCancelled,
                                               "Second cancellation."));

  EXPECT_EQ(1, callback_count);
  ASSERT_TRUE(callback_error.has_value());
  EXPECT_EQ(DaoToolErrorCode::kToolCancelled, callback_error->code);
  EXPECT_EQ(0u, devtools_client_->pending_command_count_for_testing());
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       CancelCallbackMayReenterDetachExactlyOnce) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  ASSERT_TRUE(devtools_client_->AttachTo(
      browser()->tab_strip_model()->GetActiveWebContents()));

  int callback_count = 0;
  base::DictValue params;
  params.Set("expression", "new Promise(() => {})");
  params.Set("awaitPromise", true);
  devtools_client_->SendCommand(
      "Runtime.evaluate", std::move(params),
      base::BindOnce(
          [](DaoDevToolsClient *client, int *count,
             DaoDevToolsClient::CommandResult result) {
            ++*count;
            EXPECT_FALSE(result.has_value());
            client->Detach();
          },
          devtools_client_.get(), &callback_count));

  devtools_client_->CancelAll(MakeDaoToolError(DaoToolErrorCode::kToolCancelled,
                                               "Cancelled by browser test."));

  EXPECT_EQ(1, callback_count);
  EXPECT_EQ(0u, devtools_client_->pending_command_count_for_testing());
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       CancelCallbackReentrantSendIsRejected) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  ASSERT_TRUE(devtools_client_->AttachTo(
      browser()->tab_strip_model()->GetActiveWebContents()));

  int outer_count = 0;
  int reentrant_count = 0;
  int reentrant_command_id = -1;
  devtools_client_->SendCommand(
      "Runtime.evaluate",
      base::DictValue()
          .Set("expression", "new Promise(() => {})")
          .Set("awaitPromise", true),
      base::BindOnce(
          [](DaoDevToolsClient *client, int *outer_count, int *reentrant_count,
             int *reentrant_command_id,
             DaoDevToolsClient::CommandResult result) {
            ++*outer_count;
            EXPECT_FALSE(result.has_value());
            *reentrant_command_id = client->SendCommand(
                "Runtime.evaluate", base::DictValue().Set("expression", "1"),
                base::BindOnce(
                    [](int *count,
                       DaoDevToolsClient::CommandResult nested_result) {
                      ++*count;
                      EXPECT_FALSE(nested_result.has_value());
                      EXPECT_EQ(DaoToolErrorCode::kToolCancelled,
                                nested_result.error().code);
                    },
                    reentrant_count));
          },
          devtools_client_.get(), &outer_count, &reentrant_count,
          &reentrant_command_id));

  devtools_client_->CancelAll(MakeDaoToolError(DaoToolErrorCode::kToolCancelled,
                                               "Cancelled by browser test."));

  EXPECT_EQ(1, outer_count);
  EXPECT_EQ(1, reentrant_count);
  EXPECT_EQ(0, reentrant_command_id);
  EXPECT_EQ(0u, devtools_client_->pending_command_count_for_testing());
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       CancelDrainMayDestroyClientWithMultiplePending) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto client = std::make_unique<DaoDevToolsClient>();
  ASSERT_TRUE(
      client->AttachTo(browser()->tab_strip_model()->GetActiveWebContents()));

  int first_count = 0;
  int second_count = 0;
  DaoDevToolsClient *raw_client = client.get();
  raw_client->SendCommand(
      "Runtime.evaluate",
      base::DictValue()
          .Set("expression", "new Promise(() => {})")
          .Set("awaitPromise", true),
      base::BindOnce(
          [](std::unique_ptr<DaoDevToolsClient> *owner, int *count,
             DaoDevToolsClient::CommandResult result) {
            ++*count;
            EXPECT_FALSE(result.has_value());
            owner->reset();
          },
          &client, &first_count));
  raw_client->SendCommand(
      "Runtime.evaluate",
      base::DictValue()
          .Set("expression", "new Promise(() => {})")
          .Set("awaitPromise", true),
      base::BindOnce(
          [](int *count, DaoDevToolsClient::CommandResult result) {
            ++*count;
            EXPECT_FALSE(result.has_value());
          },
          &second_count));

  raw_client->CancelAll(MakeDaoToolError(DaoToolErrorCode::kToolCancelled,
                                         "Cancelled by browser test."));

  EXPECT_FALSE(client);
  EXPECT_EQ(1, first_count);
  EXPECT_EQ(1, second_count);
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       DetachDrainMayDestroyClientWithMultiplePending) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto client = std::make_unique<DaoDevToolsClient>();
  ASSERT_TRUE(
      client->AttachTo(browser()->tab_strip_model()->GetActiveWebContents()));

  int first_count = 0;
  int second_count = 0;
  DaoDevToolsClient *raw_client = client.get();
  for (const auto &[count, destroy] : std::array<std::pair<int *, bool>, 2>{
           std::pair{&first_count, true}, std::pair{&second_count, false}}) {
    raw_client->SendCommand(
        "Runtime.evaluate",
        base::DictValue()
            .Set("expression", "new Promise(() => {})")
            .Set("awaitPromise", true),
        base::BindOnce(
            [](std::unique_ptr<DaoDevToolsClient> *owner, int *count,
               bool destroy, DaoDevToolsClient::CommandResult result) {
              ++*count;
              EXPECT_FALSE(result.has_value());
              if (destroy) {
                owner->reset();
              }
            },
            &client, count, destroy));
  }

  raw_client->Detach();

  EXPECT_FALSE(client);
  EXPECT_EQ(1, first_count);
  EXPECT_EQ(1, second_count);
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       AttachDrainMayDestroyClientWithMultiplePending) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  content::WebContents *first_target =
      browser()->tab_strip_model()->GetActiveWebContents();
  chrome::AddTabAt(browser(), second_url(), 1, true);
  ASSERT_TRUE(content::WaitForLoadStop(
      browser()->tab_strip_model()->GetActiveWebContents()));
  content::WebContents *second_target =
      browser()->tab_strip_model()->GetActiveWebContents();

  auto client = std::make_unique<DaoDevToolsClient>();
  ASSERT_TRUE(client->AttachTo(first_target));
  int first_count = 0;
  int second_count = 0;
  DaoDevToolsClient *raw_client = client.get();
  for (const auto &[count, destroy] : std::array<std::pair<int *, bool>, 2>{
           std::pair{&first_count, true}, std::pair{&second_count, false}}) {
    raw_client->SendCommand(
        "Runtime.evaluate",
        base::DictValue()
            .Set("expression", "new Promise(() => {})")
            .Set("awaitPromise", true),
        base::BindOnce(
            [](std::unique_ptr<DaoDevToolsClient> *owner, int *count,
               bool destroy, DaoDevToolsClient::CommandResult result) {
              ++*count;
              EXPECT_FALSE(result.has_value());
              if (destroy) {
                owner->reset();
              }
            },
            &client, count, destroy));
  }

  EXPECT_FALSE(raw_client->AttachTo(second_target));

  EXPECT_FALSE(client);
  EXPECT_EQ(1, first_count);
  EXPECT_EQ(1, second_count);
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       PageAttachDrainMayDestroyExecutor) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  content::WebContents *first_target =
      browser()->tab_strip_model()->GetActiveWebContents();
  chrome::AddTabAt(browser(), second_url(), 1, true);
  ASSERT_TRUE(content::WaitForLoadStop(
      browser()->tab_strip_model()->GetActiveWebContents()));
  content::WebContents *second_target =
      browser()->tab_strip_model()->GetActiveWebContents();
  ASSERT_TRUE(devtools_client_->AttachTo(first_target));

  auto session =
      std::make_unique<DaoBrowserAutomationSession>(browser(), second_target);
  auto local_executor = std::make_unique<DaoBrowserToolExecutor>(
      devtools_client_.get(), &ui_delegate_);
  int drain_count = 0;
  devtools_client_->SendCommand(
      "Runtime.evaluate",
      base::DictValue()
          .Set("expression", "new Promise(() => {})")
          .Set("awaitPromise", true),
      base::BindOnce(
          [](std::unique_ptr<DaoBrowserToolExecutor> *owner, int *count,
             DaoDevToolsClient::CommandResult result) {
            ++*count;
            EXPECT_FALSE(result.has_value());
            owner->reset();
          },
          &local_executor, &drain_count));

  int tool_callback_count = 0;
  std::optional<DaoToolError> tool_error;
  DaoBrowserToolCall call;
  call.request_id = "page-attach-destroys-executor";
  call.name = "get_page_info";
  DaoBrowserToolExecutor *raw_executor = local_executor.get();
  raw_executor->Execute(session.get(), DaoToolClient::kMcp, std::move(call),
                        base::BindOnce(
                            [](int *count, std::optional<DaoToolError> *error,
                               DaoBrowserToolResult result) {
                              ++*count;
                              if (result.error.has_value()) {
                                *error = std::move(result.error);
                              }
                            },
                            &tool_callback_count, &tool_error));

  EXPECT_FALSE(local_executor);
  EXPECT_EQ(1, drain_count);
  EXPECT_EQ(1, tool_callback_count);
  ASSERT_TRUE(tool_error.has_value());
  EXPECT_EQ(DaoToolErrorCode::kToolCancelled, tool_error->code);
  EXPECT_EQ(0u, devtools_client_->pending_command_count_for_testing());
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       PageResolverMayDestroyOwnerExactlyOnce) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  content::WebContents *target =
      browser()->tab_strip_model()->GetActiveWebContents();
  auto session = MakeSessionForActiveTab();
  auto page_tools =
      std::make_unique<DaoPageTools>(devtools_client_.get(), &ui_delegate_);
  DaoPageTools *raw_page_tools = page_tools.get();
  int resolver_count = 0;
  int callback_count = 0;
  std::optional<DaoToolError> callback_error;
  auto resolver = base::BindRepeating(
      [](std::unique_ptr<DaoPageTools> *owner, int *count,
         content::WebContents *target)
          -> base::expected<content::WebContents *, DaoToolError> {
        ++*count;
        owner->reset();
        return target;
      },
      &page_tools, &resolver_count, target);

  raw_page_tools->Execute("page-resolver-destroys-owner", "get_page_info",
                          target, session->committed_origin(),
                          session->document_sequence_number(), resolver,
                          base::DictValue(),
                          base::BindOnce(
                              [](int *count, std::optional<DaoToolError> *error,
                                 DaoBrowserToolResult result) {
                                ++*count;
                                if (result.error.has_value()) {
                                  *error = std::move(result.error);
                                }
                              },
                              &callback_count, &callback_error));

  EXPECT_FALSE(page_tools);
  EXPECT_EQ(1, resolver_count);
  EXPECT_EQ(1, callback_count);
  ASSERT_TRUE(callback_error.has_value());
  EXPECT_EQ(DaoToolErrorCode::kToolCancelled, callback_error->code);
  EXPECT_EQ(0u, devtools_client_->pending_command_count_for_testing());
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       ValidationResolverMayDestroyOwnerExactlyOnce) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  content::WebContents *target =
      browser()->tab_strip_model()->GetActiveWebContents();
  auto session = MakeSessionForActiveTab();
  auto page_tools =
      std::make_unique<DaoPageTools>(devtools_client_.get(), &ui_delegate_);
  DaoPageTools *raw_page_tools = page_tools.get();
  int resolver_count = 0;
  int callback_count = 0;
  auto resolver = base::BindRepeating(
      [](std::unique_ptr<DaoPageTools> *owner, int *count,
         content::WebContents *target)
          -> base::expected<content::WebContents *, DaoToolError> {
        ++*count;
        if (*count == 2) {
          owner->reset();
        }
        return target;
      },
      &page_tools, &resolver_count, target);

  raw_page_tools->Execute(
      "validation-resolver-destroys-owner", "get_page_info", target,
      session->committed_origin(), session->document_sequence_number(),
      resolver, base::DictValue(),
      base::BindOnce(
          [](int *count, DaoBrowserToolResult result) {
            ++*count;
            EXPECT_FALSE(result.ok);
            ASSERT_TRUE(result.error.has_value());
            EXPECT_EQ(DaoToolErrorCode::kToolCancelled, result.error->code);
          },
          &callback_count));

  EXPECT_FALSE(page_tools);
  EXPECT_EQ(2, resolver_count);
  EXPECT_EQ(1, callback_count);
  EXPECT_EQ(0u, devtools_client_->pending_command_count_for_testing());
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       SynchronousSendCommandMayDestroyOwnerExactlyOnce) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  content::WebContents *target =
      browser()->tab_strip_model()->GetActiveWebContents();
  auto session = MakeSessionForActiveTab();
  auto page_tools =
      std::make_unique<DaoPageTools>(devtools_client_.get(), &ui_delegate_);
  DaoPageTools *raw_page_tools = page_tools.get();
  int command_count = 0;
  int callback_count = 0;
  devtools_client_->SetCommandCallbackForTesting(base::BindRepeating(
      [](std::unique_ptr<DaoPageTools> *owner, int *count,
         const std::string &method) {
        if (method == "Runtime.evaluate") {
          ++*count;
          owner->reset();
        }
      },
      &page_tools, &command_count));
  auto resolver = base::BindRepeating(
      [](content::WebContents *target)
          -> base::expected<content::WebContents *, DaoToolError> {
        return target;
      },
      target);

  raw_page_tools->Execute(
      "send-command-destroys-owner", "get_page_info", target,
      session->committed_origin(), session->document_sequence_number(),
      resolver, base::DictValue(),
      base::BindOnce(
          [](int *count, DaoBrowserToolResult result) {
            ++*count;
            EXPECT_FALSE(result.ok);
            ASSERT_TRUE(result.error.has_value());
            EXPECT_EQ(DaoToolErrorCode::kToolCancelled, result.error->code);
          },
          &callback_count));
  devtools_client_->SetCommandCallbackForTesting(
      DaoDevToolsClient::CommandCallbackForTesting());

  EXPECT_FALSE(page_tools);
  EXPECT_EQ(1, command_count);
  EXPECT_EQ(1, callback_count);
  EXPECT_EQ(0u, devtools_client_->pending_command_count_for_testing());
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       KeyChordSynchronousSendMayDestroyOwnerExactlyOnce) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  content::WebContents *target =
      browser()->tab_strip_model()->GetActiveWebContents();
  auto session = MakeSessionForActiveTab();
  auto page_tools =
      std::make_unique<DaoPageTools>(devtools_client_.get(), &ui_delegate_);
  DaoPageTools *raw_page_tools = page_tools.get();
  int command_count = 0;
  int callback_count = 0;
  devtools_client_->SetCommandCallbackForTesting(base::BindRepeating(
      [](std::unique_ptr<DaoPageTools> *owner, int *count,
         const std::string &method) {
        if (method == "Input.dispatchKeyEvent") {
          ++*count;
          owner->reset();
        }
      },
      &page_tools, &command_count));
  auto resolver = base::BindRepeating(
      [](content::WebContents *target)
          -> base::expected<content::WebContents *, DaoToolError> {
        return target;
      },
      target);

  raw_page_tools->Execute(
      "key-chord-send-destroys-owner", "press_key_chord", target,
      session->committed_origin(), session->document_sequence_number(),
      resolver, base::DictValue().Set("keys", "ArrowLeft"),
      base::BindOnce(
          [](int *count, DaoBrowserToolResult result) {
            ++*count;
            EXPECT_FALSE(result.ok);
            ASSERT_TRUE(result.error.has_value());
            EXPECT_EQ(DaoToolErrorCode::kToolCancelled, result.error->code);
          },
          &callback_count));
  ASSERT_TRUE(base::test::RunUntil([&] { return !page_tools; }));
  devtools_client_->SetCommandCallbackForTesting(
      DaoDevToolsClient::CommandCallbackForTesting());

  EXPECT_FALSE(page_tools);
  EXPECT_EQ(1, command_count);
  EXPECT_EQ(1, callback_count);
  EXPECT_EQ(0u, devtools_client_->pending_command_count_for_testing());
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       PageToolsCancelReentrantExecuteIsRejected) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  content::WebContents *target =
      browser()->tab_strip_model()->GetActiveWebContents();
  ASSERT_TRUE(content::ExecJs(
      target,
      "const input=document.body.appendChild(document.createElement('input'));"
      "input.focus(); input.select=()=>new Promise(()=>{});"));
  auto session = MakeSessionForActiveTab();
  auto page_tools =
      std::make_unique<DaoPageTools>(devtools_client_.get(), &ui_delegate_);

  int outer_count = 0;
  int reentrant_count = 0;
  auto resolver = base::BindRepeating(
      [](base::WeakPtr<DaoBrowserAutomationSession> session)
          -> base::expected<content::WebContents *, DaoToolError> {
        if (!session) {
          return base::unexpected(MakeDaoToolError(
              DaoToolErrorCode::kTargetGone, "Session was destroyed."));
        }
        return session->ResolveEligibleTarget();
      },
      session->GetWeakPtr());
  page_tools->Execute(
      "page-tools-cancel-outer", "type_text", target,
      session->committed_origin(), session->document_sequence_number(),
      resolver, base::DictValue().Set("text", "outer").Set("clear", true),
      base::BindOnce(
          [](DaoPageTools *page_tools, content::WebContents *target,
             DaoBrowserAutomationSession *session,
             DaoPageTools::TargetResolver resolver, int *outer_count,
             int *reentrant_count, DaoBrowserToolResult result) {
            ++*outer_count;
            ASSERT_TRUE(result.error.has_value());
            page_tools->Execute(
                "page-tools-cancel-reentrant", "get_page_info", target,
                session->committed_origin(),
                session->document_sequence_number(), std::move(resolver),
                base::DictValue(),
                base::BindOnce(
                    [](int *count, DaoBrowserToolResult nested_result) {
                      ++*count;
                      ASSERT_TRUE(nested_result.error.has_value());
                      EXPECT_EQ(DaoToolErrorCode::kToolCancelled,
                                nested_result.error->code);
                    },
                    reentrant_count));
          },
          page_tools.get(), target, session.get(), resolver, &outer_count,
          &reentrant_count));

  page_tools->CancelAll(MakeDaoToolError(DaoToolErrorCode::kToolCancelled,
                                         "Cancelled by browser test."));

  EXPECT_EQ(1, outer_count);
  EXPECT_EQ(1, reentrant_count);
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       PageToolsCancelDrainMayDestroyOwner) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  content::WebContents *target =
      browser()->tab_strip_model()->GetActiveWebContents();
  ASSERT_TRUE(content::ExecJs(
      target,
      "const input=document.body.appendChild(document.createElement('input'));"
      "input.focus(); input.select=()=>new Promise(()=>{});"));
  auto session = MakeSessionForActiveTab();
  auto page_tools =
      std::make_unique<DaoPageTools>(devtools_client_.get(), &ui_delegate_);
  DaoPageTools *raw_page_tools = page_tools.get();
  auto resolver = base::BindRepeating(
      [](base::WeakPtr<DaoBrowserAutomationSession> session)
          -> base::expected<content::WebContents *, DaoToolError> {
        if (!session) {
          return base::unexpected(MakeDaoToolError(
              DaoToolErrorCode::kTargetGone, "Session was destroyed."));
        }
        return session->ResolveEligibleTarget();
      },
      session->GetWeakPtr());

  int first_count = 0;
  int second_count = 0;
  for (const auto &[request_id, count, destroy] :
       std::array<std::tuple<const char *, int *, bool>, 2>{
           std::tuple{"page-tools-destroy-a", &first_count, true},
           std::tuple{"page-tools-destroy-b", &second_count, false}}) {
    raw_page_tools->Execute(
        request_id, "type_text", target, session->committed_origin(),
        session->document_sequence_number(), resolver,
        base::DictValue().Set("text", request_id).Set("clear", true),
        base::BindOnce(
            [](std::unique_ptr<DaoPageTools> *owner, int *count, bool destroy,
               DaoBrowserToolResult result) {
              ++*count;
              ASSERT_TRUE(result.error.has_value());
              if (destroy) {
                owner->reset();
              }
            },
            &page_tools, count, destroy));
  }

  raw_page_tools->CancelAll(MakeDaoToolError(DaoToolErrorCode::kToolCancelled,
                                             "Cancelled by browser test."));

  EXPECT_FALSE(page_tools);
  EXPECT_EQ(1, first_count);
  EXPECT_EQ(1, second_count);
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       ExecutorCancelReentrantExecuteIsRejected) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  ASSERT_TRUE(content::ExecJs(
      browser()->tab_strip_model()->GetActiveWebContents(),
      "const input=document.body.appendChild(document.createElement('input'));"
      "input.focus(); input.select=()=>new Promise(()=>{});"));
  auto session = MakeSessionForActiveTab();
  auto local_executor = std::make_unique<DaoBrowserToolExecutor>(
      devtools_client_.get(), &ui_delegate_);

  int outer_count = 0;
  int reentrant_count = 0;
  DaoBrowserToolCall call;
  call.request_id = "executor-cancel-outer";
  call.name = "type_text";
  call.arguments = base::DictValue().Set("text", "outer").Set("clear", true);
  local_executor->Execute(
      session.get(), DaoToolClient::kMcp, std::move(call),
      base::BindOnce(
          [](DaoBrowserToolExecutor *executor,
             DaoBrowserAutomationSession *session, int *outer_count,
             int *reentrant_count, DaoBrowserToolResult result) {
            ++*outer_count;
            EXPECT_TRUE(result.error.has_value());
            DaoBrowserToolCall nested;
            nested.request_id = "executor-cancel-reentrant";
            nested.name = "get_page_info";
            executor->Execute(
                session, DaoToolClient::kMcp, std::move(nested),
                base::BindOnce(
                    [](int *count, DaoBrowserToolResult nested_result) {
                      ++*count;
                      ASSERT_TRUE(nested_result.error.has_value());
                      EXPECT_EQ(DaoToolErrorCode::kToolCancelled,
                                nested_result.error->code);
                    },
                    reentrant_count));
          },
          local_executor.get(), session.get(), &outer_count, &reentrant_count));

  local_executor->CancelAll(MakeDaoToolError(DaoToolErrorCode::kToolCancelled,
                                             "Cancelled by browser test."));

  EXPECT_EQ(1, outer_count);
  EXPECT_EQ(1, reentrant_count);
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       ExecutorCancelDrainMayDestroyOwnerWithMultiplePending) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  ASSERT_TRUE(content::ExecJs(
      browser()->tab_strip_model()->GetActiveWebContents(),
      "const input=document.body.appendChild(document.createElement('input'));"
      "input.focus(); input.select=()=>new Promise(()=>{});"));
  auto session = MakeSessionForActiveTab();
  auto local_executor = std::make_unique<DaoBrowserToolExecutor>(
      devtools_client_.get(), &ui_delegate_);
  DaoBrowserToolExecutor *raw_executor = local_executor.get();

  int first_count = 0;
  int second_count = 0;
  for (const auto &[request_id, count, destroy] :
       std::array<std::tuple<const char *, int *, bool>, 2>{
           std::tuple{"executor-destroy-a", &first_count, true},
           std::tuple{"executor-destroy-b", &second_count, false}}) {
    DaoBrowserToolCall call;
    call.request_id = request_id;
    call.name = "type_text";
    call.arguments =
        base::DictValue().Set("text", request_id).Set("clear", true);
    raw_executor->Execute(
        session.get(), DaoToolClient::kMcp, std::move(call),
        base::BindOnce(
            [](std::unique_ptr<DaoBrowserToolExecutor> *owner, int *count,
               bool destroy, DaoBrowserToolResult result) {
              ++*count;
              EXPECT_TRUE(result.error.has_value());
              if (destroy) {
                owner->reset();
              }
            },
            &local_executor, count, destroy));
  }

  raw_executor->CancelAll(MakeDaoToolError(DaoToolErrorCode::kToolCancelled,
                                           "Cancelled by browser test."));

  EXPECT_FALSE(local_executor);
  EXPECT_EQ(1, first_count);
  EXPECT_EQ(1, second_count);
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       DevToolsProtocolErrorIsTypedFailure) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  ASSERT_TRUE(devtools_client_->AttachTo(
      browser()->tab_strip_model()->GetActiveWebContents()));

  base::test::TestFuture<DaoDevToolsClient::CommandResult> future;
  devtools_client_->SendCommand("Dao.invalidMethod", base::DictValue(),
                                future.GetCallback());
  DaoDevToolsClient::CommandResult result = future.Take();

  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(DaoToolErrorCode::kInternalError, result.error().code);
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       AnimatedClickRevalidatesDomainAfterCursorMove) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();

  base::RunLoop cursor_ready;
  ui_delegate_.HoldNextCursorMove(cursor_ready.QuitClosure());
  DaoBrowserToolCall call;
  call.request_id = "animated-click-domain-revalidation";
  call.name = "agent_click";
  call.arguments = base::DictValue().Set("selector", "body");
  call.timeout = base::Seconds(5);
  base::test::TestFuture<DaoBrowserToolResult> future;
  executor_->Execute(session.get(), DaoToolClient::kMcp, std::move(call),
                     future.GetCallback());
  cursor_ready.Run();

  const GURL cross_domain_url =
      embedded_test_server()->GetURL("other.test", "/title1.html");
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), cross_domain_url));

  DaoBrowserToolResult result = future.Take();
  ASSERT_FALSE(result.ok);
  ASSERT_TRUE(result.error.has_value());
  EXPECT_EQ(DaoToolErrorCode::kTargetForbidden, result.error->code);
  EXPECT_EQ(1, ui_delegate_.cancel_cursor_count());
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       NewOperationSnapshotsCompletedReplacementDocument) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), second_url()));

  DaoBrowserToolResult script_result = Execute(
      session.get(), "execute_script",
      base::DictValue().Set(
          "code", "document.body.dataset.daoOperationSnapshot='replacement';"
                  "'replacement'"));

  ASSERT_TRUE(script_result.ok);
  EXPECT_EQ(
      "replacement",
      content::EvalJs(browser()->tab_strip_model()->GetActiveWebContents(),
                      "document.body.dataset.daoOperationSnapshot")
          .ExtractString());

  DaoBrowserToolResult highlight_result =
      Execute(session.get(), "highlight_element",
              base::DictValue().Set("selector", "body"));
  EXPECT_TRUE(highlight_result.ok);
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       NewOperationSnapshotsCompletedCrossOriginDocument) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();
  const GURL replacement =
      embedded_test_server()->GetURL("other.test", "/title1.html");
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), replacement));

  DaoBrowserToolResult result = Execute(
      session.get(), "execute_script",
      base::DictValue().Set(
          "code", "document.body.dataset.daoOperationSnapshot='cross-origin';"
                  "'cross-origin'"));

  ASSERT_TRUE(result.ok);
  EXPECT_EQ(
      "cross-origin",
      content::EvalJs(browser()->tab_strip_model()->GetActiveWebContents(),
                      "document.body.dataset.daoOperationSnapshot")
          .ExtractString());
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       AnimatedClickRejectsReplacementDocument) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();

  base::RunLoop cursor_ready;
  ui_delegate_.HoldNextCursorMove(cursor_ready.QuitClosure());
  DaoBrowserToolCall call;
  call.request_id = "animated-click-document-revalidation";
  call.name = "agent_click";
  call.arguments = base::DictValue().Set("selector", "body");
  call.timeout = base::Seconds(5);
  base::test::TestFuture<DaoBrowserToolResult> future;
  executor_->Execute(session.get(), DaoToolClient::kMcp, std::move(call),
                     future.GetCallback());
  cursor_ready.Run();

  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), second_url()));

  DaoBrowserToolResult result = future.Take();
  ASSERT_FALSE(result.ok);
  ASSERT_TRUE(result.error.has_value());
  EXPECT_EQ(DaoToolErrorCode::kTargetForbidden, result.error->code);
  EXPECT_EQ(1, ui_delegate_.cancel_cursor_count());
}

IN_PROC_BROWSER_TEST_F(
    DaoMcpPageToolsBrowserTest,
    AnimatedClickRevalidatesAuthorizedWindowAfterCursorMove) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();
  TabListInterface *source_tabs = TabListInterface::From(browser());
  ASSERT_NE(nullptr, source_tabs);
  tabs::TabInterface *target_tab = source_tabs->GetActiveTab();
  ASSERT_NE(nullptr, target_tab);
  const tabs::TabHandle target_handle = target_tab->GetHandle();
  chrome::AddTabAt(browser(), GURL("about:blank"), 1, false);

  base::RunLoop cursor_ready;
  ui_delegate_.HoldNextCursorMove(cursor_ready.QuitClosure());
  DaoBrowserToolCall call;
  call.request_id = "animated-click-window-revalidation";
  call.name = "agent_click";
  call.arguments = base::DictValue().Set("selector", "body");
  call.timeout = base::Seconds(5);
  base::test::TestFuture<DaoBrowserToolResult> future;
  executor_->Execute(session.get(), DaoToolClient::kMcp, std::move(call),
                     future.GetCallback());
  cursor_ready.Run();

  BrowserWindowInterface* destination = CreateBrowser(browser()->GetProfile());
  source_tabs->MoveTabToWindow(target_handle, destination->GetSessionID(), 0);
  ui_delegate_.CompletePendingCursorMove(true);

  DaoBrowserToolResult result = future.Take();
  ASSERT_FALSE(result.ok);
  ASSERT_TRUE(result.error.has_value());
  EXPECT_EQ(DaoToolErrorCode::kTargetGone, result.error->code);
  EXPECT_EQ(1, ui_delegate_.cancel_cursor_count());
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       TypeTextRevalidatesAuthorizedWindowBeforeInsert) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();
  content::WebContents *target = session->ResolveTarget().value();
  ASSERT_TRUE(content::EvalJs(target, R"(
    (() => {
      document.body.innerHTML = '<input id="target" value="original">';
      const input = document.querySelector('#target');
      input.focus();
      input.select = () => new Promise(resolve => {
        window.__dao_select_started__ = true;
        window.__dao_complete_select__ = () => {
          HTMLInputElement.prototype.select.call(input);
          resolve();
        };
      });
      return true;
    })()
  )")
                  .ExtractBool());

  TabListInterface *source_tabs = TabListInterface::From(browser());
  ASSERT_NE(nullptr, source_tabs);
  tabs::TabInterface *target_tab = source_tabs->GetActiveTab();
  ASSERT_NE(nullptr, target_tab);
  const tabs::TabHandle target_handle = target_tab->GetHandle();
  chrome::AddTabAt(browser(), GURL("about:blank"), 1, false);

  DaoBrowserToolCall call;
  call.request_id = "type-text-window-revalidation";
  call.name = "type_text";
  call.arguments =
      base::DictValue().Set("text", "replacement").Set("clear", true);
  call.timeout = base::Seconds(5);
  base::test::TestFuture<DaoBrowserToolResult> future;
  executor_->Execute(session.get(), DaoToolClient::kMcp, std::move(call),
                     future.GetCallback());
  ASSERT_TRUE(base::test::RunUntil([&]() {
    return content::EvalJs(target, "!!window.__dao_select_started__")
        .ExtractBool();
  }));

  BrowserWindowInterface* destination = CreateBrowser(browser()->GetProfile());
  source_tabs->MoveTabToWindow(target_handle, destination->GetSessionID(), 0);
  ASSERT_TRUE(content::EvalJs(target, "window.__dao_complete_select__(); true")
                  .ExtractBool());

  DaoBrowserToolResult result = future.Take();
  ASSERT_FALSE(result.ok);
  ASSERT_TRUE(result.error.has_value());
  EXPECT_EQ(DaoToolErrorCode::kTargetGone, result.error->code);
  EXPECT_EQ("original",
            content::EvalJs(target, "document.querySelector('#target').value")
                .ExtractString());
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       TypeTextRejectsReplacementDocumentBeforeInsert) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();
  content::WebContents *target = session->ResolveTarget().value();
  ASSERT_TRUE(content::EvalJs(target, R"(
    (() => {
      document.body.innerHTML = '<input id="target" value="original">';
      const input = document.querySelector('#target');
      input.focus();
      input.select = () => new Promise(() => {
        window.__dao_select_started__ = true;
      });
      return true;
    })()
  )")
                  .ExtractBool());

  DaoBrowserToolCall call;
  call.request_id = "type-text-document-revalidation";
  call.name = "type_text";
  call.arguments =
      base::DictValue().Set("text", "replacement").Set("clear", true);
  call.timeout = base::Seconds(5);
  base::test::TestFuture<DaoBrowserToolResult> future;
  executor_->Execute(session.get(), DaoToolClient::kMcp, std::move(call),
                     future.GetCallback());
  ASSERT_TRUE(base::test::RunUntil([&]() {
    return content::EvalJs(target, "!!window.__dao_select_started__")
        .ExtractBool();
  }));

  ASSERT_TRUE(ui_test_utils::NavigateToURL(
      browser(),
      embedded_test_server()->GetURL("/textinput/focus_input_on_load.html")));

  DaoBrowserToolResult result = future.Take();
  ASSERT_FALSE(result.ok);
  ASSERT_TRUE(result.error.has_value());
  EXPECT_EQ(
      "",
      content::EvalJs(target, "document.activeElement.value").ExtractString());
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       TypeTextRuntimeExceptionStopsInsert) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();
  content::WebContents *target = session->ResolveTarget().value();
  ASSERT_TRUE(content::EvalJs(target, R"(
    (() => {
      document.body.innerHTML = '<input id="target" value="original">';
      const input = document.querySelector('#target');
      input.focus();
      input.select = () => {
        throw new Error('selection failed');
      };
      return true;
    })()
  )")
                  .ExtractBool());

  DaoBrowserToolResult result =
      Execute(session.get(), "type_text",
              base::DictValue().Set("text", "replacement").Set("clear", true));

  ASSERT_FALSE(result.ok);
  ASSERT_TRUE(result.error.has_value());
  EXPECT_EQ(DaoToolErrorCode::kInternalError, result.error->code);
  EXPECT_EQ("original",
            content::EvalJs(target, "document.querySelector('#target').value")
                .ExtractString());
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       HighlightRuntimeExceptionIsTypedFailure) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();
  content::WebContents *target = session->ResolveTarget().value();
  ASSERT_TRUE(content::EvalJs(target, R"(
    (() => {
      window.__dao_agent__ = {
        cleanupAttempts: 0,
        showHighlight() {
          throw new Error('highlight failed');
        },
        clearHighlight() {
          this.cleanupAttempts++;
          return true;
        },
        hasHighlight() {
          return false;
        },
      };
      return true;
    })()
  )")
                  .ExtractBool());

  DaoBrowserToolResult result =
      Execute(session.get(), "highlight_element",
              base::DictValue().Set("selector", "body"));

  ASSERT_FALSE(result.ok);
  ASSERT_TRUE(result.error.has_value());
  EXPECT_EQ(DaoToolErrorCode::kInternalError, result.error->code);
  EXPECT_TRUE(base::test::RunUntil([&]() {
    return content::EvalJs(target, "window.__dao_agent__.cleanupAttempts >= 1")
        .ExtractBool();
  }));
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       KeyChordUsesTrustedEventsAndDefaultEditing) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();
  content::WebContents* target = session->ResolveTarget().value();
  ASSERT_TRUE(content::ExecJs(target, R"(
    document.body.innerHTML = '<form><input id="first"><input id="second">' +
        '<button type="submit">Submit</button></form>';
    window.submitted = 0;
    window.keys = [];
    document.querySelector('form').onsubmit = e => { e.preventDefault(); ++window.submitted; };
    document.addEventListener('keydown', e => window.keys.push(e.isTrusted));
    document.body.dispatchEvent = () => { throw new Error('synthetic dispatch'); };
    document.getElementById('first').focus();
  )"));
  for (const char* chord : {"a", "shift+b", "Backspace", "Tab"}) {
    auto result = Execute(session.get(), "press_key_chord",
                          base::DictValue().Set("keys", chord));
    ASSERT_TRUE(result.ok) << result.error->message;
  }
  EXPECT_EQ("a",
            content::EvalJs(target, "document.getElementById('first').value"));
  EXPECT_EQ("second", content::EvalJs(target, "document.activeElement.id"));
  EXPECT_TRUE(Execute(session.get(), "press_key_chord",
                      base::DictValue().Set("keys", "shift+Tab"))
                  .ok);
  EXPECT_EQ("first", content::EvalJs(target, "document.activeElement.id"));
#if BUILDFLAG(IS_MAC)
  const char* select_all = "cmd+a";
#else
  const char* select_all = "ctrl+a";
#endif
  EXPECT_TRUE(Execute(session.get(), "press_key_chord",
                      base::DictValue().Set("keys", select_all))
                  .ok);
  EXPECT_TRUE(Execute(session.get(), "press_key_chord",
                      base::DictValue().Set("keys", "Backspace"))
                  .ok);
  EXPECT_EQ("",
            content::EvalJs(target, "document.getElementById('first').value"));
  EXPECT_TRUE(Execute(session.get(), "press_key_chord",
                      base::DictValue().Set("keys", "Enter"))
                  .ok);
  EXPECT_EQ(1, content::EvalJs(target, "window.submitted"));
  EXPECT_TRUE(
      content::EvalJs(target, "window.keys.every(Boolean)").ExtractBool());
  EXPECT_FALSE(Execute(session.get(), "press_key_chord",
                       base::DictValue().Set("keys", "bad+Enter"))
                   .ok);
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       KeyChordReleasesKeyAfterCancellation) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();
  content::WebContents* target = session->ResolveTarget().value();
  ASSERT_TRUE(content::ExecJs(target, R"(
    document.body.innerHTML = '<input id="field">';
    window.keyEvents = [];
    field.focus();
    field.onkeydown = e => {
      e.preventDefault();
      keyEvents.push('down');
      domAutomationController.send('keydown');
      const deadline = performance.now() + 1000;
      while (performance.now() < deadline) {}
    };
    field.onkeyup = () => keyEvents.push('up');
  )"));
  content::DOMMessageQueue messages(target);
  DaoBrowserToolCall call;
  call.request_id = "cancel-key-chord";
  call.name = "press_key_chord";
  call.arguments = base::DictValue().Set("keys", "ArrowDown");
  call.timeout = base::Seconds(5);
  base::test::TestFuture<DaoBrowserToolResult> future;
  executor_->Execute(session.get(), DaoToolClient::kMcp, std::move(call),
                     future.GetCallback());
  std::string message;
  ASSERT_TRUE(messages.WaitForMessage(&message));
  ASSERT_EQ("\"keydown\"", message);
  executor_->Cancel("cancel-key-chord");
  auto result = future.Take();
  ASSERT_TRUE(result.error);
  EXPECT_EQ(DaoToolErrorCode::kToolCancelled, result.error->code);
  EXPECT_EQ("down,up", content::EvalJs(target, R"(
    new Promise(resolve => setTimeout(() => resolve(keyEvents.join(',')), 100))
  )"));
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       KeyChordPreservesShortcutCaseAndExplicitShift) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();
  content::WebContents* target = session->ResolveTarget().value();
  ASSERT_TRUE(content::ExecJs(target, R"(
    document.body.innerHTML = '<input id="field" value="abc">';
    window.field = document.getElementById('field');
    window.keys = [];
    window.field.onkeydown = e => window.keys.push({
      key: e.key, shift: e.shiftKey, trusted: e.isTrusted
    });
    window.field.focus();
  )"));
#if BUILDFLAG(IS_MAC)
  const std::array<const char*, 2> select_all = {"cmd+a", "Cmd+A"};
  const char* shifted_shortcut = "Cmd+Shift+A";
#else
  const std::array<const char*, 2> select_all = {"ctrl+a", "Ctrl+A"};
  const char* shifted_shortcut = "Ctrl+Shift+A";
#endif
  for (const char* chord : select_all) {
    SCOPED_TRACE(chord);
    ASSERT_TRUE(content::ExecJs(target, R"(
      window.field.setSelectionRange(1, 1);
      window.keys = [];
    )"));
    auto result = Execute(session.get(), "press_key_chord",
                          base::DictValue().Set("keys", chord));
    ASSERT_TRUE(result.ok) << result.error->message;
    EXPECT_TRUE(content::EvalJs(target, R"(
      window.field.selectionStart === 0 && window.field.selectionEnd === 3 &&
      window.keys.length === 1 && window.keys[0].key === 'a' &&
      !window.keys[0].shift && window.keys[0].trusted
    )")
                    .ExtractBool());
  }
  ASSERT_TRUE(content::ExecJs(target, "window.keys = [];"));
  auto shifted = Execute(session.get(), "press_key_chord",
                         base::DictValue().Set("keys", shifted_shortcut));
  ASSERT_TRUE(shifted.ok) << shifted.error->message;
  EXPECT_TRUE(content::EvalJs(target, R"(
    window.keys.length === 1 && window.keys[0].key === 'A' &&
    window.keys[0].shift && window.keys[0].trusted
  )")
                  .ExtractBool());

  for (const char* chord : {"A", "shift+a"}) {
    SCOPED_TRACE(chord);
    ASSERT_TRUE(content::ExecJs(target, R"(
      window.field.value = '';
      window.keys = [];
    )"));
    auto result = Execute(session.get(), "press_key_chord",
                          base::DictValue().Set("keys", chord));
    ASSERT_TRUE(result.ok) << result.error->message;
    EXPECT_EQ("A", content::EvalJs(target, "window.field.value"));
    EXPECT_TRUE(content::EvalJs(target, R"(
      window.keys.length === 1 && window.keys[0].key === 'A' &&
      window.keys[0].shift && window.keys[0].trusted
    )")
                    .ExtractBool());
  }
}

#if BUILDFLAG(IS_MAC)
IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       KeyChordUsesMacLineEditingCommands) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();
  content::WebContents* target = session->ResolveTarget().value();
  ASSERT_TRUE(content::ExecJs(target, R"(
    document.body.innerHTML = '<textarea id="field"></textarea>';
    window.field = document.getElementById('field');
    window.field.value = 'first\nsecond';
    window.keys = [];
    window.field.onkeydown = e => window.keys.push(e.isTrusted);
    window.field.focus();
  )"));
  const std::array<std::tuple<const char*, int, int>, 8> movements = {{
      {"Cmd+ArrowLeft", 6, 6},
      {"Cmd+ArrowRight", 12, 12},
      {"Cmd+Shift+ArrowLeft", 6, 9},
      {"Cmd+Shift+ArrowRight", 9, 12},
      {"Cmd+ArrowUp", 0, 0},
      {"Cmd+ArrowDown", 12, 12},
      {"Cmd+Shift+ArrowUp", 0, 9},
      {"Cmd+Shift+ArrowDown", 9, 12},
  }};
  for (const auto& [chord, start, end] : movements) {
    SCOPED_TRACE(chord);
    ASSERT_TRUE(
        content::ExecJs(target, "window.field.setSelectionRange(9, 9);"));
    auto result = Execute(session.get(), "press_key_chord",
                          base::DictValue().Set("keys", chord));
    ASSERT_TRUE(result.ok) << result.error->message;
    EXPECT_EQ(start, content::EvalJs(target, "window.field.selectionStart"));
    EXPECT_EQ(end, content::EvalJs(target, "window.field.selectionEnd"));
    EXPECT_EQ("first\nsecond", content::EvalJs(target, "window.field.value"));
  }
  ASSERT_TRUE(content::ExecJs(target, R"(
    window.field.setSelectionRange(9, 9);
    window.inputs = [];
    window.field.oninput = e => window.inputs.push(e.isTrusted);
  )"));
  auto deleted = Execute(session.get(), "press_key_chord",
                         base::DictValue().Set("keys", "Cmd+Backspace"));
  ASSERT_TRUE(deleted.ok) << deleted.error->message;
  EXPECT_EQ("first\nond", content::EvalJs(target, "window.field.value"));
  EXPECT_EQ(6, content::EvalJs(target, "window.field.selectionStart"));
  EXPECT_EQ(6, content::EvalJs(target, "window.field.selectionEnd"));
  EXPECT_TRUE(content::EvalJs(target, R"(
    window.keys.length === 9 && window.keys.every(Boolean) &&
    window.inputs.length === 1 && window.inputs[0]
  )")
                  .ExtractBool());
  auto undone = Execute(session.get(), "press_key_chord",
                        base::DictValue().Set("keys", "Cmd+Z"));
  ASSERT_TRUE(undone.ok) << undone.error->message;
  EXPECT_EQ("first\nsecond", content::EvalJs(target, "window.field.value"));
  auto redone = Execute(session.get(), "press_key_chord",
                        base::DictValue().Set("keys", "Cmd+Shift+Z"));
  ASSERT_TRUE(redone.ok) << redone.error->message;
  EXPECT_EQ("first\nond", content::EvalJs(target, "window.field.value"));
}
#endif

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       ScriptCancellationAllowsRequestIdReuse) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();
  content::WebContents* target = session->ResolveTarget().value();
  ASSERT_TRUE(content::ExecJs(target, "window.executions = 0;"));
  auto run = [&](std::string code,
                 base::test::TestFuture<DaoBrowserToolResult>& result) {
    DaoBrowserToolCall call;
    call.request_id = "reused-id";
    call.name = "execute_script";
    call.arguments.Set("code", std::move(code));
    executor_->Execute(session.get(), DaoToolClient::kMcp, std::move(call),
                       result.GetCallback());
  };
  base::test::TestFuture<DaoBrowserToolResult> first;
  run("document.title", first);
  executor_->Cancel("reused-id");
  ASSERT_FALSE(first.Get().ok);
  base::test::TestFuture<DaoBrowserToolResult> next;
  run("++window.executions", next);
  ASSERT_TRUE(next.Get().ok);
  EXPECT_EQ(1, content::EvalJs(target, "window.executions"));
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       ScriptSyntaxErrorsPreserveClassificationAndUnlock) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();
  content::WebContents* target = session->ResolveTarget().value();
  ASSERT_TRUE(Execute(session.get(), "execute_script",
                      base::DictValue().Set(
                          "code", "const daoScriptLocal = 1; daoScriptLocal"))
                  .ok);

  for (const char* code : {"const daoScriptLocal = 2; daoScriptLocal",
                          "return 1", "await Promise.resolve(1)"}) {
    SCOPED_TRACE(code);
    DaoBrowserToolResult result =
        Execute(session.get(), "execute_script",
                base::DictValue().Set("code", code).Set("lock_tab", true));
    ASSERT_FALSE(result.ok);
    ASSERT_TRUE(result.error);
    EXPECT_EQ(DaoToolErrorCode::kInternalError, result.error->code);
    EXPECT_FALSE(result.error->retryable);
    EXPECT_NE(std::string::npos, result.error->message.find("SyntaxError"));
    EXPECT_FALSE(DaoAgentLockTabHelper::IsLocked(target));
  }
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       ScriptIifeDeclarationsCanBeRepeated) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();
  for (int iteration = 0; iteration < 2; ++iteration) {
    DaoBrowserToolResult result =
        Execute(session.get(), "execute_script",
                base::DictValue().Set(
                    "code", "(() => { const value = 42; return {value}; })()"));
    ASSERT_TRUE(result.ok) << result.error->message;
    EXPECT_EQ(R"({"value":42})", *result.data.GetDict().FindString("result"));
  }
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       ScriptRuntimeExceptionIsTypedFailureAndUnlocks) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();
  content::WebContents *target = session->ResolveTarget().value();

  for (const char* code : {"throw new Error('script failed')",
                          "JSON.parse('not json')",
                          "throw new SyntaxError('script failed')"}) {
    SCOPED_TRACE(code);
    ASSERT_TRUE(content::ExecJs(target, "window.daoRuntimeStarted = false"));
    DaoBrowserToolResult result =
        Execute(session.get(), "execute_script",
                base::DictValue()
                    .Set("code", std::string("window.daoRuntimeStarted = true; ") +
                                     code)
                    .Set("lock_tab", true));

    ASSERT_FALSE(result.ok);
    ASSERT_TRUE(result.error.has_value());
    EXPECT_EQ(DaoToolErrorCode::kInternalError, result.error->code);
    EXPECT_FALSE(result.error->retryable);
    EXPECT_FALSE(result.error->message.empty());
    EXPECT_FALSE(DaoAgentLockTabHelper::IsLocked(target));
    EXPECT_EQ(true, content::EvalJs(target, "window.daoRuntimeStarted"));
  }
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       CursorTimeoutCancelsVisualState) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();

  base::RunLoop cursor_ready;
  ui_delegate_.HoldNextCursorMove(cursor_ready.QuitClosure());
  DaoBrowserToolCall call;
  call.request_id = "cursor-timeout-cleanup";
  call.name = "move_cursor";
  call.arguments = base::DictValue().Set("x", 10).Set("y", 20);
  call.timeout = base::Milliseconds(1);
  base::test::TestFuture<DaoBrowserToolResult> future;
  executor_->Execute(session.get(), DaoToolClient::kMcp, std::move(call),
                     future.GetCallback());
  cursor_ready.Run();

  DaoBrowserToolResult result = future.Take();
  ASSERT_FALSE(result.ok);
  ASSERT_TRUE(result.error.has_value());
  EXPECT_EQ(DaoToolErrorCode::kToolTimeout, result.error->code);
  EXPECT_EQ(1, ui_delegate_.cancel_cursor_count());
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       SessionTeardownClearsSuccessfulCursor) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();

  DaoBrowserToolResult result =
      Execute(session.get(), "move_cursor",
              base::DictValue().Set("x", 10).Set("y", 20));

  ASSERT_TRUE(result.ok);
  EXPECT_EQ(0, ui_delegate_.cancel_cursor_count());
  executor_->ClearSessionState(nullptr);
  EXPECT_EQ(1, ui_delegate_.cancel_cursor_count());
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       NullSessionTeardownClearsPersistentHighlight) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();
  content::WebContents *target = session->ResolveTarget().value();

  DaoBrowserToolResult result =
      Execute(session.get(), "highlight_element",
              base::DictValue().Set("selector", "body"));

  ASSERT_TRUE(result.ok);
  EXPECT_TRUE(content::EvalJs(target, "window.__dao_agent__ && "
                                      "window.__dao_agent__.hasHighlight()")
                  .ExtractBool());
  executor_->ClearSessionState(nullptr);
  EXPECT_TRUE(base::test::RunUntil([&]() {
    return !content::EvalJs(target, "window.__dao_agent__ && "
                                    "window.__dao_agent__.hasHighlight()")
                .ExtractBool();
  }));
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       OldCleanupDoesNotClearNewHighlight) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();
  content::WebContents *target = session->ResolveTarget().value();
  ASSERT_TRUE(Execute(session.get(), "highlight_element",
                      base::DictValue().Set("selector", "body"))
                  .ok);

  executor_->ClearSessionState(nullptr);
  ASSERT_TRUE(Execute(session.get(), "highlight_element",
                      base::DictValue().Set("selector", "body"))
                  .ok);
  base::RunLoop settle;
  base::OneShotTimer timer;
  timer.Start(FROM_HERE, base::Milliseconds(250), settle.QuitClosure());
  settle.Run();

  EXPECT_TRUE(content::EvalJs(target, "window.__dao_agent__ && "
                                      "window.__dao_agent__.hasHighlight()")
                  .ExtractBool());
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       HighlightCleanupRetriesRuntimeException) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();
  content::WebContents *target = session->ResolveTarget().value();
  ASSERT_TRUE(Execute(session.get(), "highlight_element",
                      base::DictValue().Set("selector", "body"))
                  .ok);
  ASSERT_TRUE(content::EvalJs(target, R"(
    (() => {
      const original = window.__dao_agent__.clearHighlight.bind(
          window.__dao_agent__);
      window.__dao_cleanup_attempts__ = 0;
      window.__dao_cleanup_first_attempt__ = 0;
      window.__dao_agent__.clearHighlight = generation => {
        window.__dao_cleanup_attempts__++;
        if (window.__dao_cleanup_attempts__ === 1) {
          window.__dao_cleanup_first_attempt__ = performance.now();
          throw new Error('fail the first cleanup attempt');
        }
        if (performance.now() - window.__dao_cleanup_first_attempt__ < 25) {
          throw new Error('retry happened before the cleanup queue delay');
        }
        return original(generation);
      };
      return true;
    })()
  )")
                  .ExtractBool());

  executor_->ClearSessionState(nullptr);

  EXPECT_TRUE(base::test::RunUntil([&]() {
    return content::EvalJs(target, "window.__dao_cleanup_attempts__ >= 2 && "
                                   "!window.__dao_agent__.hasHighlight()")
        .ExtractBool();
  }));
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       AnimatedClickQueuesRuntimeExceptionHighlightCleanup) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();
  content::WebContents *target = session->ResolveTarget().value();
  ASSERT_TRUE(content::EvalJs(target, R"(
    (() => {
      window.__dao_agent__ = {
        visible: false,
        generation: '',
        clearAttempts: 0,
        showHighlight(selector, generation) {
          if (!document.querySelector(selector)) {
            return false;
          }
          this.visible = true;
          this.generation = generation;
          return true;
        },
        clearHighlight(generation) {
          this.clearAttempts++;
          if (this.clearAttempts === 1) {
            throw new Error('fail the inline cleanup attempt');
          }
          if (!generation || generation === this.generation) {
            this.visible = false;
            this.generation = '';
          }
          return true;
        },
        hasHighlight() {
          return this.visible;
        },
      };
      return true;
    })()
  )")
                  .ExtractBool());

  DaoBrowserToolCall call;
  call.request_id = "animated-click-runtime-cleanup";
  call.name = "agent_click";
  call.arguments = base::DictValue().Set("selector", "body");
  call.timeout = base::Seconds(5);
  int callback_count = 0;
  std::optional<DaoBrowserToolResult> callback_result;
  base::RunLoop result_loop;
  executor_->Execute(
      session.get(), DaoToolClient::kMcp, std::move(call),
      base::BindOnce(
          [](int *count, std::optional<DaoBrowserToolResult> *result,
             base::OnceClosure quit, DaoBrowserToolResult value) {
            ++*count;
            *result = std::move(value);
            std::move(quit).Run();
          },
          &callback_count, &callback_result, result_loop.QuitClosure()));
  result_loop.Run();

  ASSERT_TRUE(callback_result.has_value());
  ASSERT_TRUE(callback_result->ok);
  ASSERT_TRUE(callback_result->data.is_dict());
  EXPECT_TRUE(
      callback_result->data.GetDict().FindBool("success").value_or(false));

  base::RunLoop cleanup_loop;
  base::OneShotTimer timer;
  timer.Start(FROM_HERE, base::Milliseconds(250), cleanup_loop.QuitClosure());
  cleanup_loop.Run();

  EXPECT_EQ(1, callback_count);
  EXPECT_GE(content::EvalJs(target, "window.__dao_agent__.clearAttempts")
                .ExtractInt(),
            2);
  EXPECT_FALSE(content::EvalJs(target, "window.__dao_agent__.hasHighlight()")
                   .ExtractBool());
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       ExecutorDestructionFinishesHighlightCleanup) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();
  content::WebContents *target = session->ResolveTarget().value();
  ASSERT_TRUE(Execute(session.get(), "highlight_element",
                      base::DictValue().Set("selector", "body"))
                  .ok);
  ASSERT_TRUE(content::EvalJs(target, R"(
    (() => {
      const original = window.__dao_agent__.clearHighlight.bind(
          window.__dao_agent__);
      window.__dao_cleanup_attempts__ = 0;
      window.__dao_cleanup_first_attempt__ = 0;
      window.__dao_agent__.clearHighlight = generation => {
        window.__dao_cleanup_attempts__++;
        if (window.__dao_cleanup_attempts__ === 1) {
          window.__dao_cleanup_first_attempt__ = performance.now();
          throw new Error('fail the first cleanup attempt');
        }
        if (performance.now() - window.__dao_cleanup_first_attempt__ < 25) {
          throw new Error('retry happened before the cleanup queue delay');
        }
        return original(generation);
      };
      return true;
    })()
  )")
                  .ExtractBool());

  executor_.reset();

  EXPECT_TRUE(base::test::RunUntil([&]() {
    return content::EvalJs(target, "window.__dao_cleanup_attempts__ >= 2 && "
                                   "!window.__dao_agent__.hasHighlight()")
        .ExtractBool();
  }));
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       HighlightGenerationIsUniqueAcrossExecutors) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();
  content::WebContents *target = session->ResolveTarget().value();
  ASSERT_TRUE(content::EvalJs(target, R"(
    (() => {
      window.__dao_agent__ = {
        visible: false,
        generations: [],
        showHighlight(selector, generation) {
          this.visible = true;
          this.generations.push(generation);
          return true;
        },
        clearHighlight(generation) {
          if (!generation ||
              generation === this.generations[this.generations.length - 1]) {
            this.visible = false;
          }
          return true;
        },
        hasHighlight() {
          return this.visible;
        },
      };
      return true;
    })()
  )")
                  .ExtractBool());
  ASSERT_TRUE(Execute(session.get(), "highlight_element",
                      base::DictValue().Set("selector", "body"))
                  .ok);

  executor_.reset();
  executor_ = std::make_unique<DaoBrowserToolExecutor>(devtools_client_.get(),
                                                       &ui_delegate_);
  ASSERT_TRUE(Execute(session.get(), "highlight_element",
                      base::DictValue().Set("selector", "body"))
                  .ok);

  EXPECT_TRUE(content::EvalJs(target,
                              "window.__dao_agent__.generations.length >= 2 && "
                              "window.__dao_agent__.generations[0] !== "
                              "window.__dao_agent__.generations[1]")
                  .ExtractBool());
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       DeadlineUnlocksAndDiscardsLateCdpCompletion) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();
  content::WebContents *target = session->ResolveTarget().value();

  DaoBrowserToolCall call;
  call.request_id = "deadline-lock-cleanup";
  call.name = "execute_script";
  call.arguments =
      base::DictValue()
          .Set("code", "(() => { const end = Date.now() + 250; "
                       "while (Date.now() < end) {} return 'late'; })()")
          .Set("lock_tab", true);
  call.timeout = base::Milliseconds(1);
  int callback_count = 0;
  std::optional<DaoBrowserToolResult> callback_result;
  base::RunLoop result_loop;
  executor_->Execute(
      session.get(), DaoToolClient::kMcp, std::move(call),
      base::BindOnce(
          [](int *count, std::optional<DaoBrowserToolResult> *result,
             base::OnceClosure quit, DaoBrowserToolResult value) {
            ++*count;
            *result = std::move(value);
            std::move(quit).Run();
          },
          &callback_count, &callback_result, result_loop.QuitClosure()));
  EXPECT_TRUE(DaoAgentLockTabHelper::IsLocked(target));
  result_loop.Run();

  ASSERT_TRUE(callback_result.has_value());
  ASSERT_FALSE(callback_result->ok);
  ASSERT_TRUE(callback_result->error.has_value());
  EXPECT_EQ(DaoToolErrorCode::kToolTimeout, callback_result->error->code);
  EXPECT_FALSE(DaoAgentLockTabHelper::IsLocked(target));

  base::RunLoop late_response_loop;
  base::OneShotTimer timer;
  timer.Start(FROM_HERE, base::Milliseconds(400),
              late_response_loop.QuitClosure());
  late_response_loop.Run();
  EXPECT_EQ(1, callback_count);
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       ExecutorDestructionCancelsAndUnlocksExactlyOnce) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  auto session = MakeSessionForActiveTab();
  content::WebContents *target = session->ResolveTarget().value();

  DaoBrowserToolCall call;
  call.request_id = "executor-destruction-cleanup";
  call.name = "execute_script";
  call.arguments =
      base::DictValue()
          .Set("code", "(() => { const end = Date.now() + 250; "
                       "while (Date.now() < end) {} return 'late'; })()")
          .Set("lock_tab", true);
  call.timeout = base::Seconds(5);
  int callback_count = 0;
  std::optional<DaoToolErrorCode> error_code;
  executor_->Execute(session.get(), DaoToolClient::kMcp, std::move(call),
                     base::BindOnce(
                         [](int *count, std::optional<DaoToolErrorCode> *code,
                            DaoBrowserToolResult result) {
                           ++*count;
                           if (result.error) {
                             *code = result.error->code;
                           }
                         },
                         &callback_count, &error_code));
  EXPECT_TRUE(DaoAgentLockTabHelper::IsLocked(target));

  executor_.reset();

  EXPECT_EQ(1, callback_count);
  ASSERT_TRUE(error_code.has_value());
  EXPECT_EQ(DaoToolErrorCode::kToolCancelled, *error_code);
  EXPECT_FALSE(DaoAgentLockTabHelper::IsLocked(target));
}

using DaoMcpPeerLeaseTest = DaoMcpPageToolsBrowserTest;

IN_PROC_BROWSER_TEST_F(DaoMcpPeerLeaseTest,
                       ExternalLeaseBlocksDaoAgentUntilReleased) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  content::WebContents *agent_contents = LoadAgentWebUi();
  DaoAgentLeaseManager *leases =
      DaoAgentLeaseManager::GetForProfile(browser()->GetProfile());
  ASSERT_NE(nullptr, leases);
  auto external =
      leases->TryAcquire({DaoToolClient::kMcp, "external-test", "Codex"});
  ASSERT_TRUE(external.has_value());

  const std::string blocked_turn_id =
      CallAgentNativeField(agent_contents, "beginAgentTurn", "turnId");
  ASSERT_FALSE(blocked_turn_id.empty());
  EXPECT_EQ("AGENT_CONTROL_BUSY",
            CallAgentNativeField(agent_contents, "getPageInfo", "code"));
  EXPECT_EQ("true",
            CallAgentNativeField(agent_contents, "getPageInfo", "retryable"));
  EXPECT_EQ(l10n_util::GetStringUTF8(IDS_DAO_MCP_CONTROL_BUSY),
            CallAgentNativeField(agent_contents, "getPageInfo", "error"));
  EXPECT_EQ("AGENT_CONTROL_BUSY",
            CallAgentNativeField(
                agent_contents, "executeScript", "code",
                R"({"code":"document.title","lockTab":false})"));
  EXPECT_EQ("true",
            CallAgentNativeField(
                agent_contents, "executeScript", "retryable",
                R"({"code":"document.title","lockTab":false})"));
  EXPECT_EQ("AGENT_CONTROL_BUSY",
            CallAgentNativeField(agent_contents, "captureScreenshot", "code"));
  EXPECT_EQ(
      "true",
      CallAgentNativeField(agent_contents, "captureScreenshot", "retryable"));
  EXPECT_EQ("true",
            CallAgentNativeField(
                agent_contents, "endAgentTurn", "success",
                R"({"turnId":")" + blocked_turn_id + R"("})"));

  external->Reset();
  const std::string turn_id =
      CallAgentNativeField(agent_contents, "beginAgentTurn", "turnId");
  EXPECT_FALSE(turn_id.empty());
  auto blocked =
      leases->TryAcquire({DaoToolClient::kMcp, "second-external", "Claude"});
  ASSERT_FALSE(blocked.has_value());
  EXPECT_EQ(DaoToolErrorCode::kLeaseBusy, blocked.error().code);
  EXPECT_EQ("true",
            CallAgentNativeField(agent_contents, "endAgentTurn", "success",
                                 R"({"turnId":")" + turn_id + R"("})"));
  EXPECT_TRUE(
      leases->TryAcquire({DaoToolClient::kMcp, "second-external", "Claude"})
          .has_value());
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       LegacyAgentUiPageCallsUseScopedOneShotLease) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  content::WebContents *agent_contents = LoadAgentWebUi();
  DaoAgentLeaseManager *leases =
      DaoAgentLeaseManager::GetForProfile(browser()->GetProfile());
  ASSERT_NE(nullptr, leases);

  ASSERT_TRUE(content::ExecJs(agent_contents, R"JS(
    (async () => {
      const {executeTool} = await import('./agent_bridge.js');
      const legacy = {context: 'legacy_ui_one_shot'};
      window.__legacyOneShot = {};
      window.__legacyOneShot.unmarked =
          await executeTool('get_page_info', {});
      window.__legacyOneShot.info =
          await executeTool('get_page_info', {}, legacy);
      window.__legacyOneShot.script = await executeTool(
          'execute_script', {code: 'document.title', lock_tab: false}, legacy);
      window.__legacyOneShot.screenshot = await executeTool(
          'capture_screenshot',
          {clip: {x: 0, y: 0, width: 40, height: 30, scale: 1}}, legacy);
      return true;
    })()
  )JS"));

  EXPECT_EQ(
      "LEASE_BUSY",
      content::EvalJs(agent_contents,
                      "String(window.__legacyOneShot.unmarked.code || '')")
          .ExtractString());
  EXPECT_EQ("INVALID_ARGUMENT",
            CallAgentNativeField(agent_contents, "getPageInfo", "code",
                                 R"({"__daoAgentExecutionContext":42})"));
  EXPECT_EQ("INVALID_ARGUMENT",
            CallAgentNativeField(
                agent_contents, "getPageInfo", "code",
                R"({"__daoAgentExecutionContext":"legacy-ui-one-shot"})"));
  EXPECT_EQ(first_url().spec(),
            content::EvalJs(agent_contents,
                            "String(window.__legacyOneShot.info.url || '')")
                .ExtractString());
  EXPECT_EQ(
      "Title Of Awesomeness",
      content::EvalJs(agent_contents,
                      "String(window.__legacyOneShot.script.result || '')")
          .ExtractString());
  EXPECT_TRUE(content::EvalJs(agent_contents,
                              "!!window.__legacyOneShot.screenshot.media?.data")
                  .ExtractBool());

  auto after_success =
      leases->TryAcquire({DaoToolClient::kMcp, "legacy-after", "Codex"});
  ASSERT_TRUE(after_success.has_value());
  EXPECT_TRUE(content::EvalJs(agent_contents, R"JS(
    (async () => {
      const {executeTool} = await import('./agent_bridge.js');
      window.__legacyOneShot.blocked = await executeTool(
          'get_page_info', {}, {context: 'legacy_ui_one_shot'});
      return true;
    })()
  )JS")
                  .ExtractBool());
  EXPECT_EQ("AGENT_CONTROL_BUSY",
            content::EvalJs(agent_contents,
                            "String(window.__legacyOneShot.blocked.code || '')")
                .ExtractString());
  after_success->Reset();
  EXPECT_TRUE(
      leases->TryAcquire({DaoToolClient::kMcp, "legacy-final", "Claude"})
          .has_value());
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       AgentScreenshotCallbackPreservesLegacyDataWithMedia) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  content::WebContents *agent_contents = LoadAgentWebUi();
  const std::string turn_id =
      CallAgentNativeField(agent_contents, "beginAgentTurn", "turnId");
  ASSERT_FALSE(turn_id.empty());

  EXPECT_TRUE(content::EvalJs(agent_contents, R"JS(
    (async () => {
      const {callNative} = await import('./agent_bridge.js');
      window.__legacyScreenshot = await callNative(
          'captureScreenshot',
          {clip: {x: 0, y: 0, width: 40, height: 30, scale: 1}});
      return true;
    })()
  )JS")
                  .ExtractBool());
  EXPECT_FALSE(
      content::EvalJs(agent_contents, "!window.__legacyScreenshot.data")
          .ExtractBool());
  EXPECT_EQ("jpeg",
            content::EvalJs(agent_contents,
                            "String(window.__legacyScreenshot.format || '')")
                .ExtractString());
  EXPECT_EQ(
      "image/jpeg",
      content::EvalJs(agent_contents,
                      "String(window.__legacyScreenshot.media?.mimeType || '')")
          .ExtractString());
  EXPECT_TRUE(content::EvalJs(agent_contents,
                              "window.__legacyScreenshot.data === "
                              "window.__legacyScreenshot.media?.data")
                  .ExtractBool());

  EXPECT_EQ("true",
            CallAgentNativeField(agent_contents, "endAgentTurn", "success",
                                 R"({"turnId":")" + turn_id + R"("})"));
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       AgentAbortCancelsNativePageToolEndToEnd) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  content::WebContents *target =
      browser()->tab_strip_model()->GetActiveWebContents();
  ASSERT_TRUE(content::ExecJs(target, R"JS(
    (() => {
      const input = document.createElement('input');
      input.id = 'abort-e2e-input';
      input.addEventListener('input', () => ++window.__abortE2EInputEvents);
      document.body.appendChild(input);
      input.focus();
      window.__abortE2EInputEvents = 0;
      window.__abortE2ESelectStarted = false;
      window.__abortE2EReleaseSelect = null;
      input.select = () => {
        window.__abortE2ESelectStarted = true;
        return new Promise(resolve => {
          window.__abortE2EReleaseSelect = resolve;
        });
      };
      return true;
    })()
  )JS"));
  content::WebContents *agent_contents = LoadAgentWebUi();

  ASSERT_TRUE(content::ExecJs(agent_contents, R"JS(
    (() => {
      window.__abortE2E = {
        abortSettled: false,
        errorName: '',
        promiseSettlements: 0,
        nativeResponses: 0,
        typeRequestId: '',
        cancelRequestId: '',
        typeSends: 0,
        cancelSends: 0,
        setupError: '',
      };
      window.__abortE2ERun = (async () => {
        try {
          const [{buildAgentTools}, {callNative}] = await Promise.all([
            import('./pi_tool_adapter.js'),
            import('./agent_bridge.js'),
          ]);
          const begin = await callNative('beginAgentTurn');
          const state = window.__abortE2E;
          state.turnId = begin.turnId || '';
          const originalSend = chrome.send.bind(chrome);
          const previousResponse = window.cr.webUIResponse;
          chrome.send = (method, args) => {
            if (method === 'typeText') {
              ++state.typeSends;
              state.typeRequestId = String(args[0] || '');
            } else if (method === 'cancelBrowserTool') {
              ++state.cancelSends;
              state.cancelRequestId = String(args[0] || '');
            }
            originalSend(method, args);
          };
          window.cr.webUIResponse = (id, success, payload) => {
            if (id === state.typeRequestId) {
              ++state.nativeResponses;
            }
            previousResponse(id, success, payload);
          };
          const typeText =
              buildAgentTools().find(tool => tool.name === 'type_text');
          if (!typeText) throw new Error('type_text tool unavailable');
          const controller = new AbortController();
          window.__abortE2EController = controller;
          try {
            await typeText.execute(
                'abort-e2e-tool-call', {text: 'must-not-appear', clear: true},
                controller.signal);
            ++state.promiseSettlements;
          } catch (error) {
            ++state.promiseSettlements;
            state.errorName = error && error.name || '';
          }
        } catch (error) {
          window.__abortE2E.setupError =
              error && (error.stack || error.message) || String(error);
        } finally {
          window.__abortE2E.abortSettled = true;
        }
      })();
      return true;
    })()
  )JS"));

  ASSERT_TRUE(base::test::RunUntil([&] {
    return content::EvalJs(target, "!!window.__abortE2ESelectStarted")
        .ExtractBool();
  }));
  auto blocked_lease =
      DaoAgentLeaseManager::GetForProfile(browser()->GetProfile())
          ->TryAcquire({DaoToolClient::kMcp, "abort-e2e-blocked", "Codex"});
  EXPECT_FALSE(blocked_lease.has_value());
  EXPECT_FALSE(DaoAgentLockTabHelper::IsLocked(target));

  ASSERT_TRUE(
      content::ExecJs(agent_contents, "window.__abortE2EController.abort();"));
  ASSERT_TRUE(base::test::RunUntil([&] {
    return content::EvalJs(agent_contents, "!!window.__abortE2E.abortSettled")
        .ExtractBool();
  }));

  EXPECT_EQ("", content::EvalJs(agent_contents, "window.__abortE2E.setupError")
                    .ExtractString());
  EXPECT_EQ("AbortError",
            content::EvalJs(agent_contents, "window.__abortE2E.errorName")
                .ExtractString());
  EXPECT_EQ(
      1, content::EvalJs(agent_contents, "window.__abortE2E.promiseSettlements")
             .ExtractInt());
  EXPECT_EQ(1, content::EvalJs(agent_contents, "window.__abortE2E.typeSends")
                   .ExtractInt());
  EXPECT_EQ(1, content::EvalJs(agent_contents, "window.__abortE2E.cancelSends")
                   .ExtractInt());
  EXPECT_EQ(content::EvalJs(agent_contents, "window.__abortE2E.typeRequestId")
                .ExtractString(),
            content::EvalJs(agent_contents, "window.__abortE2E.cancelRequestId")
                .ExtractString());

  // The turn remains active here. A native response for the held type_text
  // request can therefore only come from request-scoped cancelBrowserTool,
  // not from endAgentTurn's executor-wide cancellation.
  base::ElapsedTimer native_cancel_timer;
  ASSERT_TRUE(base::test::RunUntil([&] {
    return content::EvalJs(agent_contents,
                           "window.__abortE2E.nativeResponses === 1")
        .ExtractBool();
  }));
  EXPECT_LT(native_cancel_timer.Elapsed(), base::Seconds(2));
  auto still_blocked = DaoAgentLeaseManager::GetForProfile(browser()->GetProfile())
                           ->TryAcquire({DaoToolClient::kMcp,
                                         "abort-e2e-still-blocked", "Codex"});
  EXPECT_FALSE(still_blocked.has_value());

  ASSERT_TRUE(content::ExecJs(
      target, "window.__abortE2EReleaseSelect();"
              "new Promise(resolve => setTimeout(resolve, 100));"));
  EXPECT_EQ("", content::EvalJs(
                    target, "document.getElementById('abort-e2e-input').value")
                    .ExtractString());
  EXPECT_EQ(
      0, content::EvalJs(target, "window.__abortE2EInputEvents").ExtractInt());
  EXPECT_EQ(
      1, content::EvalJs(agent_contents, "window.__abortE2E.promiseSettlements")
             .ExtractInt());
  EXPECT_EQ(1,
            content::EvalJs(agent_contents, "window.__abortE2E.nativeResponses")
                .ExtractInt());
  EXPECT_TRUE(content::EvalJs(agent_contents, R"JS(
    (async () => {
      const {buildAgentTools} = await import('./pi_tool_adapter.js');
      const getPageInfo =
          buildAgentTools().find(tool => tool.name === 'get_page_info');
      if (!getPageInfo) return false;
      const result = await getPageInfo.execute(
          'abort-e2e-follow-up', {}, new AbortController().signal);
      window.__abortE2E.followUpContentNonempty =
          !!result && Array.isArray(result.content) &&
          result.content.length > 0;
      window.__abortE2E.followUpDetails = result.details || {};
      return true;
    })()
  )JS")
                  .ExtractBool());
  EXPECT_TRUE(
      content::EvalJs(agent_contents,
                      "window.__abortE2E.followUpContentNonempty === true")
          .ExtractBool());
  EXPECT_FALSE(content::EvalJs(agent_contents,
                               "!!window.__abortE2E.followUpDetails.error")
                   .ExtractBool());
  EXPECT_EQ(
      first_url().spec(),
      content::EvalJs(agent_contents,
                      "String(window.__abortE2E.followUpDetails.url || '')")
          .ExtractString());
  EXPECT_EQ(
      "Title Of Awesomeness",
      content::EvalJs(agent_contents,
                      "String(window.__abortE2E.followUpDetails.title || '')")
          .ExtractString());
  auto blocked_after_follow_up =
      DaoAgentLeaseManager::GetForProfile(browser()->GetProfile())
          ->TryAcquire(
              {DaoToolClient::kMcp, "abort-e2e-follow-up-blocked", "Codex"});
  EXPECT_FALSE(blocked_after_follow_up.has_value());

  EXPECT_TRUE(content::EvalJs(agent_contents, R"JS(
    (async () => {
      const {callNative} = await import('./agent_bridge.js');
      const result = await callNative(
          'endAgentTurn', {turnId: window.__abortE2E.turnId});
      return !!result.success;
    })()
  )JS")
                  .ExtractBool());
  EXPECT_TRUE(
      DaoAgentLeaseManager::GetForProfile(browser()->GetProfile())
          ->TryAcquire({DaoToolClient::kMcp, "abort-e2e-external", "Codex"})
          .has_value());
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       NonPageAgentHandlerRequiresTurnLease) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  content::WebContents *agent_contents = LoadAgentWebUi();
  DaoAgentLeaseManager *leases =
      DaoAgentLeaseManager::GetForProfile(browser()->GetProfile());
  ASSERT_NE(nullptr, leases);
  auto external =
      leases->TryAcquire({DaoToolClient::kMcp, "external-test", "Codex"});
  ASSERT_TRUE(external.has_value());

  EXPECT_EQ("LEASE_BUSY", CallAgentNativeField(
                              agent_contents, "enableNetworkTracking", "code"));
  EXPECT_EQ("LEASE_BUSY",
            CallAgentNativeField(agent_contents, "searchInResources", "code",
                                 R"({"pattern":"Title","types":"Document"})"));
  auto second =
      leases->TryAcquire({DaoToolClient::kMcp, "second-external", "Claude"});
  ASSERT_FALSE(second.has_value());
  EXPECT_EQ(DaoToolErrorCode::kLeaseBusy, second.error().code);
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       AgentSearchHandlerDelegatesToSharedDevToolsTool) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  content::WebContents *agent_contents = LoadAgentWebUi();
  EXPECT_FALSE(
      CallAgentNativeField(agent_contents, "beginAgentTurn", "turnId").empty());

  EXPECT_EQ(
      "i", CallAgentNativeField(
               agent_contents, "searchInResources", "flags",
               R"({"pattern":"Title","flags":"","types":"","max_matches":1})"));
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       StaleTurnCompletionDoesNotReleaseCurrentLease) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  content::WebContents *agent_contents = LoadAgentWebUi();
  DaoAgentLeaseManager *leases =
      DaoAgentLeaseManager::GetForProfile(browser()->GetProfile());
  ASSERT_NE(nullptr, leases);

  const std::string first_turn =
      CallAgentNativeField(agent_contents, "beginAgentTurn", "turnId");
  EXPECT_FALSE(first_turn.empty());
  const std::string second_turn =
      CallAgentNativeField(agent_contents, "beginAgentTurn", "turnId");
  EXPECT_FALSE(second_turn.empty());
  EXPECT_NE(first_turn, second_turn);

  EXPECT_EQ("false",
            CallAgentNativeField(agent_contents, "endAgentTurn", "success",
                                 R"({"turnId":")" + first_turn + R"("})"));
  auto blocked =
      leases->TryAcquire({DaoToolClient::kMcp, "external-test", "Codex"});
  ASSERT_FALSE(blocked.has_value());
  EXPECT_EQ(DaoToolErrorCode::kLeaseBusy, blocked.error().code);

  EXPECT_EQ("true",
            CallAgentNativeField(agent_contents, "endAgentTurn", "success",
                                 R"({"turnId":")" + second_turn + R"("})"));
  EXPECT_TRUE(
      leases->TryAcquire({DaoToolClient::kMcp, "external-test", "Codex"})
          .has_value());
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       ResourceChainDetachCancelsExactlyOnce) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  content::WebContents *agent_contents = LoadAgentWebUi();
  const std::string turn_id =
      CallAgentNativeField(agent_contents, "beginAgentTurn", "turnId");
  ASSERT_FALSE(turn_id.empty());

  const std::string script = base::StrCat({
      R"JS(
    (async () => {
      const callbacks = new Map();
      const cr = window.cr || (window.cr = {});
      const previous = cr.webUIResponse;
      cr.webUIResponse = (id, ok, payload) => {
        const callback = callbacks.get(id);
        if (callback) {
          callbacks.delete(id);
          callback(payload || {});
        } else if (previous) {
          previous(id, ok, payload);
        }
      };
      const call = (method, params) => new Promise(resolve => {
        const id = method + '_resource_detach_' +
            Math.random().toString(36).slice(2);
        callbacks.set(id, resolve);
        chrome.send(method, [id, params || {}]);
      });
      let listCount = 0;
      const listPromise = call('listPageResources', {}).then(result => {
        ++listCount;
        return result;
      });
      const endResult = await call('endAgentTurn', {turnId: ')JS",
      turn_id,
      R"JS('});
      const listResult = await listPromise;
      cr.webUIResponse = previous;
      return JSON.stringify({
        endSuccess: !!endResult.success,
        listCount,
        code: listResult.code || '',
      });
    })()
  )JS"});
  const std::string result =
      content::EvalJs(agent_contents, script).ExtractString();

  EXPECT_NE(std::string::npos, result.find("\"endSuccess\":true"));
  EXPECT_NE(std::string::npos, result.find("\"listCount\":1"));
  EXPECT_NE(std::string::npos, result.find("\"code\":\"TOOL_CANCELLED\""));
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       TrackingStateClearsWhenTurnSwitchesTargets) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  content::WebContents *first_contents =
      browser()->tab_strip_model()->GetActiveWebContents();
  chrome::AddTabAt(browser(), second_url(), 1, false);
  ASSERT_TRUE(content::WaitForLoadStop(
      browser()->tab_strip_model()->GetWebContentsAt(1)));
  content::WebContents *second_contents =
      browser()->tab_strip_model()->GetWebContentsAt(1);
  content::WebContents *agent_contents = LoadAgentWebUi();

  EXPECT_FALSE(
      CallAgentNativeField(agent_contents, "beginAgentTurn", "turnId").empty());
  EXPECT_EQ("true", CallAgentNativeField(agent_contents,
                                         "enableNetworkTracking", "success"));
  EXPECT_EQ("true", CallAgentNativeField(agent_contents, "getNetworkRequests",
                                         "enabled"));
  ASSERT_TRUE(content::ExecJs(
      first_contents,
      "fetch('/title2.html').then(() => true).catch(() => false)"));
  ASSERT_TRUE(base::test::RunUntil([&]() {
    return CallAgentNativeField(agent_contents, "getNetworkRequests",
                                "count") != "0";
  }));
  EXPECT_EQ("true", CallAgentNativeField(agent_contents, "switchTab", "success",
                                         R"({"index":1})"));
  ASSERT_TRUE(base::test::RunUntil([&]() {
    return CallAgentNativeField(agent_contents, "getNetworkRequests",
                                "enabled") == "true";
  }));
  EXPECT_EQ(
      "0", CallAgentNativeField(agent_contents, "getNetworkRequests", "count"));
  ASSERT_TRUE(content::ExecJs(
      first_contents,
      "fetch('/title2.html').then(() => true).catch(() => false)"));
  EXPECT_EQ(
      "0", CallAgentNativeField(agent_contents, "getNetworkRequests", "count"));
  ASSERT_TRUE(content::ExecJs(
      second_contents,
      "fetch('/title1.html').then(() => true).catch(() => false)"));
  EXPECT_TRUE(base::test::RunUntil([&]() {
    return CallAgentNativeField(agent_contents, "getNetworkRequests",
                                "count") != "0";
  }));
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       ClearHighlightPreservesDevToolsTrackingState) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  content::WebContents *target =
      browser()->tab_strip_model()->GetActiveWebContents();
  content::WebContents *agent_contents = LoadAgentWebUi();

  EXPECT_FALSE(
      CallAgentNativeField(agent_contents, "beginAgentTurn", "turnId").empty());
  EXPECT_EQ("true", CallAgentNativeField(agent_contents,
                                         "enableNetworkTracking", "success"));
  ASSERT_TRUE(content::ExecJs(
      target, "fetch('/title2.html').then(() => true).catch(() => false)"));
  ASSERT_TRUE(base::test::RunUntil([&]() {
    return CallAgentNativeField(agent_contents, "getNetworkRequests",
                                "count") != "0";
  }));
  const std::string count_before =
      CallAgentNativeField(agent_contents, "getNetworkRequests", "count");

  EXPECT_TRUE(content::EvalJs(agent_contents, R"JS(
    new Promise(resolve => {
      const id = 'clear_highlight_preserves_tracking_' +
          Math.random().toString(36).slice(2);
      const cr = window.cr || (window.cr = {});
      const previous = cr.webUIResponse;
      cr.webUIResponse = (callbackId, isSuccess, payload) => {
        if (callbackId !== id) {
          if (previous) {
            previous(callbackId, isSuccess, payload);
          }
          return;
        }
        cr.webUIResponse = previous;
        resolve(isSuccess && payload === true);
      };
      chrome.send('clearHighlight', [id, {}]);
    })
  )JS")
                  .ExtractBool());
  EXPECT_EQ("true", CallAgentNativeField(agent_contents, "getNetworkRequests",
                                         "enabled"));
  EXPECT_EQ(count_before, CallAgentNativeField(agent_contents,
                                               "getNetworkRequests", "count"));
}

IN_PROC_BROWSER_TEST_F(DaoMcpPageToolsBrowserTest,
                       ProtocolFailureDoesNotCommitTrackingState) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), first_url()));
  ASSERT_TRUE(devtools_client_->AttachTo(
      browser()->tab_strip_model()->GetActiveWebContents()));

  bool tracking_enabled = false;
  int callback_count = 0;
  base::test::TestFuture<void> done;
  devtools_client_->SendCommand(
      "Network.enableInvalidForTest", base::DictValue(),
      base::BindOnce(
          [](bool *enabled, int *count, base::OnceClosure done,
             DaoDevToolsClient::CommandResult result) {
            ++*count;
            if (result.has_value()) {
              *enabled = true;
            }
            EXPECT_FALSE(result.has_value());
            EXPECT_EQ(DaoToolErrorCode::kInternalError, result.error().code);
            std::move(done).Run();
          },
          &tracking_enabled, &callback_count, done.GetCallback()));
  EXPECT_TRUE(done.Wait());

  EXPECT_FALSE(tracking_enabled);
  EXPECT_EQ(1, callback_count);
}

} // namespace
} // namespace dao
