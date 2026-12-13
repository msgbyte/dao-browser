// Copyright 2026 Dao Browser Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "dao/browser/ui/webui/dao_home_ui.h"

#include <algorithm>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/base64.h"
#include "base/check.h"
#include "base/functional/bind.h"
#include "base/json/json_writer.h"
#include "base/memory/ref_counted_memory.h"
#include "base/strings/escape.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/bind_post_task.h"
#include "base/uuid.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/history/history_service_factory.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/browser.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/browser_window/public/global_browser_collection.h"
#include "chrome/browser/ui/navigator/browser_navigator.h"
#include "chrome/browser/ui/navigator/browser_navigator_params.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/views/frame/browser_view.h"
#include "chrome/common/chrome_isolated_world_ids.h"
#include "chrome/grit/dao_home_resources.h"
#include "chrome/grit/dao_home_resources_map.h"
#include "components/history/core/browser/history_service.h"
#include "components/history/core/browser/history_types.h"
#include "components/viz/common/frame_sinks/copy_output_result.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/render_widget_host_view.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_ui.h"
#include "content/public/browser/web_ui_data_source.h"
#include "content/public/common/url_constants.h"
#include "crypto/sha2.h"
#include "dao/browser/home/dao_home_connector_executor.h"
#include "dao/browser/home/dao_home_external_service.h"
#include "dao/browser/home/dao_home_history_material.h"
#include "dao/browser/home/dao_home_manifest.h"
#include "dao/browser/home/dao_home_project_service.h"
#include "dao/browser/home/dao_home_project_service_factory.h"
#include "dao/browser/strings/grit/dao_strings.h"
#include "dao/browser/ui/views/dao_agent_sidebar_view.h"
#include "services/network/public/mojom/content_security_policy.mojom.h"
#include "third_party/blink/public/mojom/devtools/console_message.mojom-shared.h"
#include "ui/base/l10n/l10n_util.h"
#include "ui/gfx/codec/png_codec.h"
#include "ui/gfx/geometry/size_conversions.h"

namespace dao {
namespace {

constexpr char kHomeHost[] = "home";
constexpr char kHomeAppHost[] = "dao-home-app";
constexpr char kHomeAppUrl[] = "chrome-untrusted://dao-home-app/";
constexpr char kHomeConnectorUrl[] = "chrome-untrusted://dao-home-connector/";

size_t FindGeneratedRuntimeInjectionOffset(std::string_view body) {
  constexpr std::string_view kUtf8ByteOrderMark = "\xEF\xBB\xBF";
  constexpr std::string_view kDoctypePrefix = "<!doctype";

  size_t offset = 0;
  if (base::StartsWith(body, kUtf8ByteOrderMark,
                       base::CompareCase::SENSITIVE)) {
    offset = kUtf8ByteOrderMark.size();
  }
  while (offset < body.size() && base::IsAsciiWhitespace(body[offset])) {
    ++offset;
  }

  const std::string_view remaining = body.substr(offset);
  if (!base::StartsWith(remaining, kDoctypePrefix,
                        base::CompareCase::INSENSITIVE_ASCII)) {
    return offset;
  }
  const size_t after_prefix = offset + kDoctypePrefix.size();
  if (after_prefix < body.size() && body[after_prefix] != '>' &&
      !base::IsAsciiWhitespace(body[after_prefix])) {
    return offset;
  }

  char quote = 0;
  for (size_t index = after_prefix; index < body.size(); ++index) {
    const char character = body[index];
    if (quote != 0) {
      if (character == quote) {
        quote = 0;
      }
      continue;
    }
    if (character == '\'' || character == '"') {
      quote = character;
    } else if (character == '>') {
      return index + 1;
    }
  }
  return offset;
}

constexpr char kGeneratedActionRuntime[] = R"js(
(() => {
  if (window.parent === window) {
    return;
  }
  const parts = location.pathname.split('/').filter(Boolean);
  const revision = parts[parts[0] === 'preview' ? 1 : 0] ?? '';
  let nextRequestId = 0;
  window.addEventListener('click', event => {
    const action = event.target instanceof Element ?
        event.target.closest('[data-dao-action][data-dao-action-url]') : null;
    const feedItem = !action && event.target instanceof Element ?
        event.target.closest(
            '[data-dao-feed-link][data-dao-feed-url][data-dao-feed-source]') :
        null;
    const url = action?.dataset.daoActionUrl ?? feedItem?.dataset.daoFeedUrl;
    if (!url) {
      return;
    }
    event.preventDefault();
    event.stopImmediatePropagation();
    window.parent.postMessage({
      daoHome: 1,
      requestId: `${revision}:action:${++nextRequestId}`,
      revision,
      method: action ? 'navigation.openAction' : 'navigation.openFeedItem',
      params: action ? {actionId: action.dataset.daoAction, url} : {
        sourceId: feedItem.dataset.daoFeedSource,
        url,
      },
    }, 'dao://home');
  }, {capture: true});
})();
)js";
constexpr size_t kMaxActiveConnectorExecutors = 8;

constexpr size_t kMaxRetainedMediaBytes = 16 * 1024 * 1024;
constexpr size_t kMaxRetainedConnectorExecutors = 16;
constexpr size_t kMaxBootstrapPermissionSelections = 3;
constexpr std::string_view kBootstrapPermissionRequestSuffix =
    "-permission-batch";

// Run in an isolated world against the browser-selected draft frame. A page
// never supplies its own verdict. Keep text, URLs, selectors and IDs local.
constexpr char16_t kAgentPreviewInspectionScript[] = uR"js(
(() => {
  const root = document.documentElement;
  const width = root.clientWidth || innerWidth;
  const height = innerHeight;
  const report = {
    viewport: {width, height},
    document: {width: root.scrollWidth, height: root.scrollHeight},
    horizontal_overflow_px: Math.max(0, root.scrollWidth - width),
    controls: 0, clipped_controls: 0, occluded_controls: 0,
    cards: 0, visible_cards: 0, source_slots: 0,
    missing_node_ids: 0, duplicate_node_ids: 0, sample_truncated: false,
  };
  const seen = new Set();
  const walker = document.createTreeWalker(document, NodeFilter.SHOW_ELEMENT);
  let scanned = 0;
  let measured = 0;
  for (let node; (node = walker.nextNode());) {
    if (++scanned > 4096) {
      report.sample_truncated = true;
      break;
    }
    const id = node.getAttribute('data-dao-node-id');
    const valid = id && /^[a-zA-Z0-9._-]{1,128}$/.test(id);
    if (valid) {
      if (seen.has(id)) ++report.duplicate_node_ids;
      seen.add(id);
    }
    if (node.hasAttribute('data-dao-source-slot')) ++report.source_slots;
    const control = node.matches(
        'a[href],button,input:not([type=hidden]),select,textarea,' +
        '[role=button],[data-dao-action],[data-dao-feed-link]');
    const card = node.matches('article,[data-dao-card]') ||
        (node.hasAttribute('data-dao-feed-link') &&
         !node.closest('article,[data-dao-card]'));
    if (!control && !card) continue;
    if (!valid) ++report.missing_node_ids;
    if (card) ++report.cards;
    if (control) ++report.controls;
    if (++measured > 512) {
      report.sample_truncated = true;
      continue;
    }
    const r = node.getBoundingClientRect();
    if (!r.width || !r.height || r.top >= height || r.bottom <= 0 ||
        !node.checkVisibility({opacityProperty: true, visibilityProperty: true})) {
      continue;
    }
    if (card && r.right > 0 && r.left < width) ++report.visible_cards;
    if (!control) continue;
    if (r.left < -1 || r.right > width + 1 ||
        (node.scrollWidth > node.clientWidth + 1 &&
         ['hidden', 'clip'].includes(getComputedStyle(node).overflowX))) {
      ++report.clipped_controls;
    }
    const x = r.left + r.width / 2;
    const y = r.top + r.height / 2;
    if (x >= 0 && x < width && y >= 0 && y < height &&
        !node.contains(document.elementFromPoint(x, y))) {
      ++report.occluded_controls;
    }
  }
  return report;
})()
)js";

std::optional<base::DictValue> ReadPreviewInspection(const base::Value& value) {
  const auto* metrics = value.GetIfDict();
  if (!metrics || !metrics->FindBool("sample_truncated").has_value()) {
    return std::nullopt;
  }
  // Only fixed, bounded numeric fields may cross the Agent boundary.
  base::DictValue report;
  for (const char* path : {"viewport.width", "viewport.height", "document.width",
                           "document.height", "horizontal_overflow_px",
                           "controls", "clipped_controls", "occluded_controls",
                           "cards", "visible_cards", "source_slots",
                           "missing_node_ids", "duplicate_node_ids"}) {
    const auto number = metrics->FindIntByDottedPath(path);
    if (!number || *number < 0) {
      return std::nullopt;
    }
    report.SetByDottedPath(path, std::min(*number, 10000000));
  }
  report.Set("sample_truncated", *metrics->FindBool("sample_truncated"));
  return report;
}

constexpr char16_t kHistoryBootstrapPreviewInspectionScript[] =
    uR"js(
({
  hasDirectExternalNavigation: [...document.querySelectorAll(
      'a[href], form[action], [formaction]')]
      .some(node => {
        const raw = node.matches('a[href]') ? node.getAttribute('href') :
            node.hasAttribute('formaction') ? node.getAttribute('formaction') :
                                              node.getAttribute('action');
        try {
          const destination = new URL(raw, document.baseURI);
          return destination.protocol === 'http:' ||
              destination.protocol === 'https:';
        } catch {
          return false;
        }
      }),
  hasFeed: [...document.querySelectorAll('[data-dao-feed]')]
      .some(node => {
        const rect = node.getBoundingClientRect();
        const style = getComputedStyle(node);
        return (node.textContent ?? '').trim().length > 0 && rect.width > 0 &&
            rect.height > 0 && style.visibility !== 'hidden' &&
            style.display !== 'none';
      }),
  actions: [...document.querySelectorAll('[data-dao-action]')].map(node => ({
    id: node.getAttribute('data-dao-action'),
    url: node.getAttribute('data-dao-action-url'),
    focusable: node.matches('button:not([disabled]), [tabindex]:not([tabindex="-1"])'),
    visible: (() => {
      const rect = node.getBoundingClientRect();
      const style = getComputedStyle(node);
      return rect.width > 0 && rect.height > 0 && rect.bottom > 0 &&
          rect.top < innerHeight && style.visibility !== 'hidden' &&
          style.display !== 'none';
    })(),
  })),
  sourceSlots: [...document.querySelectorAll('[data-dao-source-slot]')].map(node => ({
    id: node.getAttribute('data-dao-source-slot'),
    connectorId: node.getAttribute('data-dao-connector'),
  })),
})
)js";

base::Value ConnectorError(std::string code, std::string message) {
  return base::Value(base::DictValue()
                         .Set("error", std::move(message))
                         .Set("code", std::move(code)));
}

void IgnoreDiscardResult(base::expected<void, HomeError>) {}

bool IsSameSource(const HomeCollectionKey& left,
                  const HomeCollectionKey& right) {
  return left.revision == right.revision && left.draft_id == right.draft_id &&
         left.connector_id == right.connector_id;
}

void DiscardDraftWithoutReply(base::WeakPtr<DaoHomeProjectService> service,
                              const std::string& draft_id) {
  if (service) {
    service->DiscardDraft(draft_id, base::BindOnce(&IgnoreDiscardResult));
  }
}

bool IsValidHomeNodeId(const std::string& id) {
  return id.size() <= 128 &&
         std::ranges::all_of(id, [](unsigned char character) {
           return base::IsAsciiAlpha(character) ||
                  base::IsAsciiDigit(character) || character == '-' ||
                  character == '_' || character == '.';
         });
}

base::DictValue SnapshotToValue(const HomeSnapshot& snapshot) {
  base::DictValue value;
  value.Set("hasProject", snapshot.has_project);
  value.Set("revision", snapshot.revision);
  value.Set("entry", snapshot.manifest ? snapshot.manifest->entry : "");
  base::ListValue connectors;
  if (snapshot.manifest) {
    for (const HomeConnector& connector : snapshot.manifest->connectors) {
      base::ListValue origins;
      for (const url::Origin& origin : connector.permissions.origins) {
        origins.Append(origin.Serialize());
      }
      connectors.Append(
          base::DictValue()
              .Set("id", connector.id)
              .Set("origins", std::move(origins))
              .Set("granted", std::ranges::find(snapshot.granted_connector_ids,
                                                connector.id) !=
                                  snapshot.granted_connector_ids.end()));
    }
  }
  value.Set("connectors", std::move(connectors));
  return value;
}

base::DictValue VersionToValue(const HomeVersion& version) {
  base::ListValue changed_files;
  for (const std::string& path : version.changed_files) {
    changed_files.Append(path);
  }
  return base::DictValue()
      .Set("id", version.id)
      .Set("parent", version.parent)
      .Set("restoredFrom", version.restored_from)
      .Set("summary", version.summary)
      .Set("kind", HomeRevisionKindToString(version.kind))
      .Set("createdAtMs", static_cast<double>(version.created_at_ms))
      .Set("changedFiles", std::move(changed_files));
}

base::DictValue LimitsToValue(const HomeLimits& limits) {
  return base::DictValue()
      .Set("maxResultBytes", static_cast<double>(limits.max_result_bytes))
      .Set("maxItemsPerConnector", limits.max_items_per_connector);
}

base::DictValue PermissionItemToValue(const HomePermissionBatchItem& item) {
  base::ListValue origins;
  for (const url::Origin& origin : item.connector.permissions.origins) {
    origins.Append(origin.Serialize());
  }
  base::ListValue paths;
  for (const std::string& path : item.connector.permissions.paths) {
    paths.Append(path);
  }
  base::ListValue capabilities;
  for (HomePageCapability capability :
       item.connector.permissions.capabilities) {
    capabilities.Append(HomePageCapabilityToString(capability));
  }
  base::DictValue value =
      base::DictValue()
          .Set("connectorId", item.connector_id)
          .Set("label", item.label)
          .Set("origins", std::move(origins))
          .Set("paths", std::move(paths))
          .Set("capabilities", std::move(capabilities))
          .Set("mode", "read")
          .Set("requestedLimits", LimitsToValue(item.requested_limits))
          .Set("authenticationMayBeRequired",
               item.authentication_may_be_required);
  if (item.previous_limits) {
    value.Set("previousLimits", LimitsToValue(*item.previous_limits));
  }
  return value;
}

base::DictValue PermissionToValue(const HomePermissionBatchRequest& request) {
  const bool bootstrap = !request.transaction_id.empty();
  base::DictValue value;
  if (!bootstrap && request.items.size() == 1) {
    value = PermissionItemToValue(request.items.front());
    value.Set("kind", "single");
  } else {
    base::ListValue items;
    for (const HomePermissionBatchItem& item : request.items) {
      items.Append(PermissionItemToValue(item));
    }
    value.Set("kind", bootstrap ? "batch" : "external-batch");
    value.Set("items", std::move(items));
  }
  value.Set("id", request.id);
  value.Set("draftId", request.draft_id);
  value.Set("baseRevision", request.base_revision);
  return value;
}

bool IsValidBootstrapPermissionRequestId(std::string_view request_id) {
  if (!base::EndsWith(request_id, kBootstrapPermissionRequestSuffix)) {
    return false;
  }
  const std::string_view transaction_id = request_id.substr(
      0, request_id.size() - kBootstrapPermissionRequestSuffix.size());
  return base::Uuid::ParseLowercase(transaction_id).is_valid();
}

bool IsValidBootstrapConnectorId(std::string_view connector_id) {
  if (connector_id.empty() || connector_id.size() > 64) {
    return false;
  }
  return std::ranges::all_of(connector_id, [](char value) {
    return (value >= 'a' && value <= 'z') || (value >= '0' && value <= '9') ||
           value == '_' || value == '-';
  });
}

struct ProjectResourcePath {
  bool preview = false;
  std::string id;
  std::string resource;
};

std::optional<ProjectResourcePath> ParseResourcePath(std::string_view path) {
  std::string normalized(path);
  if (const size_t query = normalized.find('?'); query != std::string::npos) {
    normalized.resize(query);
  }
  constexpr std::string_view preview_prefix = "preview/";
  const bool preview = base::StartsWith(normalized, preview_prefix);
  const size_t id_start = preview ? preview_prefix.size() : 0;
  const size_t separator = normalized.find('/', id_start);
  if (separator == std::string::npos || separator == id_start ||
      separator + 1 >= normalized.size()) {
    return std::nullopt;
  }
  std::string id = normalized.substr(id_start, separator - id_start);
  std::string resource = normalized.substr(separator + 1);
  if (!base::Uuid::ParseLowercase(id).is_valid() ||
      !IsValidHomeRelativePath(resource)) {
    return std::nullopt;
  }
  return ProjectResourcePath{preview, std::move(id), std::move(resource)};
}

bool IsExpectedAgentPreviewFrame(content::RenderFrameHost* frame,
                                 content::WebContents* contents,
                                 const std::string& draft_id,
                                 const std::string& entry) {
  if (!frame || !frame->IsRenderFrameLive() ||
      content::WebContents::FromRenderFrameHost(frame) != contents) {
    return false;
  }
  const GURL& url = frame->GetLastCommittedURL();
  if (!url.SchemeIs(content::kChromeUIUntrustedScheme) ||
      url.host() != kHomeAppHost ||
      url.path().size() < 2) {
    return false;
  }
  std::optional<ProjectResourcePath> parsed =
      ParseResourcePath(url.path().substr(1));
  return parsed && parsed->preview && parsed->id == draft_id &&
         base::UnescapeURLComponent(
             parsed->resource,
             base::UnescapeRule::URL_SPECIAL_CHARS_EXCEPT_PATH_SEPARATORS |
                 base::UnescapeRule::PATH_SEPARATORS |
                 base::UnescapeRule::SPACES) == entry;
}

}  // namespace

WEB_UI_CONTROLLER_TYPE_IMPL(DaoHomeUI)

DaoHomeUIConfig::DaoHomeUIConfig()
    : DefaultWebUIConfig(content::kChromeUIScheme, kHomeHost) {}

DaoHomeUIConfig::~DaoHomeUIConfig() = default;

bool DaoHomeUIConfig::IsWebUIEnabled(content::BrowserContext* browser_context) {
  return !Profile::FromBrowserContext(browser_context)->IsOffTheRecord();
}

DaoHomeAppUIConfig::DaoHomeAppUIConfig()
    : DefaultWebUIConfig(content::kChromeUIUntrustedScheme, kHomeAppHost) {}

DaoHomeAppUIConfig::~DaoHomeAppUIConfig() = default;

bool DaoHomeAppUIConfig::IsWebUIEnabled(
    content::BrowserContext* browser_context) {
  return !Profile::FromBrowserContext(browser_context)->IsOffTheRecord();
}

DaoHomeConnectorUIConfig::DaoHomeConnectorUIConfig()
    : DefaultWebUIConfig(content::kChromeUIUntrustedScheme,
                         "dao-home-connector") {}

DaoHomeConnectorUIConfig::~DaoHomeConnectorUIConfig() = default;

bool DaoHomeConnectorUIConfig::IsWebUIEnabled(
    content::BrowserContext* browser_context) {
  return !Profile::FromBrowserContext(browser_context)->IsOffTheRecord();
}

DaoHomeUIHandler::DaoHomeUIHandler(DaoHomeProjectService* service)
    : service_(service) {}

DaoHomeUIHandler::~DaoHomeUIHandler() {
  permission_subscription_ = {};
  InvalidateDocumentMutationLease();
  CancelAllSessions();
}

void DaoHomeUIHandler::RegisterMessages() {
  Observe(web_ui()->GetWebContents());
  web_ui()->RegisterMessageCallback(
      "getHomeSnapshot",
      base::BindRepeating(&DaoHomeUIHandler::HandleGetSnapshot,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "getHomeExternalSession",
      base::BindRepeating(&DaoHomeUIHandler::HandleGetExternalSession,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "getHomeSessionActive",
      base::BindRepeating(&DaoHomeUIHandler::HandleGetSessionActive,
                         base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "getHomeExternalEditor",
      base::BindRepeating(&DaoHomeUIHandler::HandleGetExternalEditor,
                         base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "stopHomeExternalEditor",
      base::BindRepeating(&DaoHomeUIHandler::HandleStopExternalEditor,
                         base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "homeExternalSessionReady",
      base::BindRepeating(&DaoHomeUIHandler::HandleExternalSessionReady,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "stopHomeExternalSession",
      base::BindRepeating(&DaoHomeUIHandler::HandleStopExternalSession,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "getHomeVersions",
      base::BindRepeating(&DaoHomeUIHandler::HandleGetVersions,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "getHomeFiles", base::BindRepeating(&DaoHomeUIHandler::HandleGetFiles,
                                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "readHomeFile", base::BindRepeating(&DaoHomeUIHandler::HandleReadFile,
                                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "getHomePermission",
      base::BindRepeating(&DaoHomeUIHandler::HandleGetPermission,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "approveHomePermission",
      base::BindRepeating(&DaoHomeUIHandler::HandleApprovePermission,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "cancelHomePermission",
      base::BindRepeating(&DaoHomeUIHandler::HandleCancelPermission,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "resolveHomeBootstrapPermission",
      base::BindRepeating(&DaoHomeUIHandler::HandleResolveBootstrapPermission,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "openHomeAgent", base::BindRepeating(&DaoHomeUIHandler::HandleOpenAgent,
                                           base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "rollbackHome", base::BindRepeating(&DaoHomeUIHandler::HandleRollback,
                                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "resetHome", base::BindRepeating(&DaoHomeUIHandler::HandleReset,
                                       base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "revokeHomeConnector",
      base::BindRepeating(&DaoHomeUIHandler::HandleRevokeConnector,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "exportHome", base::BindRepeating(&DaoHomeUIHandler::HandleExport,
                                        base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "importHome", base::BindRepeating(&DaoHomeUIHandler::HandleImport,
                                        base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "startHomeConnector",
      base::BindRepeating(&DaoHomeUIHandler::HandleStartConnector,
                          base::Unretained(this), false));
  web_ui()->RegisterMessageCallback(
      "startHomeDraftConnector",
      base::BindRepeating(&DaoHomeUIHandler::HandleStartConnector,
                          base::Unretained(this), true));
  web_ui()->RegisterMessageCallback(
      "callHomeConnectorPage",
      base::BindRepeating(&DaoHomeUIHandler::HandleCallConnectorPage,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "cancelHomeConnector",
      base::BindRepeating(&DaoHomeUIHandler::HandleCancelConnector,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "finishHomeConnector",
      base::BindRepeating(&DaoHomeUIHandler::HandleFinishConnector,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "resolveHomeMedia",
      base::BindRepeating(&DaoHomeUIHandler::HandleResolveMedia,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "completeHomeAgentConnector",
      base::BindRepeating(&DaoHomeUIHandler::HandleCompleteAgentConnector,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "notifyHomeAgentPreviewLoaded",
      base::BindRepeating(&DaoHomeUIHandler::HandleNotifyAgentPreviewLoaded,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "recordHomeRuntimeError",
      base::BindRepeating(&DaoHomeUIHandler::HandleRecordRuntimeError,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "cancelHomeSession",
      base::BindRepeating(&DaoHomeUIHandler::HandleCancelSession,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "resolveHomeScreenshot",
      base::BindRepeating(&DaoHomeUIHandler::HandleResolveScreenshot,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "setHomeSelection",
      base::BindRepeating(&DaoHomeUIHandler::HandleSetSelection,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "openHomeNavigation",
      base::BindRepeating(&DaoHomeUIHandler::HandleOpenNavigation,
                          base::Unretained(this)));
  project_changed_subscription_ =
      service_->AddProjectChangedObserver(base::BindRepeating(
          &DaoHomeUIHandler::OnProjectChanged, base::Unretained(this)));
  collection_invalidation_subscription_ =
      service_->AddCollectionInvalidationObserver(base::BindRepeating(
          &DaoHomeUIHandler::OnSourceSessionsEnded, base::Unretained(this)));
  permission_subscription_ =
      service_->AddPermissionObserver(base::BindRepeating(
          &DaoHomeUIHandler::OnPermissionChanged, base::Unretained(this)));
  bootstrap_permission_subscription_ = service_->AddBootstrapPermissionObserver(
      base::BindRepeating(&DaoHomeUIHandler::OnBootstrapPermissionChanged,
                          base::Unretained(this)));
}

void DaoHomeUIHandler::CollectConnectorForAgent(std::string draft_id,
                                                std::string connector_id,
                                                base::Value input,
                                                ConnectorCallback callback) {
  if (!IsJavascriptAllowed() || !HasActiveHomeOwner() ||
      !CanAccessDraft(draft_id)) {
    std::move(callback).Run(
        ConnectorError("cancelled", "Dao Home is not active."));
    return;
  }
  if (agent_connector_callback_) {
    std::move(callback).Run(
        ConnectorError("temporarily_unavailable",
                       "Another Agent connector sample is already running."));
    return;
  }
  agent_connector_request_id_ =
      base::Uuid::GenerateRandomV4().AsLowercaseString();
  agent_connector_draft_id_ = draft_id;
  agent_connector_id_ = connector_id;
  agent_connector_callback_ = std::move(callback);
  agent_connector_timeout_.Start(
      FROM_HERE, base::Seconds(25),
      base::BindOnce(&DaoHomeUIHandler::CancelAgentConnector,
                     weak_factory_.GetWeakPtr(), "timed_out",
                     "The Agent connector sample timed out."));
  FireWebUIListener(
      "dao-home-agent-connector-request",
      base::Value(base::DictValue()
                      .Set("requestId", agent_connector_request_id_)
                      .Set("draftId", std::move(draft_id))
                      .Set("connectorId", std::move(connector_id))
                      .Set("input", std::move(input))));
}

void DaoHomeUIHandler::PreviewDraftForAgent(
    std::string draft_id,
    std::string entry,
    HomePreviewRequirements requirements,
    PreviewCallback callback) {
  PreviewDraft(std::move(draft_id), std::move(entry), std::move(requirements),
               false, std::move(callback));
}

bool DaoHomeUIHandler::IsReadyForExternal() const {
  return external_session_ready_ && HasActiveHomeOwner() &&
         DaoHomeExternalService::Get()->GetContext(web_contents()).is_dict();
}

void DaoHomeUIHandler::OnJavascriptDisallowed() {
  weak_factory_.InvalidateWeakPtrs();
  InvalidateDocumentMutationLease();
  CancelAllSessions();
}

void DaoHomeUIHandler::PreviewDraftForExternal(std::string draft_id,
                                               std::string entry,
                                               PreviewCallback callback) {
  if (!IsReadyForExternal()) {
    std::move(callback).Run(
        ConnectorError("cancelled", "Dao Home is not active."));
    return;
  }
  PreviewDraft(std::move(draft_id), std::move(entry), HomePreviewRequirements(),
               true, std::move(callback));
}

bool DaoHomeUIHandler::IsExternalPreviewValid(
    const std::string& draft_id) const {
  if (!IsReadyForExternal() || !agent_preview_retained_ ||
      !external_preview_valid_ || agent_preview_runtime_failed_ ||
      agent_preview_draft_id_ != draft_id || !CanAccessDraft(draft_id) ||
      !service_->IsDraftPreviewed(draft_id)) {
    return false;
  }
  auto* contents = web_contents();
  return IsExpectedAgentPreviewFrame(contents->UnsafeFindFrameByFrameTreeNodeId(
                                         agent_preview_frame_tree_node_id_),
                                     contents, draft_id, agent_preview_entry_);
}

void DaoHomeUIHandler::NotifyExternalSessionChanged() {
  external_session_ready_ = false;
  ++external_session_generation_;
  if (IsJavascriptAllowed()) {
    FireWebUIListener("dao-home-external-session-changed");
  }
}

void DaoHomeUIHandler::NotifyExternalEditorChanged() {
  if (IsJavascriptAllowed()) {
    FireWebUIListener("dao-home-external-editor-changed");
  }
}

void DaoHomeUIHandler::PreviewDraft(std::string draft_id,
                                    std::string entry,
                                    HomePreviewRequirements requirements,
                                    bool retained,
                                    PreviewCallback callback) {
  if (!IsJavascriptAllowed() || !HasActiveHomeOwner() ||
      !CanAccessDraft(draft_id)) {
    std::move(callback).Run(
        ConnectorError("cancelled", "Dao Home is not active."));
    return;
  }
  if (agent_preview_callback_) {
    std::move(callback).Run(ConnectorError(
        "temporarily_unavailable", "Another Home preview is already running."));
    return;
  }
  const auto& pending = service_->GetPendingPermission();
  if (pending && pending->agent_authorization && pending->draft_id == draft_id) {
    std::move(callback).Run(ConnectorError(
        "temporarily_unavailable", "Home source approval is pending."));
    return;
  }
  if (!base::Uuid::ParseLowercase(draft_id).is_valid() ||
      !IsValidHomeRelativePath(entry)) {
    std::move(callback).Run(
        ConnectorError("invalid_draft", "The Home preview is invalid."));
    return;
  }
  if (agent_preview_retained_) {
    CancelAgentPreview("cancelled", "The Home preview was replaced.");
  }
  agent_preview_request_id_ =
      base::Uuid::GenerateRandomV4().AsLowercaseString();
  agent_preview_draft_id_ = draft_id;
  agent_preview_entry_ = entry;
  agent_preview_requirements_ = std::move(requirements);
  agent_preview_activity_ = 0;
  agent_preview_source_successes_ = 0;
  agent_preview_source_failures_ = 0;
  if (agent_preview_requirements_.inspect &&
      !agent_preview_requirements_.capture_for_review) {
    service_->InvalidateDraftPreview(draft_id);
  }
  agent_preview_frame_tree_node_id_ = {};
  agent_preview_runtime_failed_ = false;
  agent_preview_retained_ = retained;
  external_preview_valid_ = false;
  agent_preview_callback_ = std::move(callback);
  service_->BeginDraftPreview(draft_id);
  // An inspected draft can wait for a source's full 20-second read budget.
  agent_preview_timeout_.Start(
      FROM_HERE, base::Seconds(agent_preview_requirements_.inspect ? 25 : 15),
      base::BindOnce(&DaoHomeUIHandler::CancelAgentPreview,
                     weak_factory_.GetWeakPtr(), "timed_out",
                     "The Home preview timed out."));
  base::DictValue request = base::DictValue()
                                .Set("requestId", agent_preview_request_id_)
                                .Set("draftId", std::move(draft_id))
                                .Set("entry", std::move(entry));
  if (retained) {
    request.Set("retained", true);
  }
  if (agent_preview_requirements_.inspect) {
    request.Set("inspect", true);
  }
  if (agent_preview_requirements_.capture_for_review) {
    request.Set("captureForReview", true);
  }
  FireWebUIListener("dao-home-agent-preview-request",
                    base::Value(std::move(request)));
}

void DaoHomeUIHandler::HandleGetExternalSession(const base::ListValue& args) {
  AllowJavascript();
  if (args.empty() || !args[0].is_string()) {
    return;
  }
  auto context =
      DaoHomeExternalService::Get()->GetContext(web_ui()->GetWebContents());
  if (context.is_dict()) {
    context.GetDict().Set("generation", external_session_generation_);
  }
  FireWebUIListener(args[0].GetString(), std::move(context));
}

void DaoHomeUIHandler::HandleExternalSessionReady(const base::ListValue& args) {
  if (args.size() != 1 || !args[0].is_int() ||
      args[0].GetInt() != external_session_generation_) {
    return;
  }
  external_session_ready_ = IsJavascriptAllowed() && HasActiveHomeOwner() &&
                            DaoHomeExternalService::Get()
                                ->GetContext(web_ui()->GetWebContents())
                                .is_dict();
}

void DaoHomeUIHandler::HandleGetSessionActive(const base::ListValue& args) {
  AllowJavascript();
  if (args.size() == 1 && args[0].is_string()) {
    FireWebUIListener(args[0].GetString(), base::Value(HasActiveHomeOwner()));
  }
}

void DaoHomeUIHandler::HandleGetExternalEditor(const base::ListValue& args) {
  AllowJavascript();
  if (args.size() != 1 || !args[0].is_string()) {
    return;
  }
  FireWebUIListener(
      args[0].GetString(),
      DaoHomeExternalService::Get()->GetEditor(Profile::FromWebUI(web_ui())));
}

void DaoHomeUIHandler::HandleStopExternalEditor(const base::ListValue& args) {
  if (args.empty()) {
    DaoHomeExternalService::Get()->StopForProfile(Profile::FromWebUI(web_ui()));
  }
}

void DaoHomeUIHandler::HandleStopExternalSession(const base::ListValue& args) {
  DaoHomeExternalService::Get()->StopForContents(web_ui()->GetWebContents());
}

void DaoHomeUIHandler::HandleGetSnapshot(const base::ListValue& args) {
  AllowJavascript();
  if (args.empty() || !args[0].is_string()) {
    return;
  }
  service_->GetSnapshot(base::BindOnce(&DaoHomeUIHandler::ReplySnapshot,
                                       weak_factory_.GetWeakPtr(),
                                       args[0].GetString()));
}

void DaoHomeUIHandler::HandleGetVersions(const base::ListValue& args) {
  AllowJavascript();
  if (args.empty() || !args[0].is_string()) {
    return;
  }
  service_->ListVersions(base::BindOnce(&DaoHomeUIHandler::ReplyVersions,
                                        weak_factory_.GetWeakPtr(),
                                        args[0].GetString()));
}

void DaoHomeUIHandler::HandleGetFiles(const base::ListValue& args) {
  AllowJavascript();
  if (args.size() < 2 || !args[0].is_string() || !args[1].is_string()) {
    return;
  }
  const std::string callback_event = args[0].GetString();
  service_->ListFiles(
      args[1].GetString(),
      base::BindOnce(
          [](base::WeakPtr<DaoHomeUIHandler> self, std::string callback_event,
             base::expected<std::vector<std::string>, HomeError> result) {
            if (!self) {
              return;
            }
            if (!result.has_value()) {
              self->FireWebUIListener(
                  callback_event,
                  ConnectorError("read_failed", "Unable to list Home files."));
              return;
            }
            base::ListValue files;
            for (std::string& path : result.value()) {
              files.Append(std::move(path));
            }
            self->FireWebUIListener(callback_event,
                                    base::Value(std::move(files)));
          },
          weak_factory_.GetWeakPtr(), callback_event));
}

void DaoHomeUIHandler::HandleReadFile(const base::ListValue& args) {
  AllowJavascript();
  if (args.size() < 3 || !args[0].is_string() || !args[1].is_string() ||
      !args[2].is_string()) {
    return;
  }
  const std::string callback_event = args[0].GetString();
  service_->ReadFile(
      args[1].GetString(), args[2].GetString(),
      base::BindOnce(
          [](base::WeakPtr<DaoHomeUIHandler> self, std::string callback_event,
             base::expected<std::string, HomeError> result) {
            if (!self) {
              return;
            }
            if (!result.has_value()) {
              self->FireWebUIListener(
                  callback_event,
                  ConnectorError("read_failed", "Unable to read Home file."));
              return;
            }
            self->FireWebUIListener(callback_event,
                                    base::Value(std::move(result.value())));
          },
          weak_factory_.GetWeakPtr(), callback_event));
}

void DaoHomeUIHandler::HandleGetPermission(const base::ListValue& args) {
  AllowJavascript();
  if (args.empty() || !args[0].is_string()) {
    return;
  }
  if (HasActiveHomeOwner()) {
    std::optional<HomePermissionBatchRequest> bootstrap_request =
        service_->GetPendingBootstrapPermission(web_ui()->GetWebContents());
    if (bootstrap_request) {
      FireWebUIListener(args[0].GetString(),
                        base::Value(PermissionToValue(*bootstrap_request)));
      return;
    }
  }
  std::optional<HomePermissionBatchRequest> request =
      service_->GetPendingPermission();
  if (request && !CanAccessPermission(*request)) {
    request.reset();
  }
  FireWebUIListener(
      args[0].GetString(),
      request ? base::Value(PermissionToValue(*request)) : base::Value());
}

void DaoHomeUIHandler::HandleApprovePermission(const base::ListValue& args) {
  AllowJavascript();
  if (args.size() < 2 || !args[0].is_string() || !args[1].is_string()) {
    return;
  }
  const std::string callback_event = args[0].GetString();
  const auto request = service_->GetPendingPermission();
  if (!HasActiveHomeOwner() || !request || request->id != args[1].GetString() ||
      !CanAccessPermission(*request)) {
    FireWebUIListener(callback_event,
                      ConnectorError("cancelled", "Dao Home is not active."));
    return;
  }
  base::flat_set<std::string> selected_ids;
  if (args.size() == 2 && request->items.size() == 1) {
    selected_ids.insert(request->items.front().connector_id);
  } else if (args.size() == 3 && args[2].is_list() &&
             args[2].GetList().size() <= request->items.size()) {
    for (const auto& value : args[2].GetList()) {
      if (!value.is_string() ||
          !selected_ids.insert(value.GetString()).second) {
        FireWebUIListener(
            callback_event,
            ConnectorError("invalid_argument", "Invalid source selection."));
        return;
      }
    }
  } else {
    FireWebUIListener(
        callback_event,
        ConnectorError("invalid_argument", "Invalid source selection."));
    return;
  }
  auto approved = service_->ApprovePermission(request->id, selected_ids);
  FireWebUIListener(
      callback_event,
      approved.has_value()
          ? base::Value(true)
          : ConnectorError("approval_failed",
                           "Unable to approve the source scope."));
}

void DaoHomeUIHandler::HandleCancelPermission(const base::ListValue& args) {
  AllowJavascript();
  if (args.size() < 2 || !args[0].is_string() || !args[1].is_string()) {
    return;
  }
  const auto request = service_->GetPendingPermission();
  const bool cancelled = request && request->id == args[1].GetString() &&
                         CanAccessPermission(*request) &&
                         service_->CancelPermission(args[1].GetString());
  FireWebUIListener(args[0].GetString(), base::Value(cancelled));
}

void DaoHomeUIHandler::HandleResolveBootstrapPermission(
    const base::ListValue& args) {
  AllowJavascript();
  if (args.empty() || !args[0].is_string()) {
    return;
  }
  const std::string callback_event = args[0].GetString();
  if (args.size() != 3 || !args[1].is_string() || !args[2].is_list() ||
      !HasActiveHomeOwner() ||
      !IsValidBootstrapPermissionRequestId(args[1].GetString())) {
    FireWebUIListener(
        callback_event,
        ConnectorError("invalid_argument",
                       "Invalid Home bootstrap permission decision."));
    return;
  }

  const base::ListValue& selected_values = args[2].GetList();
  if (selected_values.size() > kMaxBootstrapPermissionSelections) {
    FireWebUIListener(
        callback_event,
        ConnectorError("invalid_argument",
                       "Invalid Home bootstrap permission decision."));
    return;
  }
  base::flat_set<std::string> selected_connector_ids;
  for (const base::Value& selected_value : selected_values) {
    if (!selected_value.is_string() ||
        !IsValidBootstrapConnectorId(selected_value.GetString()) ||
        !selected_connector_ids.insert(selected_value.GetString()).second) {
      FireWebUIListener(
          callback_event,
          ConnectorError("invalid_argument",
                         "Invalid Home bootstrap permission decision."));
      return;
    }
  }

  content::WebContents* owner = web_ui()->GetWebContents();
  std::optional<HomePermissionBatchRequest> request =
      service_->GetPendingBootstrapPermission(owner);
  if (!request || request->id != args[1].GetString()) {
    FireWebUIListener(
        callback_event,
        ConnectorError("not_found",
                       "No matching Home bootstrap permission is pending."));
    return;
  }
  base::flat_set<std::string> available_connector_ids;
  for (const HomePermissionBatchItem& item : request->items) {
    available_connector_ids.insert(item.connector_id);
  }
  if (!std::ranges::all_of(selected_connector_ids,
                           [&available_connector_ids](const std::string& id) {
                             return available_connector_ids.contains(id);
                           })) {
    FireWebUIListener(
        callback_event,
        ConnectorError("invalid_argument",
                       "Invalid Home bootstrap permission decision."));
    return;
  }

  service_->ResolveBootstrapPermissions(
      owner, request->id, std::move(selected_connector_ids),
      base::BindOnce(
          [](base::WeakPtr<DaoHomeUIHandler> self, std::string callback_event,
             base::expected<void, HomeError> result) {
            if (!self) {
              return;
            }
            if (!self->HasActiveHomeOwner()) {
              self->FireWebUIListener(
                  callback_event,
                  ConnectorError("cancelled", "Dao Home is not active."));
              return;
            }
            if (!result.has_value()) {
              self->FireWebUIListener(
                  callback_event,
                  ConnectorError(
                      "approval_failed",
                      "Unable to resolve the Home source permissions."));
              return;
            }
            self->FireWebUIListener(callback_event, base::Value(true));
          },
          weak_factory_.GetWeakPtr(), callback_event));
}

void DaoHomeUIHandler::HandleOpenAgent(const base::ListValue& args) {
  if (args.empty() || !args[0].is_string() || !HasActiveHomeOwner()) {
    return;
  }
  const std::string& mode = args[0].GetString();
  if (mode == "create") {
    OpenAgentWithPrompt(IDS_DAO_HOME_CREATE_AGENT_PROMPT);
  } else if (mode == "edit" && args.size() == 2 && args[1].is_string() &&
             !args[1].GetString().empty()) {
    OpenAgentWithPrompt(IDS_DAO_HOME_EDIT_AGENT_PROMPT, {},
                        args[1].GetString());
  } else if (mode == "repair") {
    OpenAgentWithPrompt(IDS_DAO_HOME_REPAIR_AGENT_PROMPT);
  } else if (mode == "history") {
    QueryHistoryAndOpenAgent();
  }
}

void DaoHomeUIHandler::QueryHistoryAndOpenAgent() {
  Profile* profile = Profile::FromWebUI(web_ui());
  history::HistoryService* history = HistoryServiceFactory::GetForProfile(
      profile, ServiceAccessType::EXPLICIT_ACCESS);
  if (!history) {
    std::string claim_token =
        base::Uuid::GenerateRandomV4().AsLowercaseString();
    HomeBootstrapBrief brief;
    brief.locale = g_browser_process->GetApplicationLocale();
    service_->SetHistoryBootstrapBrief(web_ui()->GetWebContents()->GetWeakPtr(),
                                       claim_token, std::move(brief));
    OpenAgentWithPrompt(IDS_DAO_HOME_HISTORY_AGENT_PROMPT,
                        std::move(claim_token));
    return;
  }
  const base::Time now = base::Time::Now();
  history::QueryOptions options;
  options.begin_time = now - base::Days(30);
  options.end_time = now;
  options.max_count = 0;
  options.duplicate_policy = history::QueryOptions::KEEP_ALL_DUPLICATES;
  const std::string locale = g_browser_process->GetApplicationLocale();
  history->QueryHistory(
      std::u16string(), options,
      base::BindOnce(
          [](base::WeakPtr<DaoHomeUIHandler> self, base::Time now,
             std::string locale, history::QueryResults results) {
            if (!self || !self->HasActiveHomeOwner()) {
              return;
            }
            std::string claim_token =
                base::Uuid::GenerateRandomV4().AsLowercaseString();
            self->service_->SetHistoryBootstrapBrief(
                self->web_ui()->GetWebContents()->GetWeakPtr(), claim_token,
                BuildHomeBootstrapBrief(results, now, std::move(locale)));
            self->OpenAgentWithPrompt(IDS_DAO_HOME_HISTORY_AGENT_PROMPT,
                                      std::move(claim_token));
          },
          weak_factory_.GetWeakPtr(), now, locale),
      &history_tracker_);
}

void DaoHomeUIHandler::OpenAgentWithPrompt(int prompt_id,
                                           std::string history_claim_token,
                                           std::string edit_revision) {
  if (!HasActiveHomeOwner()) {
    service_->ClearHistoryBootstrapForClaim(history_claim_token);
    return;
  }
  BrowserWindowInterface* browser =
      GlobalBrowserCollection::GetInstance()->FindBrowserWithTab(
          web_ui()->GetWebContents());
  BrowserView* browser_view =
      browser ? BrowserView::GetBrowserViewForBrowser(browser) : nullptr;
  if (!browser_view || !browser_view->dao_agent_sidebar()) {
    service_->ClearHistoryBootstrapForClaim(history_claim_token);
    return;
  }
  base::OnceClosure on_prompt_abandoned;
  base::DictValue options;
  if (!edit_revision.empty()) {
    pending_edit_token_ = base::Uuid::GenerateRandomV4().AsLowercaseString();
    options.Set("homeEdit",
                base::DictValue()
                    .Set("frameId", web_contents()->GetPrimaryMainFrame()
                                        ->GetFrameTreeNodeId().value())
                    .Set("token", pending_edit_token_)
                    .Set("revision", std::move(edit_revision)));
  }
  if (!history_claim_token.empty()) {
    options.Set("historyClaimToken", history_claim_token);
    on_prompt_abandoned = base::BindOnce(
        [](base::WeakPtr<DaoHomeProjectService> service,
           std::string claim_token) {
          if (service) {
            service->ClearHistoryBootstrapForClaim(claim_token);
          }
        },
        service_->GetWeakPtr(), history_claim_token);
  }
  browser_view->dao_agent_sidebar()->ExpandAndSubmitPrompt(
      l10n_util::GetStringUTF16(prompt_id), /*include_page_context=*/false,
      std::move(options), std::move(on_prompt_abandoned));
  browser_view->InvalidateLayout();
}

void DaoHomeUIHandler::HandleRollback(const base::ListValue& args) {
  AllowJavascript();
  if (args.size() < 3 || !args[0].is_string() || !args[1].is_string() ||
      !args[2].is_string()) {
    return;
  }
  const std::string callback_event = args[0].GetString();
  scoped_refptr<DaoHomeMutationLease> authorization = CreateMutationLease();
  if (!authorization) {
    FireWebUIListener(callback_event,
                      ConnectorError("cancelled", "Dao Home is not active."));
    return;
  }
  service_->Rollback(
      args[1].GetString(), args[2].GetString(),
      l10n_util::GetStringUTF8(IDS_DAO_HOME_ROLLBACK_SUMMARY),
      base::BindOnce(
          [](base::WeakPtr<DaoHomeUIHandler> self, std::string callback_event,
             base::expected<HomeVersion, HomeError> result) {
            if (!self) {
              return;
            }
            if (result.has_value()) {
              self->ReplyAfterMutation(callback_event);
            } else {
              self->FireWebUIListener(
                  callback_event,
                  ConnectorError("rollback_failed",
                                 "Unable to restore the Home version."));
            }
          },
          weak_factory_.GetWeakPtr(), callback_event),
      std::move(authorization));
}

void DaoHomeUIHandler::HandleReset(const base::ListValue& args) {
  AllowJavascript();
  if (args.size() < 2 || !args[0].is_string() || !args[1].is_string()) {
    return;
  }
  const std::string callback_event = args[0].GetString();
  scoped_refptr<DaoHomeMutationLease> authorization = CreateMutationLease();
  if (!authorization) {
    FireWebUIListener(callback_event,
                      ConnectorError("cancelled", "Dao Home is not active."));
    return;
  }
  CancelAllSessions();
  service_->Reset(
      args[1].GetString(),
      base::BindOnce(
          [](base::WeakPtr<DaoHomeUIHandler> self, std::string callback_event,
             base::expected<void, HomeError> result) {
            if (!self) {
              return;
            }
            if (result.has_value()) {
              self->ReplyAfterMutation(callback_event);
            } else {
              self->FireWebUIListener(
                  callback_event,
                  ConnectorError("reset_failed",
                                 "Unable to reset the Home project."));
            }
          },
          weak_factory_.GetWeakPtr(), callback_event),
      std::move(authorization));
}

void DaoHomeUIHandler::HandleRevokeConnector(const base::ListValue& args) {
  AllowJavascript();
  if (args.size() != 3 || !args[0].is_string() || !args[1].is_string() ||
      !args[2].is_string()) {
    return;
  }
  const std::string callback_event = args[0].GetString();
  if (!HasActiveHomeOwner()) {
    FireWebUIListener(callback_event,
                      ConnectorError("cancelled", "Dao Home is not active."));
    return;
  }
  service_->RevokeConnector(
      args[2].GetString(),
      base::BindOnce(
          [](base::WeakPtr<DaoHomeUIHandler> self, std::string callback_event,
             base::expected<void, HomeError> result) {
            if (!self) {
              return;
            }
            if (result.has_value()) {
              self->ReplyAfterMutation(callback_event);
            } else {
              self->FireWebUIListener(
                  callback_event,
                  ConnectorError("disconnect_failed",
                                 "Unable to disconnect the Home source."));
            }
          },
          weak_factory_.GetWeakPtr(), callback_event),
      args[1].GetString());
}

void DaoHomeUIHandler::HandleExport(const base::ListValue& args) {
  AllowJavascript();
  if (args.size() != 2 || !args[0].is_string() || !args[1].is_bool()) {
    return;
  }
  service_->ExportProject(
      base::BindOnce(
          [](base::WeakPtr<DaoHomeUIHandler> self, std::string callback_event,
             base::expected<std::string, HomeError> result) {
            if (!self) {
              return;
            }
            if (!result.has_value()) {
              self->FireWebUIListener(
                  callback_event,
                  ConnectorError(result.error() == HomeError::kQuotaExceeded
                                     ? "quota_exceeded"
                                     : "export_failed",
                                 "Unable to export the Home project."));
              return;
            }
            self->FireWebUIListener(callback_event,
                                    base::Value(std::move(result.value())));
          },
          weak_factory_.GetWeakPtr(), args[0].GetString()),
      args[1].GetBool());
}

void DaoHomeUIHandler::HandleImport(const base::ListValue& args) {
  AllowJavascript();
  if (args.size() != 3 || !args[0].is_string() || !args[1].is_string() ||
      !args[2].is_string()) {
    return;
  }
  const std::string callback_event = args[0].GetString();
  const std::string& base_revision = args[1].GetString();
  const std::string& package_json = args[2].GetString();
  scoped_refptr<DaoHomeMutationLease> authorization = CreateMutationLease();
  if (!authorization) {
    FireWebUIListener(callback_event,
                      ConnectorError("cancelled", "Dao Home is not active."));
    return;
  }
  base::WeakPtr<DaoHomeProjectService> service = service_->GetWeakPtr();
  service_->GetSnapshot(base::BindOnce(
      [](base::WeakPtr<DaoHomeUIHandler> self, std::string callback_event,
         std::string base_revision, std::string package_json,
         scoped_refptr<DaoHomeMutationLease> authorization,
         base::WeakPtr<DaoHomeProjectService> service, HomeSnapshot snapshot) {
        if (!self) {
          return;
        }
        if (!authorization->IsValid()) {
          self->FireWebUIListener(
              callback_event,
              ConnectorError("cancelled", "Dao Home is not active."));
          return;
        }
        if (snapshot.revision != base_revision) {
          self->FireWebUIListener(
              callback_event,
              ConnectorError("stale_revision", "The Home project changed."));
          return;
        }
        self->service_->ImportProject(
            base_revision, package_json,
            l10n_util::GetStringUTF8(IDS_DAO_HOME_IMPORT_SUMMARY),
            base::BindOnce(
                [](base::WeakPtr<DaoHomeUIHandler> self,
                   std::string callback_event,
                   scoped_refptr<DaoHomeMutationLease> authorization,
                   base::WeakPtr<DaoHomeProjectService> service,
                   base::expected<HomeDraft, HomeError> draft) {
                  if (!self) {
                    if (draft.has_value()) {
                      DiscardDraftWithoutReply(service, draft->id);
                    }
                    return;
                  }
                  if (!draft.has_value()) {
                    self->FireWebUIListener(
                        callback_event,
                        ConnectorError("import_failed",
                                       "Unable to import the Home project."));
                    return;
                  }
                  HomeDraft imported_draft = std::move(draft.value());
                  if (!authorization->IsValid()) {
                    self->DiscardDraftAndReply(
                        imported_draft.id, std::move(callback_event),
                        ConnectorError("cancelled", "Dao Home is not active."));
                    return;
                  }
                  const std::string draft_id = imported_draft.id;
                  const std::string entry = imported_draft.manifest.entry;
                  self->PreviewDraftForAgent(
                      draft_id, entry,
                      HomePreviewRequirements(),
                      base::BindOnce(
                          [](base::WeakPtr<DaoHomeUIHandler> self,
                             std::string callback_event,
                             scoped_refptr<DaoHomeMutationLease> authorization,
                             base::WeakPtr<DaoHomeProjectService> service,
                             HomeDraft imported_draft,
                             base::Value preview_result) {
                            if (!self) {
                              DiscardDraftWithoutReply(service,
                                                       imported_draft.id);
                              return;
                            }
                            const base::DictValue* preview =
                                preview_result.GetIfDict();
                            if (!authorization->IsValid()) {
                              self->DiscardDraftAndReply(
                                  imported_draft.id, std::move(callback_event),
                                  ConnectorError("cancelled",
                                                 "Dao Home is not active."));
                              return;
                            }
                            if (!preview ||
                                !preview->FindBool("valid").value_or(false)) {
                              self->DiscardDraftAndReply(
                                  imported_draft.id, std::move(callback_event),
                                  std::move(preview_result));
                              return;
                            }
                            self->service_->PublishPreviewedDraft(
                                imported_draft, HomeRevisionKind::kImport,
                                base::BindOnce(
                                    [](base::WeakPtr<DaoHomeUIHandler> self,
                                       std::string callback_event,
                                       std::string draft_id,
                                       base::WeakPtr<DaoHomeProjectService>
                                           service,
                                       base::expected<HomeVersion, HomeError>
                                           result) {
                                      if (!self) {
                                        if (!result.has_value()) {
                                          DiscardDraftWithoutReply(service,
                                                                   draft_id);
                                        }
                                        return;
                                      }
                                      if (result.has_value()) {
                                        self->ReplyAfterMutation(
                                            callback_event);
                                      } else {
                                        self->DiscardDraftAndReply(
                                            std::move(draft_id),
                                            std::move(callback_event),
                                            ConnectorError(
                                                "import_failed",
                                                "Unable to publish the "
                                                "imported Home project."));
                                      }
                                    },
                                    self, callback_event, imported_draft.id,
                                    service),
                                authorization);
                          },
                          self, callback_event, authorization, service,
                          std::move(imported_draft)));
                },
                self, callback_event, authorization, service));
      },
      weak_factory_.GetWeakPtr(), callback_event, base_revision, package_json,
      authorization, service));
}

bool DaoHomeUIHandler::HasActiveHomeOwner() const {
  content::WebContents* owner = web_contents();
  BrowserWindowInterface* browser =
      owner ? GlobalBrowserCollection::GetInstance()->FindBrowserWithTab(owner)
            : nullptr;
  return owner && browser &&
         owner->GetVisibility() != content::Visibility::HIDDEN &&
         browser->GetTabStripModel()->GetActiveWebContents() == owner &&
         owner->GetLastCommittedURL().SchemeIs(content::kChromeUIScheme) &&
         owner->GetLastCommittedURL().host() == kHomeHost;
}

bool DaoHomeUIHandler::CanAccessDraft(const std::string& draft_id) const {
  return DaoHomeExternalService::Get()->CanAccessDraft(web_contents(),
                                                       draft_id);
}

bool DaoHomeUIHandler::CanAccessPermission(
    const HomePermissionBatchRequest& request) const {
  return CanAccessDraft(request.draft_id) &&
         (!request.agent_authorization ||
          (HasActiveHomeOwner() && request.agent_authorization->IsValid() &&
           request.agent_authorization->IsBoundTo(
               document_mutation_lease_.get())));
}

bool DaoHomeUIHandler::CanUseCollection(const HomeCollectionKey& key) const {
  return HasActiveHomeOwner() &&
         (key.draft_id.empty() ||
          (CanAccessDraft(key.draft_id) &&
           service_->IsDraftConnectorApproved(key.draft_id, key.connector_id)));
}

void DaoHomeUIHandler::HandleStartConnector(bool draft,
                                            const base::ListValue& args) {
  AllowJavascript();
  if (args.size() < 4 || !args[0].is_string() || !args[1].is_string() ||
      !args[2].is_string()) {
    return;
  }
  const std::string scope = args[1].GetString();
  const std::string id = args[2].GetString();
  const char* stage = draft ? "draft_start" : "start";
  if (!HasActiveHomeOwner() || (draft && !CanAccessDraft(scope))) {
    ReplyConnectorWithDiagnostic(
        args[0].GetString(), scope, id, stage,
        ConnectorError("cancelled", "Dao Home is not active."));
    return;
  }
  CollectionMode mode = CollectionMode::kDefault;
  if (args.size() > 4) {
    if (args[4].GetIfBool().value_or(false)) {
      mode = CollectionMode::kFresh;
    } else if (args[4].is_string() && args[4].GetString() == "cache-only") {
      mode = CollectionMode::kCacheOnly;
    }
  }
  auto ready = base::BindOnce(
      [](base::WeakPtr<DaoHomeUIHandler> self, bool draft, int generation,
         std::string callback, std::string scope, std::string id,
         std::string stage, base::Value input, CollectionMode mode,
         base::expected<HomeConnectorBundle, HomeError> bundle) {
        if (!self) {
          return;
        }
        const int current = draft ? self->draft_collection_generation_
                                  : self->collection_generation_;
        if (current != generation || !self->HasActiveHomeOwner() ||
            (draft && !self->CanAccessDraft(scope))) {
          self->ReplyConnectorWithDiagnostic(
              callback, scope, id, stage,
              ConnectorError("cancelled", "Dao Home is not active."));
          return;
        }
        if (draft && !self->service_->IsDraftConnectorApproved(scope, id)) {
          self->ReplyConnectorWithDiagnostic(
              callback, scope, id, stage,
              ConnectorError(
                  "permission_required",
                  "This exact Home draft source has not been approved."));
          return;
        }
        if (!bundle.has_value()) {
          self->ReplyConnectorWithDiagnostic(
              callback, scope, id, stage,
              ConnectorError(draft ? "invalid_draft" : "stale_revision",
                             "The Home connector revision is unavailable."));
          return;
        }
        if (!draft && !bundle->granted) {
          self->ReplyConnectorWithDiagnostic(
              callback, scope, id, stage,
              ConnectorError("permission_required",
                             "This Home source has not been connected."));
          return;
        }
        self->StartCollection(callback, draft ? scope : std::string(),
                              std::move(*bundle), std::move(input), mode);
      },
      weak_factory_.GetWeakPtr(), draft,
      draft ? draft_collection_generation_ : collection_generation_,
      args[0].GetString(), scope, id, std::string(stage), args[3].Clone(),
      mode);
  if (draft) {
    service_->GetApprovedDraftConnectorBundle(scope, id, std::move(ready));
  } else {
    service_->GetConnectorBundle(scope, id, std::move(ready));
  }
}

void DaoHomeUIHandler::RememberDisplayedSource(const HomeCollectionKey& key) {
  // Several inputs for the same connector can still be visible in one document.
  if (std::ranges::none_of(displayed_sources_, [&](const DisplayedSource& item) {
        return IsSameSource(item.key, key);
      })) {
    displayed_sources_.push_back({key});
  }
}

void DaoHomeUIHandler::OnSourceSessionsEnded(
    base::FunctionRef<bool(const HomeCollectionKey&)> matches,
    const char* reason) {
  for (auto& item : active_collections_) {
    if (matches(item.key) && !item.session_end_reason) {
      item.session_end_reason = reason;
      item.executor->FailPendingCallForSessionChange();
    }
  }
  std::erase_if(retained_collections_,
                [&](const Collection& item) { return matches(item.key); });
  const bool sign_in = std::string_view(reason) == "auth_required";
  std::erase_if(displayed_sources_, [&](DisplayedSource& item) {
    if (!matches(item.key) || (sign_in && item.revoked_for_sign_in)) {
      return false;
    }
    RevokeDisplayedSource(item.key);
    // Keep the mark so the reloaded document is not reset again.
    item.revoked_for_sign_in = sign_in;
    return !sign_in;
  });
}

void DaoHomeUIHandler::RevokeDisplayedSource(const HomeCollectionKey& key) {
  if (IsJavascriptAllowed()) {
    FireWebUIListener(
        "dao-home-source-invalidated",
        base::Value(key.draft_id.empty() ? key.revision : key.draft_id),
        base::Value(key.connector_id));
  }
}

void DaoHomeUIHandler::StartCollection(const std::string& callback_event,
                                       std::string draft_id,
                                       HomeConnectorBundle bundle,
                                       base::Value input,
                                       CollectionMode mode) {
  const auto& revision = bundle.revision;
  const std::string scope = draft_id.empty() ? revision : draft_id;
  const char* stage = draft_id.empty() ? "start" : "draft_start";
  auto json = base::WriteJson(input);
  if (!json) {
    ReplyConnectorWithDiagnostic(
        callback_event, scope, bundle.connector.id, stage,
        ConnectorError("invalid_argument",
                       "The Home connector input is invalid."));
    return;
  }
  HomeCollectionKey key{
      draft_id,
      revision,
      bundle.connector.id,
      HomeConnectorFingerprint(bundle.connector, bundle.limits,
                               bundle.module_source, bundle.schema_source),
      base::HexEncode(crypto::SHA256HashString(*json)),
      bundle.connector.permissions.origins};
  if (mode != CollectionMode::kFresh) {
    bool stale = false;
    auto cached = service_->GetCachedCollection(key, &stale);
    if (!cached) {
      for (const auto& item : retained_collections_) {
        const auto age =
            DaoHomeProjectService::GetCollectionAge(item.collected_at);
        // Retained media stays resolvable after site data changes, but it is
        // no longer served as a cached result.
        if (item.key == key && item.media_result &&
            age != DaoHomeProjectService::CollectionAge::kExpired &&
            DaoHomeProjectService::SourceUnchangedSince(item.watches,
                                                        item.started_at)) {
          cached = item.media_result->Clone();
          stale = age == DaoHomeProjectService::CollectionAge::kStale;
          break;
        }
      }
    }
    if (cached) {
      RememberDisplayedSource(key);
      ReplyConnector(callback_event,
                     base::Value(base::DictValue()
                                     .Set("cached", std::move(*cached))
                                     .Set("stale", stale)));
      return;
    }
    if (mode == CollectionMode::kCacheOnly) {
      const bool previous_session =
          std::ranges::any_of(active_collections_, [&](const Collection& item) {
            return item.key == key && item.session_end_reason;
          });
      ReplyConnector(callback_event, base::Value(base::DictValue()
                                                     .Set("cache_miss", true)
                                                     .Set("previous_session",
                                                          previous_session)));
      return;
    }
  }
  for (auto& item : active_collections_) {
    if (item.key.draft_id == draft_id && item.key.revision == revision &&
        item.key.connector_id == key.connector_id) {
      item.executor->Cancel();
    }
  }
  std::erase_if(active_collections_,
                [](const auto& item) { return !item.executor->running(); });
  if (active_collections_.size() >= kMaxActiveConnectorExecutors) {
    ReplyConnectorWithDiagnostic(
        callback_event, scope, key.connector_id, stage,
        ConnectorError("temporarily_unavailable",
                       "All Home connector slots are busy."));
    return;
  }
  auto watches = service_->WatchSourceData(
      Profile::FromWebUI(web_ui())->GetDefaultStoragePartition(), key);
  auto& item = active_collections_.emplace_back(
      Collection{key, std::make_unique<DaoHomeConnectorExecutor>(), {}, {},
                 std::move(watches), base::TimeTicks::Now()});
  item.executor->Start(web_contents(), Profile::FromWebUI(web_ui()), revision,
                       std::move(bundle.connector), bundle.limits,
                       std::move(bundle.module_source),
                       std::move(bundle.schema_source), std::move(input),
                       base::BindOnce(&DaoHomeUIHandler::ReplyCollection,
                                      weak_factory_.GetWeakPtr(),
                                      callback_event, key, scope, stage),
                       service_->BeginSourceRead(item.watches));
}

void DaoHomeUIHandler::HandleCancelConnector(const base::ListValue& args) {
  if (args.size() == 1 && args[0].is_string()) {
    if (auto* item = FindCollection(args[0].GetString())) {
      item->executor->Cancel();
    }
  }
}

void DaoHomeUIHandler::HandleCallConnectorPage(const base::ListValue& args) {
  AllowJavascript();
  if (args.size() < 4 || !args[0].is_string() || !args[1].is_string() ||
      !args[2].is_string() || !args[3].is_list()) {
    return;
  }
  const std::string callback_event = args[0].GetString();
  const std::string execution_id = args[1].GetString();
  const std::string operation = args[2].GetString();
  DaoHomeConnectorExecutor* executor = FindConnectorExecutor(execution_id);
  if (!executor) {
    ReplyConnector(
        callback_event,
        ConnectorError("cancelled", "The Home connector session ended."));
    return;
  }
  const std::string revision = executor->revision();
  const std::string connector_id = executor->connector_id();
  base::ListValue arguments = args[3].GetList().Clone();
  service_->GetSnapshot(base::BindOnce(
      [](base::WeakPtr<DaoHomeUIHandler> self, std::string callback_event,
         std::string execution_id, std::string operation,
         base::ListValue arguments, std::string revision,
         std::string connector_id, HomeSnapshot snapshot) {
        if (!self) {
          return;
        }
        auto* collection = self->FindCollection(execution_id);
        auto* executor = collection ? collection->executor.get() : nullptr;
        if (!executor || snapshot.revision != executor->revision() ||
            !self->CanUseCollection(collection->key)) {
          if (executor) {
            executor->Cancel();
          }
          self->ReplyConnectorWithDiagnostic(
              callback_event, revision, connector_id, "page_call",
              ConnectorError("cancelled", "The Home revision changed."));
          return;
        }
        if (collection->session_end_reason) {
          self->ReplyCollection(
              callback_event, collection->key, revision, "page_call",
              ConnectorError("session_changed",
                             "The Home source session changed."));
          return;
        }
        executor->CallPage(
            execution_id, operation, std::move(arguments),
            base::BindOnce(&DaoHomeUIHandler::ReplyCollection, self,
                           std::move(callback_event), collection->key,
                           std::move(revision), "page_call"));
      },
      weak_factory_.GetWeakPtr(), callback_event, execution_id, operation,
      std::move(arguments), revision, connector_id));
}

void DaoHomeUIHandler::HandleFinishConnector(const base::ListValue& args) {
  AllowJavascript();
  if (args.size() < 3 || !args[0].is_string() || !args[1].is_string()) {
    return;
  }
  const std::string callback_event = args[0].GetString();
  const std::string execution_id = args[1].GetString();
  DaoHomeConnectorExecutor* executor = FindConnectorExecutor(execution_id);
  if (!executor) {
    ReplyConnector(
        callback_event,
        ConnectorError("cancelled", "The Home connector session ended."));
    return;
  }
  const std::string revision = executor->revision();
  const std::string connector_id = executor->connector_id();
  base::Value result = args[2].Clone();
  service_->GetSnapshot(base::BindOnce(
      [](base::WeakPtr<DaoHomeUIHandler> self, std::string callback_event,
         std::string execution_id, base::Value result, std::string revision,
         std::string connector_id, HomeSnapshot snapshot) {
        if (!self) {
          return;
        }
        auto* collection = self->FindCollection(execution_id);
        auto* executor = collection ? collection->executor.get() : nullptr;
        if (!executor || snapshot.revision != executor->revision() ||
            !self->CanUseCollection(collection->key)) {
          if (executor) {
            executor->Cancel();
          }
          self->ReplyConnectorWithDiagnostic(
              callback_event, revision, connector_id, "finish",
              ConnectorError("cancelled", "The Home revision changed."));
          return;
        }
        if (collection->session_end_reason) {
          executor->Cancel();
          self->ReplyCollection(
              callback_event, collection->key, revision, "finish",
              ConnectorError("session_changed",
                             "The Home source session changed."));
          return;
        }
        HomeCollectionKey key = collection->key;
        executor->Finish(
            execution_id, std::move(result),
            base::BindOnce(&DaoHomeUIHandler::OnCollectionFinished, self,
                           std::move(callback_event), std::move(key),
                           execution_id));
      },
      weak_factory_.GetWeakPtr(), callback_event, execution_id,
      std::move(result), revision, connector_id));
}

void DaoHomeUIHandler::OnCollectionFinished(std::string callback_event,
                                            HomeCollectionKey key,
                                            std::string execution_id,
                                            base::Value response) {
  service_->CheckSourceCookieExpiry();
  const base::Value* value = response.GetDict().Find("result");
  auto it = std::ranges::find_if(active_collections_, [&](const auto& item) {
    return item.executor->OwnsExecution(execution_id);
  });
  const char* session_end_reason = nullptr;
  if (value && it == active_collections_.end()) {
    response = ConnectorError("cancelled", "The Home connector session ended.");
  } else if (value) {
    session_end_reason = it->session_end_reason;
    if (session_end_reason) {
      response =
          ConnectorError("session_changed", "The Home source session changed.");
    } else if (!CanUseCollection(key)) {
      response =
          ConnectorError("cancelled", "The Home connector session ended.");
    } else {
      // Site data that changed during the read is delivered, but not reused.
      const bool cacheable = DaoHomeProjectService::SourceUnchangedSince(
          it->watches, it->started_at);
      if (std::erase_if(sign_in_required_, [&](const HomeCollectionKey& item) {
            return IsSameSource(item, key);
          })) {
        // The site accepts the session again, so a later sign-out may reset
        // documents that show it.
        for (auto& source : displayed_sources_) {
          if (std::ranges::any_of(source.key.origins,
                                  [&](const url::Origin& origin) {
                                    return std::ranges::contains(key.origins,
                                                                 origin);
                                  })) {
            source.revoked_for_sign_in = false;
          }
        }
      }
      RememberDisplayedSource(key);
      if (cacheable) {
        service_->CacheCollection(key, *value, it->watches);
      }
      for (auto& previous : retained_collections_) {
        if (key == previous.key) {
          previous.media_result.reset();
        }
      }
      if (it->executor->has_media()) {
        if (cacheable) {
          it->media_result = value->Clone();
        }
        it->collected_at = base::Time::Now();
        retained_collections_.push_back(std::move(*it));
        size_t bytes = 0;
        for (const auto& item : retained_collections_) {
          bytes += item.executor->retained_media_bytes();
        }
        while (retained_collections_.size() > kMaxRetainedConnectorExecutors ||
               bytes > kMaxRetainedMediaBytes) {
          bytes -=
              retained_collections_.front().executor->retained_media_bytes();
          retained_collections_.erase(retained_collections_.begin());
        }
      }
    }
    active_collections_.erase(it);
  }
  if (session_end_reason) {
    ReplyConnectorWithDiagnostic(
        callback_event, key.draft_id.empty() ? key.revision : key.draft_id,
        key.connector_id, "finish", std::move(response), session_end_reason);
  } else {
    ReplyCollection(callback_event, key, key.revision, "finish",
                    std::move(response));
  }
}

void DaoHomeUIHandler::HandleResolveMedia(const base::ListValue& args) {
  AllowJavascript();
  if (args.size() < 2 || !args[0].is_string() || !args[1].is_string()) {
    return;
  }
  service_->GetSnapshot(base::BindOnce(
      [](base::WeakPtr<DaoHomeUIHandler> self, std::string callback_event,
         std::string handle, std::string draft_id, bool check_only,
         HomeSnapshot snapshot) {
        if (!self) {
          return;
        }
        const auto* item = self->FindMediaCollection(handle, draft_id);
        if (!item || item->key.revision != snapshot.revision) {
          self->ReplyConnector(
              callback_event,
              ConnectorError("not_found",
                             "The Home media handle is unavailable."));
          return;
        }
        if (check_only) {
          self->ReplyConnector(callback_event, base::Value(true));
          return;
        }
        item->executor->ResolveMedia(
            handle, base::BindOnce(&DaoHomeUIHandler::ReplyCollection, self,
                                   std::move(callback_event), item->key,
                                   item->key.revision, "media"));
      },
      weak_factory_.GetWeakPtr(), args[0].GetString(), args[1].GetString(),
      args.size() > 2 && args[2].is_string() ? args[2].GetString()
                                             : std::string(),
      args.size() > 3 && args[3].GetIfBool().value_or(false)));
}

void DaoHomeUIHandler::HandleCompleteAgentConnector(
    const base::ListValue& args) {
  if (args.size() < 2 || !args[0].is_string() ||
      args[0].GetString() != agent_connector_request_id_ ||
      !agent_connector_callback_) {
    return;
  }
  agent_connector_timeout_.Stop();
  agent_connector_request_id_.clear();
  agent_connector_id_.clear();
  agent_connector_draft_id_.clear();
  ConnectorCallback callback = std::move(agent_connector_callback_);
  std::move(callback).Run(args[1].Clone());
}

void DaoHomeUIHandler::HandleNotifyAgentPreviewLoaded(
    const base::ListValue& args) {
  if (args.empty() || !args[0].is_string() ||
      args[0].GetString() != agent_preview_request_id_ ||
      !agent_preview_callback_) {
    return;
  }
  if (!HasActiveHomeOwner()) {
    CancelAgentPreview("cancelled", "Dao Home is not active.");
    return;
  }
  if (!screenshot_for_review_.empty()) {
    return;
  }
  // A newly started card read can supersede an in-flight layout inspection.
  ++agent_preview_activity_;
  if (args.size() > 1 && args[1].GetIfBool() == false) {
    agent_preview_settle_timer_.Stop();
    return;
  }
  if (agent_preview_requirements_.inspect && args.size() > 2 &&
      args[2].is_dict()) {
    const auto& reads = args[2].GetDict();
    agent_preview_source_successes_ =
        std::clamp(reads.FindInt("succeeded").value_or(0), 0, 4096);
    agent_preview_source_failures_ =
        std::clamp(reads.FindInt("failed").value_or(0), 0, 4096);
  }
  agent_preview_settle_timer_.Start(
      FROM_HERE, base::Milliseconds(100),
      base::BindOnce(&DaoHomeUIHandler::FinishAgentPreviewAfterLoad,
                     weak_factory_.GetWeakPtr()));
}

void DaoHomeUIHandler::OnDidAddMessageToConsole(
    content::RenderFrameHost* source_frame,
    blink::mojom::ConsoleMessageLevel log_level,
    const std::u16string&,
    int32_t,
    const std::u16string&,
    const std::optional<std::u16string>&) {
  if ((!agent_preview_callback_ && !agent_preview_retained_) || !source_frame ||
      log_level != blink::mojom::ConsoleMessageLevel::kError) {
    return;
  }
  const GURL& url = source_frame->GetLastCommittedURL();
  if (!url.SchemeIs(content::kChromeUIUntrustedScheme) ||
      url.host() != kHomeAppHost || url.path().size() < 2) {
    return;
  }
  std::optional<ProjectResourcePath> parsed =
      ParseResourcePath(url.path().substr(1));
  if (parsed && parsed->preview && parsed->id == agent_preview_draft_id_) {
    agent_preview_runtime_failed_ = true;
    if (external_preview_valid_) {
      CancelAgentPreview(
          "runtime_error",
          "The generated Home application failed during preview.");
    }
  }
}

void DaoHomeUIHandler::DidFinishNavigation(
    content::NavigationHandle* navigation) {
  if ((!agent_preview_callback_ && !agent_preview_retained_) || !navigation ||
      navigation->IsInPrimaryMainFrame()) {
    return;
  }
  const GURL& url = navigation->GetURL();
  std::optional<ProjectResourcePath> parsed;
  if (url.SchemeIs(content::kChromeUIUntrustedScheme) &&
      url.host() == kHomeAppHost && url.path().size() >= 2) {
    parsed = ParseResourcePath(url.path().substr(1));
  }
  const bool is_expected_preview =
      parsed && parsed->preview && parsed->id == agent_preview_draft_id_ &&
      base::UnescapeURLComponent(
          parsed->resource,
          base::UnescapeRule::URL_SPECIAL_CHARS_EXCEPT_PATH_SEPARATORS |
              base::UnescapeRule::PATH_SEPARATORS |
              base::UnescapeRule::SPACES) == agent_preview_entry_;
  if (!agent_preview_frame_tree_node_id_) {
    if (!is_expected_preview) {
      return;
    }
    agent_preview_frame_tree_node_id_ = navigation->GetFrameTreeNodeId();
    agent_preview_runtime_failed_ =
        !navigation->HasCommitted() || navigation->IsErrorPage();
    return;
  }
  if (navigation->GetFrameTreeNodeId() == agent_preview_frame_tree_node_id_ &&
      (!navigation->IsSameDocument() || !is_expected_preview ||
       !navigation->HasCommitted() || navigation->IsErrorPage())) {
    agent_preview_runtime_failed_ = true;
    if (external_preview_valid_) {
      CancelAgentPreview("runtime_error", "The Home preview frame changed.");
    }
  }
}

void DaoHomeUIHandler::FrameDeleted(
    content::FrameTreeNodeId frame_tree_node_id) {
  if ((agent_preview_retained_ || agent_preview_requirements_.inspect) &&
      frame_tree_node_id == agent_preview_frame_tree_node_id_) {
    CancelAgentPreview("cancelled", "The Home preview frame was removed.");
  }
}

void DaoHomeUIHandler::PrimaryPageChanged(content::Page&) {
  selection_document_id_.clear();
  InvalidateDocumentMutationLease();
  CancelAllSessions();
}

void DaoHomeUIHandler::OnVisibilityChanged(content::Visibility visibility) {
  if (visibility == content::Visibility::HIDDEN) {
    InvalidateDocumentMutationLease();
    CancelAllSessions();
  }
  if (IsJavascriptAllowed()) {
    // Renderer visibility cannot distinguish occlusion from an inactive owner.
    FireWebUIListener("dao-home-session-active-changed");
  }
}

void DaoHomeUIHandler::WebContentsDestroyed() {
  InvalidateDocumentMutationLease();
  CancelAllSessions();
}

void DaoHomeUIHandler::HandleRecordRuntimeError(const base::ListValue& args) {
  if (args.size() < 2 || !args[0].is_string() || !args[1].is_string() ||
      !HasActiveHomeOwner()) {
    return;
  }
  const std::string revision = args[0].GetString();
  const std::string kind = args[1].GetString();
  if (kind != "error" && kind != "unhandled_rejection") {
    return;
  }
  if ((agent_preview_retained_ || agent_preview_requirements_.inspect) &&
      revision == agent_preview_draft_id_) {
    CancelAgentPreview("runtime_error",
                       "The generated Home application failed during preview.");
    HomeDiagnostic diagnostic;
    diagnostic.revision = revision;
    diagnostic.stage = "runtime";
    diagnostic.code = kind;
    diagnostic.detail = "The generated Home preview failed.";
    service_->RecordDiagnostic(std::move(diagnostic));
    return;
  }
  service_->GetSnapshot(base::BindOnce(
      [](base::WeakPtr<DaoHomeUIHandler> self, std::string revision,
         std::string kind, HomeSnapshot snapshot) {
        if (!self || snapshot.revision != revision ||
            !self->HasActiveHomeOwner()) {
          return;
        }
        HomeDiagnostic diagnostic;
        diagnostic.revision = std::move(revision);
        diagnostic.stage = "runtime";
        diagnostic.code = std::move(kind);
        diagnostic.detail = "The generated Home application failed.";
        self->service_->RecordDiagnostic(std::move(diagnostic));
      },
      weak_factory_.GetWeakPtr(), revision, kind));
}

void DaoHomeUIHandler::HandleCancelSession(const base::ListValue& args) {
  InvalidateDocumentMutationLease();
  CancelAllSessions();
}

void DaoHomeUIHandler::CancelAgentSession() {
  CancelAgentConnector("cancelled", "The Home connector session ended.");
  CancelAgentPreview("cancelled", "The Home preview session ended.");
  CancelDraftCollections({});
}

void DaoHomeUIHandler::CancelAllSessions() {
  selection_ = {};
  ++collection_generation_;
  for (auto& item : active_collections_) {
    item.executor->Cancel();
  }
  active_collections_.clear();
  retained_collections_.clear();
  displayed_sources_.clear();
  sign_in_required_.clear();
  CancelAgentSession();
}

void DaoHomeUIHandler::HandleSetSelection(const base::ListValue& args) {
  selection_ = {};
  if (args.size() != 2 || !args[0].is_string() || !args[1].is_string() ||
      !HasActiveHomeOwner()) {
    return;
  }
  const std::string& node_id = args[1].GetString();
  if (node_id.empty() || !IsValidHomeNodeId(node_id)) {
    return;
  }
  selection_ = {args[0].GetString(), node_id};
}

HomeSelection DaoHomeUI::GetSelection() const {
  return handler_ ? handler_->selection() : HomeSelection{};
}

std::optional<HomeSelection> DaoHomeUIHandler::ResolvePickedSelection(
    const base::Value& pick) const {
  const auto* value = pick.GetIfDict();
  const auto* document = value ? value->FindString("documentId") : nullptr;
  const auto* revision = value ? value->FindString("revision") : nullptr;
  const auto* node = value ? value->FindString("nodeId") : nullptr;
  if (!document || document->empty() || *document != selection_document_id_ ||
      !revision || revision->empty() || *revision != selection_revision_ ||
      !node || !IsValidHomeNodeId(*node) || !HasActiveHomeOwner()) {
    return std::nullopt;
  }
  // An unmapped pick must suppress the implicit last-click fallback as well.
  return HomeSelection{*revision, *node};
}

std::optional<HomeSelection> DaoHomeUI::ResolvePickedSelection(
    const base::Value& pick) const {
  return handler_ ? handler_->ResolvePickedSelection(pick) : std::nullopt;
}

void DaoHomeUIHandler::HandleOpenNavigation(const base::ListValue& args) {
  if (args.empty() || !args[0].is_string() || !HasActiveHomeOwner()) {
    return;
  }
  GURL url(args[0].GetString());
  if (!url.is_valid() || !url.SchemeIsHTTPOrHTTPS()) {
    return;
  }
  BrowserWindowInterface* browser =
      GlobalBrowserCollection::GetInstance()->FindBrowserWithTab(
          web_ui()->GetWebContents());
  if (!browser) {
    return;
  }
  NavigateParams params(browser, url, ui::PAGE_TRANSITION_LINK);
  params.disposition = WindowOpenDisposition::NEW_FOREGROUND_TAB;
  Navigate(&params);
}

void DaoHomeUIHandler::ReplyConnector(const std::string& callback_event,
                                      base::Value result) {
  FireWebUIListener(callback_event, std::move(result));
}

void DaoHomeUIHandler::ReplyCollection(const std::string& callback_event,
                                       const HomeCollectionKey& key,
                                       const std::string& scope,
                                       const std::string& stage,
                                       base::Value result) {
  const auto* value = result.GetIfDict();
  const auto* code = value ? value->FindString("code") : nullptr;
  if (code && *code == "auth_required" && value->FindString("error")) {
    if (std::ranges::none_of(sign_in_required_,
                             [&](const HomeCollectionKey& item) {
                               return IsSameSource(item, key);
                             })) {
      sign_in_required_.push_back(key);
    }
    service_->InvalidateSourceSession(key.origins);
  }
  const char* reason = nullptr;
  if (code && *code == "session_changed") {
    for (const auto& item : active_collections_) {
      if (item.key == key && item.session_end_reason) {
        reason = item.session_end_reason;
        break;
      }
    }
  }
  ReplyConnectorWithDiagnostic(
      callback_event, key.draft_id.empty() ? scope : key.draft_id,
      key.connector_id, stage, std::move(result), reason);
}

void DaoHomeUIHandler::ReplyConnectorWithDiagnostic(
    const std::string& callback_event,
    const std::string& revision,
    const std::string& connector_id,
    const std::string& stage,
    base::Value result,
    const char* reason) {
  const base::DictValue* value = result.GetIfDict();
  const std::string* code = value ? value->FindString("code") : nullptr;
  const std::string* detail = value ? value->FindString("error") : nullptr;
  if (code && detail) {
    HomeDiagnostic diagnostic;
    diagnostic.revision = revision;
    diagnostic.connector_id = connector_id;
    diagnostic.stage = stage;
    diagnostic.code = *code;
    diagnostic.detail = *detail;
    if (reason) {
      diagnostic.reason = reason;
    }
    service_->RecordDiagnostic(std::move(diagnostic));
  }
  ReplyConnector(callback_event, std::move(result));
}

void DaoHomeUIHandler::ReplySnapshot(const std::string& callback_event,
                                     HomeSnapshot snapshot) {
  if (selection_document_id_.empty() || selection_revision_ != snapshot.revision) {
    selection_document_id_ = base::Uuid::GenerateRandomV4().AsLowercaseString();
    selection_revision_ = snapshot.revision;
  }
  auto response = SnapshotToValue(snapshot);
  response.Set("selectionDocumentId", selection_document_id_);
  FireWebUIListener(callback_event, base::Value(std::move(response)));
}

void DaoHomeUIHandler::ReplyVersions(const std::string& callback_event,
                                     std::vector<HomeVersion> versions) {
  base::ListValue values;
  for (const HomeVersion& version : versions) {
    values.Append(VersionToValue(version));
  }
  FireWebUIListener(callback_event, base::Value(std::move(values)));
}

void DaoHomeUIHandler::ReplyAfterMutation(const std::string& callback_event) {
  service_->GetSnapshot(base::BindOnce(&DaoHomeUIHandler::ReplySnapshot,
                                       weak_factory_.GetWeakPtr(),
                                       callback_event));
}

void DaoHomeUIHandler::DiscardDraftAndReply(std::string draft_id,
                                            std::string callback_event,
                                            base::Value result) {
  service_->DiscardDraft(
      draft_id,
      base::BindOnce(
          [](base::WeakPtr<DaoHomeUIHandler> self, std::string callback_event,
             base::Value result, base::expected<void, HomeError>) {
            if (self) {
              self->FireWebUIListener(callback_event, std::move(result));
            }
          },
          weak_factory_.GetWeakPtr(), std::move(callback_event),
          std::move(result)));
}

void DaoHomeUIHandler::OnProjectChanged() {
  selection_document_id_.clear();
  pending_edit_token_.clear();
  edit_resume_token_.clear();
  external_session_ready_ = false;
  ++external_session_generation_;
  CancelAllSessions();
  if (IsJavascriptAllowed()) {
    FireWebUIListener("dao-home-project-changed");
  }
}

void DaoHomeUIHandler::CancelDraftCollections(const std::string& draft_id) {
  ++draft_collection_generation_;
  auto matches = [&](const Collection& item) {
    return !item.key.draft_id.empty() &&
           (draft_id.empty() || item.key.draft_id == draft_id);
  };
  for (auto& item : active_collections_) {
    if (matches(item)) {
      item.executor->Cancel();
    }
  }
  std::erase_if(active_collections_, matches);
  std::erase_if(retained_collections_, matches);
  std::erase_if(displayed_sources_, [&](const DisplayedSource& source) {
    return !source.key.draft_id.empty() &&
           (draft_id.empty() || source.key.draft_id == draft_id);
  });
}

DaoHomeUIHandler::Collection* DaoHomeUIHandler::FindCollection(
    const std::string& execution_id) {
  service_->CheckSourceCookieExpiry();
  for (auto& item : active_collections_) {
    if (item.executor->OwnsExecution(execution_id)) {
      return &item;
    }
  }
  return nullptr;
}

DaoHomeConnectorExecutor* DaoHomeUIHandler::FindConnectorExecutor(
    const std::string& execution_id) {
  auto* item = FindCollection(execution_id);
  return item ? item->executor.get() : nullptr;
}

const DaoHomeUIHandler::Collection* DaoHomeUIHandler::FindMediaCollection(
    const std::string& handle,
    const std::string& draft_id) {
  service_->CheckSourceCookieExpiry();
  for (const auto& item : retained_collections_) {
    if (item.key.draft_id == draft_id &&
        item.executor->OwnsMediaHandle(handle) &&
        DaoHomeProjectService::GetCollectionAge(item.collected_at) !=
            DaoHomeProjectService::CollectionAge::kExpired &&
        CanUseCollection(item.key)) {
      return &item;
    }
  }
  return nullptr;
}

void DaoHomeUIHandler::CancelAgentConnector(std::string code,
                                            std::string message) {
  agent_connector_timeout_.Stop();
  agent_connector_request_id_.clear();
  for (auto& item : active_collections_) {
    if (item.key.draft_id == agent_connector_draft_id_ &&
        item.key.connector_id == agent_connector_id_) {
      item.executor->Cancel();
    }
  }
  agent_connector_draft_id_.clear();
  agent_connector_id_.clear();
  if (!agent_connector_callback_) {
    return;
  }
  ConnectorCallback callback = std::move(agent_connector_callback_);
  std::move(callback).Run(ConnectorError(std::move(code), std::move(message)));
}

void DaoHomeUIHandler::CancelAgentPreview(std::string code,
                                          std::string message) {
  agent_preview_timeout_.Stop();
  agent_preview_settle_timer_.Stop();
  const std::string request_id = agent_preview_request_id_;
  screenshot_for_review_.clear();
  service_->EndDraftPreview(agent_preview_draft_id_);
  if (agent_preview_retained_) {
    if (document_mutation_lease_) {
      document_mutation_lease_->Invalidate();
      document_mutation_lease_.reset();
    }
    service_->InvalidateDraftPreview(agent_preview_draft_id_);
  }
  if (agent_preview_retained_ || agent_preview_requirements_.inspect) {
    CancelDraftCollections(agent_preview_draft_id_);
  }
  agent_preview_request_id_.clear();
  agent_preview_draft_id_.clear();
  agent_preview_entry_.clear();
  agent_preview_requirements_ = HomePreviewRequirements();
  agent_preview_frame_tree_node_id_ = {};
  agent_preview_runtime_failed_ = false;
  agent_preview_retained_ = false;
  external_preview_valid_ = false;
  if (!request_id.empty() && IsJavascriptAllowed()) {
    FireWebUIListener("dao-home-agent-preview-ended", base::Value(request_id));
  }
  if (!agent_preview_callback_) {
    return;
  }
  PreviewCallback callback = std::move(agent_preview_callback_);
  std::move(callback).Run(ConnectorError(std::move(code), std::move(message)));
}

void DaoHomeUIHandler::CapturePreviewForReview() {
  auto* view = web_contents()->GetRenderWidgetHostView();
  if (!view || !view->IsSurfaceAvailableForCopy() ||
      view->GetViewBounds().size().IsEmpty()) {
    CancelAgentPreview("capture_failed", "Home preview is not visible.");
    return;
  }
  const auto size = view->GetViewBounds().size();
  const float scale =
      std::min(1.f, 1440.f / std::max(size.width(), size.height()));
  view->CopyFromSurface(
      gfx::Rect(), gfx::ScaleToRoundedSize(size, scale), base::Seconds(2),
      base::BindPostTaskToCurrentDefault(base::BindOnce(
          [](base::WeakPtr<DaoHomeUIHandler> self, std::string request_id,
             int activity, const content::CopyFromSurfaceResult& capture) {
            if (!self || !self->agent_preview_callback_ ||
                request_id != self->agent_preview_request_id_ ||
                activity != self->agent_preview_activity_ ||
                !self->screenshot_for_review_.empty()) {
              return;
            }
            if (!self->HasActiveHomeOwner() || !capture.has_value() ||
                capture->bitmap.drawsNothing() ||
                self->agent_preview_runtime_failed_ ||
                !self->service_->IsDraftPreviewed(self->agent_preview_draft_id_)) {
              self->CancelAgentPreview("capture_failed",
                                       "The Home preview is unavailable.");
              return;
            }
            auto png = gfx::PNGCodec::EncodeBGRASkBitmap(capture->bitmap, false);
            if (!png || png->size() > 4 * 1024 * 1024) {
              self->CancelAgentPreview("capture_failed",
                                       "Cannot encode the Home screenshot.");
              return;
            }
            // Keep the exact bytes on the browser side until the user
            // approves this image. Never capture again after approval.
            self->screenshot_for_review_ = base::Base64Encode(*png);
            self->agent_preview_timeout_.Start(
                FROM_HERE, base::Seconds(90),
                base::BindOnce(&DaoHomeUIHandler::CancelAgentPreview, self,
                               "timed_out", "Screenshot approval expired."));
            self->FireWebUIListener("dao-home-screenshot-ready",
                                    base::Value(request_id),
                                    base::Value(self->screenshot_for_review_));
          },
          weak_factory_.GetWeakPtr(), agent_preview_request_id_,
          agent_preview_activity_)));
}

void DaoHomeUIHandler::HandleResolveScreenshot(const base::ListValue& args) {
  if (!agent_preview_callback_ || !agent_preview_requirements_.capture_for_review ||
      screenshot_for_review_.empty() || args.size() != 2 ||
      !args[0].is_string() || args[0].GetString() != agent_preview_request_id_) {
    return;
  }
  if (!args[1].GetIfBool().value_or(false) || !HasActiveHomeOwner() ||
      !web_contents()->GetPrimaryMainFrame()->HasTransientUserActivation() ||
      agent_preview_runtime_failed_ ||
      !service_->IsDraftPreviewed(agent_preview_draft_id_)) {
    CancelAgentPreview("cancelled", "The Home screenshot was not shared.");
    return;
  }
  CompleteAgentPreview();
}

void DaoHomeUIHandler::FinishAgentPreviewAfterLoad() {
  if (!agent_preview_callback_) {
    return;
  }
  if (!HasActiveHomeOwner() || !CanAccessDraft(agent_preview_draft_id_)) {
    CancelAgentPreview("cancelled", "Dao Home is not active.");
    return;
  }
  if (agent_preview_runtime_failed_) {
    CancelAgentPreview("runtime_error",
                       "The generated Home application failed during preview.");
    return;
  }
  content::WebContents* contents = web_ui()->GetWebContents();
  content::RenderFrameHost* frame = contents->UnsafeFindFrameByFrameTreeNodeId(
      agent_preview_frame_tree_node_id_);
  if (!IsExpectedAgentPreviewFrame(frame, contents, agent_preview_draft_id_,
                                   agent_preview_entry_)) {
    CancelAgentPreview("runtime_error",
                       "The generated Home preview frame changed.");
    return;
  }
  if (agent_preview_requirements_.capture_for_review) {
    CapturePreviewForReview();
    return;
  }
  if (agent_preview_retained_ || (!agent_preview_requirements_.experience &&
                                  !agent_preview_requirements_.inspect)) {
    CompleteAgentPreview();
    return;
  }
  const std::string request_id = agent_preview_request_id_;
  const content::FrameTreeNodeId frame_tree_node_id =
      agent_preview_frame_tree_node_id_;
  frame->ExecuteJavaScriptInIsolatedWorld(
      agent_preview_requirements_.experience
          ? kHistoryBootstrapPreviewInspectionScript
          : kAgentPreviewInspectionScript,
      base::BindOnce(&DaoHomeUIHandler::FinishAgentPreviewWithSemantics,
                     weak_factory_.GetWeakPtr(), request_id,
                     frame_tree_node_id, agent_preview_activity_),
      ISOLATED_WORLD_ID_CHROME_INTERNAL);
}

void DaoHomeUIHandler::FinishAgentPreviewWithSemantics(
    std::string request_id,
    content::FrameTreeNodeId frame_tree_node_id,
    int activity,
    base::Value result) {
  if (!agent_preview_callback_ || request_id != agent_preview_request_id_ ||
      activity != agent_preview_activity_ ||
      frame_tree_node_id != agent_preview_frame_tree_node_id_) {
    return;
  }
  if (!HasActiveHomeOwner() || !CanAccessDraft(agent_preview_draft_id_)) {
    CancelAgentPreview("cancelled", "Dao Home is not active.");
    return;
  }
  content::WebContents* contents = web_ui()->GetWebContents();
  content::RenderFrameHost* frame =
      contents->UnsafeFindFrameByFrameTreeNodeId(frame_tree_node_id);
  if (agent_preview_runtime_failed_ ||
      !IsExpectedAgentPreviewFrame(frame, contents, agent_preview_draft_id_,
                                   agent_preview_entry_)) {
    CancelAgentPreview("runtime_error",
                       "The generated Home preview frame changed.");
    return;
  }
  if (agent_preview_requirements_.inspect &&
      !agent_preview_requirements_.experience) {
    auto report = ReadPreviewInspection(result);
    if (!report) {
      CancelAgentPreview("runtime_error", "Cannot inspect the Home layout.");
      return;
    }
    report->Set("source_reads",
                base::DictValue()
                    .Set("succeeded", agent_preview_source_successes_)
                    .Set("failed", agent_preview_source_failures_));
    CompleteAgentPreview(std::move(*report));
    return;
  }
  if (!ValidateAgentPreviewSemantics(result)) {
    CancelAgentPreview(
        "invalid_experience",
        "The generated Home does not match its start-surface contract.");
    return;
  }
  CompleteAgentPreview();
}

bool DaoHomeUIHandler::ValidateAgentPreviewSemantics(
    const base::Value& result) const {
  if (!agent_preview_requirements_.experience) {
    return true;
  }
  const base::DictValue* value = result.GetIfDict();
  const base::ListValue* actions = value ? value->FindList("actions") : nullptr;
  const base::ListValue* source_slots =
      value ? value->FindList("sourceSlots") : nullptr;
  const std::optional<bool> has_direct_external_navigation =
      value ? value->FindBool("hasDirectExternalNavigation") : std::nullopt;
  const std::optional<bool> has_feed =
      value ? value->FindBool("hasFeed") : std::nullopt;
  const HomeExperience& experience = *agent_preview_requirements_.experience;
  if (!actions || !source_slots || !has_direct_external_navigation ||
      !has_feed || *has_direct_external_navigation || !*has_feed ||
      source_slots->size() != experience.source_slots.size()) {
    return false;
  }

  const std::set<std::string> declared_actions(
      experience.primary_actions.begin(), experience.primary_actions.end());
  std::set<std::string> seen_actions;
  size_t first_viewport_action_count = 0;
  for (const base::Value& action_value : *actions) {
    const base::DictValue* action = action_value.GetIfDict();
    const std::string* id = action ? action->FindString("id") : nullptr;
    const std::string* url = action ? action->FindString("url") : nullptr;
    const std::optional<bool> focusable =
        action ? action->FindBool("focusable") : std::nullopt;
    const std::optional<bool> visible =
        action ? action->FindBool("visible") : std::nullopt;
    const auto launch_url =
        id ? agent_preview_requirements_.launch_urls.find(*id)
           : agent_preview_requirements_.launch_urls.end();
    if (!id || !url || !focusable || !visible ||
        !seen_actions.insert(*id).second ||
        launch_url == agent_preview_requirements_.launch_urls.end() ||
        *url != launch_url->second.spec()) {
      return false;
    }
    if (declared_actions.contains(*id) && *focusable && *visible) {
      ++first_viewport_action_count;
    }
  }
  if (seen_actions.size() != agent_preview_requirements_.launch_urls.size() ||
      !std::ranges::all_of(
          declared_actions,
          [&](const std::string& id) { return seen_actions.contains(id); }) ||
      first_viewport_action_count <
          std::min<size_t>(4, experience.primary_actions.size())) {
    return false;
  }

  const std::set<std::string> declared_source_slots(
      experience.source_slots.begin(), experience.source_slots.end());
  std::set<std::string> seen_source_slots;
  for (const base::Value& slot_value : *source_slots) {
    const base::DictValue* slot = slot_value.GetIfDict();
    const std::string* id = slot ? slot->FindString("id") : nullptr;
    const std::string* connector_id =
        slot ? slot->FindString("connectorId") : nullptr;
    if (!id || !connector_id || !declared_source_slots.contains(*id) ||
        *connector_id != *id || !seen_source_slots.insert(*id).second ||
        !agent_preview_requirements_.tested_connector_ids.contains(
            *connector_id)) {
      return false;
    }
  }
  return seen_source_slots == declared_source_slots;
}

void DaoHomeUIHandler::CompleteAgentPreview(base::DictValue inspection) {
  agent_preview_timeout_.Stop();
  agent_preview_settle_timer_.Stop();
  const std::string request_id = agent_preview_request_id_;
  const std::string draft_id = agent_preview_draft_id_;
  // The Agent tool validates its owning turn again before issuing a receipt.
  if (!agent_preview_requirements_.inspect) {
    service_->MarkDraftPreviewed(draft_id);
  }
  if (agent_preview_retained_) {
    external_preview_valid_ = true;
    PreviewCallback callback = std::move(agent_preview_callback_);
    std::move(callback).Run(base::Value(base::DictValue().Set("valid", true)));
    return;
  }
  service_->EndDraftPreview(draft_id);
  if (agent_preview_requirements_.inspect) {
    CancelDraftCollections(draft_id);
  }
  agent_preview_request_id_.clear();
  agent_preview_draft_id_.clear();
  agent_preview_entry_.clear();
  agent_preview_requirements_ = HomePreviewRequirements();
  agent_preview_frame_tree_node_id_ = {};
  agent_preview_runtime_failed_ = false;
  PreviewCallback callback = std::move(agent_preview_callback_);
  if (!request_id.empty() && IsJavascriptAllowed()) {
    FireWebUIListener("dao-home-agent-preview-ended", base::Value(request_id));
  }
  base::DictValue result;
  result.Set("valid", true);
  if (!screenshot_for_review_.empty()) {
    result.Set("draft_id", draft_id);
    result.Set("media", base::DictValue()
                            .Set("mimeType", "image/png")
                            .Set("data", std::exchange(screenshot_for_review_, {})));
  }
  if (!inspection.empty()) {
    result.Set("inspection", std::move(inspection));
  }
  std::move(callback).Run(base::Value(std::move(result)));
}

std::string DaoHomeUIHandler::ConsumeEditToken(const std::string& token) {
  if (token.empty() || token != pending_edit_token_ || !HasActiveHomeOwner()) {
    return {};
  }
  pending_edit_token_.clear();
  if (edit_resume_token_.empty()) {
    edit_resume_token_ = base::Uuid::GenerateRandomV4().AsLowercaseString();
  }
  return edit_resume_token_;
}

bool DaoHomeUIHandler::CanResumeEdit(const std::string& token) const {
  return !token.empty() && token == edit_resume_token_ && HasActiveHomeOwner();
}

scoped_refptr<DaoHomeMutationLease> DaoHomeUIHandler::CreateMutationLease() {
  if (!HasActiveHomeOwner()) {
    return nullptr;
  }
  if (!document_mutation_lease_ || !document_mutation_lease_->IsValid()) {
    document_mutation_lease_ = base::MakeRefCounted<DaoHomeMutationLease>();
  }
  return base::MakeRefCounted<DaoHomeMutationLease>(document_mutation_lease_);
}

void DaoHomeUIHandler::ArmAgentConnectorForTesting(ConnectorCallback callback) {
  CHECK(!agent_connector_callback_);
  agent_connector_request_id_ = "test-held-connector";
  agent_connector_callback_ = std::move(callback);
}

bool DaoHomeUIHandler::HasPendingAgentConnectorForTesting() const {
  return static_cast<bool>(agent_connector_callback_);
}

void DaoHomeUIHandler::StartRuntimeConnectorForTesting(
    HomeConnector connector,
    ConnectorCallback callback) {
  HomeCollectionKey key{{}, "test-runtime-revision", connector.id, {}, {}};
  auto& item = active_collections_.emplace_back(
      Collection{key, std::make_unique<DaoHomeConnectorExecutor>(), {}, {}, {}});
  item.executor->Start(web_ui()->GetWebContents(), Profile::FromWebUI(web_ui()),
                       "test-runtime-revision", std::move(connector),
                       HomeLimits(), "export default {}",
                       R"({"type":"array","items":{"type":"string"}})",
                       base::Value(base::DictValue()), std::move(callback));
}

bool DaoHomeUIHandler::HasActiveRuntimeConnectorForTesting() const {
  return std::ranges::any_of(active_collections_, [](const auto& item) {
    return item.key.draft_id.empty() && item.executor->running();
  });
}

void DaoHomeUIHandler::InvalidateDocumentMutationLease() {
  pending_edit_token_.clear();
  edit_resume_token_.clear();
  external_session_ready_ = false;
  service_->ClearHistoryBootstrapForOwner(web_ui()->GetWebContents());
  if (auto owner = std::exchange(document_mutation_lease_, nullptr)) {
    owner->Invalidate();
    const auto& pending = service_->GetPendingPermission();
    if (pending && pending->agent_authorization &&
        pending->agent_authorization->IsBoundTo(owner.get())) {
      service_->CancelPermission(pending->id);
    }
  }
}

void DaoHomeUIHandler::OnPermissionChanged(
    const std::optional<HomePermissionBatchRequest>& request) {
  if (!IsJavascriptAllowed()) {
    return;
  }
  FireWebUIListener("dao-home-permission-changed",
                    request && CanAccessPermission(*request)
                        ? base::Value(PermissionToValue(*request))
                        : base::Value());
}

void DaoHomeUIHandler::OnBootstrapPermissionChanged() {
  if (!IsJavascriptAllowed()) {
    return;
  }
  std::optional<HomePermissionBatchRequest> request;
  if (HasActiveHomeOwner()) {
    request =
        service_->GetPendingBootstrapPermission(web_ui()->GetWebContents());
  }
  FireWebUIListener(
      "dao-home-permission-changed",
      request ? base::Value(PermissionToValue(*request)) : base::Value());
}

DaoHomeUI::DaoHomeUI(content::WebUI* web_ui) : WebUIController(web_ui) {
  web_ui->AddRequestableScheme(content::kChromeUIUntrustedScheme);
  Profile* profile = Profile::FromWebUI(web_ui);
  content::WebUIDataSource* source =
      content::WebUIDataSource::CreateAndAdd(profile, kHomeHost);
  source->AddResourcePaths(kDaoHomeResources);
  source->SetDefaultResource(IDR_DAO_HOME_HOME_HTML);
  source->UseStringsJs();
  source->AddLocalizedString("daoHomePageTitle", IDS_DAO_HOME_PAGE_TITLE);
  source->AddLocalizedString("daoHomeLoading", IDS_DAO_HOME_LOADING);
  source->AddLocalizedString("daoHomeExternalPreviewTitle",
                             IDS_DAO_HOME_EXTERNAL_PREVIEW_TITLE);
  source->AddLocalizedString("daoHomeExternalWaiting",
                             IDS_DAO_HOME_EXTERNAL_WAITING);
  source->AddLocalizedString("daoHomeExternalStop", IDS_DAO_HOME_EXTERNAL_STOP);
  source->AddLocalizedString("daoHomeExternalPublished",
                             IDS_DAO_HOME_EXTERNAL_PUBLISHED);
  source->AddLocalizedString("daoHomeEmptyTitle", IDS_DAO_HOME_EMPTY_TITLE);
  source->AddLocalizedString("daoHomeEmptyDescription",
                             IDS_DAO_HOME_EMPTY_DESCRIPTION);
  source->AddLocalizedString("daoHomeHistoryScope", IDS_DAO_HOME_HISTORY_SCOPE);
  source->AddLocalizedString("daoHomeAuthorizedSites",
                             IDS_DAO_HOME_AUTHORIZED_SITES);
  source->AddLocalizedString("daoHomeAuthorizedSitesDescription",
                             IDS_DAO_HOME_AUTHORIZED_SITES_DESCRIPTION);
  source->AddLocalizedString("daoHomeNoAuthorizedSites",
                             IDS_DAO_HOME_NO_AUTHORIZED_SITES);
  source->AddLocalizedString("daoHomeDisconnect", IDS_DAO_HOME_DISCONNECT);
  source->AddLocalizedString("daoHomeDisconnectFailed",
                             IDS_DAO_HOME_DISCONNECT_FAILED);
  source->AddLocalizedString("daoHomeRestoreBackup",
                             IDS_DAO_HOME_RESTORE_BACKUP);
  source->AddLocalizedString("daoHomeRestoreBackupTitle",
                             IDS_DAO_HOME_RESTORE_BACKUP_TITLE);
  source->AddLocalizedString("daoHomeRestoreBackupDescription",
                             IDS_DAO_HOME_RESTORE_BACKUP_DESCRIPTION);
  source->AddLocalizedString("daoHomeExportFailed", IDS_DAO_HOME_EXPORT_FAILED);
  source->AddLocalizedString("daoHomeExportLimitTitle",
                             IDS_DAO_HOME_EXPORT_LIMIT_TITLE);
  source->AddLocalizedString("daoHomeExportLimitDescription",
                             IDS_DAO_HOME_EXPORT_LIMIT_DESCRIPTION);
  source->AddLocalizedString("daoHomeExportCurrent",
                             IDS_DAO_HOME_EXPORT_CURRENT);
  source->AddLocalizedString("daoHomeRollbackFailed",
                             IDS_DAO_HOME_ROLLBACK_FAILED);
  source->AddLocalizedString("daoHomeCreate", IDS_DAO_HOME_CREATE);
  source->AddLocalizedString("daoHomeCreateFromHistory",
                             IDS_DAO_HOME_CREATE_FROM_HISTORY);
  source->AddLocalizedString("daoHomeShareImageTitle",
                             IDS_DAO_HOME_SHARE_IMAGE_TITLE);
  source->AddLocalizedString("daoHomeShareImageDescription",
                             IDS_DAO_HOME_SHARE_IMAGE_DESCRIPTION);
  source->AddLocalizedString("daoHomeShareImageAlt",
                             IDS_DAO_HOME_SHARE_IMAGE_ALT);
  source->AddLocalizedString("daoHomeShareImage",
                             IDS_DAO_HOME_SHARE_IMAGE);
  source->AddLocalizedString("daoHomeMenu", IDS_DAO_HOME_MENU);
  source->AddLocalizedString("daoHomeEditWithDao", IDS_DAO_HOME_EDIT_WITH_DAO);
  source->AddLocalizedString("daoHomeExport", IDS_DAO_HOME_EXPORT);
  source->AddLocalizedString("daoHomeImport", IDS_DAO_HOME_IMPORT);
  source->AddLocalizedString("daoHomeReset", IDS_DAO_HOME_RESET);
  source->AddLocalizedString("daoHomeRollback", IDS_DAO_HOME_ROLLBACK);
  source->AddLocalizedString("daoHomeRuntimeErrorTitle",
                             IDS_DAO_HOME_RUNTIME_ERROR_TITLE);
  source->AddLocalizedString("daoHomeRuntimeErrorDescription",
                             IDS_DAO_HOME_RUNTIME_ERROR_DESCRIPTION);
  source->AddLocalizedString("daoHomeRetry", IDS_DAO_HOME_RETRY);
  source->AddLocalizedString("daoHomeAskDaoToFix", IDS_DAO_HOME_ASK_DAO_TO_FIX);
  source->AddLocalizedString("daoHomeViewSource", IDS_DAO_HOME_VIEW_SOURCE);
  source->AddLocalizedString("daoHomeVersionHistory",
                             IDS_DAO_HOME_VERSION_HISTORY);
  source->AddLocalizedString("daoHomeClose", IDS_DAO_HOME_CLOSE);
  source->AddLocalizedString("daoHomeFiles", IDS_DAO_HOME_FILES);
  source->AddLocalizedString("daoHomeSelectFile", IDS_DAO_HOME_SELECT_FILE);
  source->AddLocalizedString("daoHomeCompareVersion",
                             IDS_DAO_HOME_COMPARE_VERSION);
  source->AddLocalizedString("daoHomeDiffCurrent", IDS_DAO_HOME_DIFF_CURRENT);
  source->AddLocalizedString("daoHomeCurrentVersion",
                             IDS_DAO_HOME_CURRENT_VERSION);
  source->AddLocalizedString("daoHomeRestoreVersion",
                             IDS_DAO_HOME_RESTORE_VERSION);
  source->AddLocalizedString("daoHomeConnectSource",
                             IDS_DAO_HOME_CONNECT_SOURCE);
  source->AddLocalizedString("daoHomePermissionDescription",
                             IDS_DAO_HOME_PERMISSION_DESCRIPTION);
  source->AddLocalizedString("daoHomeExternalSourcesDescription",
                             IDS_DAO_HOME_EXTERNAL_SOURCES_DESCRIPTION);
  source->AddLocalizedString("daoHomeConnectSourcesTitle",
                             IDS_DAO_HOME_CONNECT_SOURCES_TITLE);
  source->AddLocalizedString("daoHomeConnectSourcesDescription",
                             IDS_DAO_HOME_CONNECT_SOURCES_DESCRIPTION);
  source->AddLocalizedString("daoHomeAuthenticationMayBeRequired",
                             IDS_DAO_HOME_AUTHENTICATION_MAY_BE_REQUIRED);
  source->AddLocalizedString("daoHomeConnectSelected",
                             IDS_DAO_HOME_CONNECT_SELECTED);
  source->AddLocalizedString("daoHomeContinueWithoutSources",
                             IDS_DAO_HOME_CONTINUE_WITHOUT_SOURCES);
  source->AddLocalizedString("daoHomeWebsite", IDS_DAO_HOME_WEBSITE);
  source->AddLocalizedString("daoHomePageScope", IDS_DAO_HOME_PAGE_SCOPE);
  source->AddLocalizedString("daoHomeCapabilities", IDS_DAO_HOME_CAPABILITIES);
  source->AddLocalizedString("daoHomeRuns", IDS_DAO_HOME_RUNS);
  source->AddLocalizedString("daoHomeActiveOnly", IDS_DAO_HOME_ACTIVE_ONLY);
  source->AddLocalizedString("daoHomeWriteAccess", IDS_DAO_HOME_WRITE_ACCESS);
  source->AddLocalizedString("daoHomeNotAllowed", IDS_DAO_HOME_NOT_ALLOWED);
  source->AddLocalizedString("daoHomeResourceLimits",
                             IDS_DAO_HOME_RESOURCE_LIMITS);
  source->AddLocalizedString("daoHomeResultBytesLimit",
                             IDS_DAO_HOME_RESULT_BYTES_LIMIT);
  source->AddLocalizedString("daoHomeResultBytesIncrease",
                             IDS_DAO_HOME_RESULT_BYTES_INCREASE);
  source->AddLocalizedString("daoHomeItemLimit", IDS_DAO_HOME_ITEM_LIMIT);
  source->AddLocalizedString("daoHomeItemLimitIncrease",
                             IDS_DAO_HOME_ITEM_LIMIT_INCREASE);
  source->AddLocalizedString("daoHomeCapabilityReadContent",
                             IDS_DAO_HOME_CAPABILITY_READ_CONTENT);
  source->AddLocalizedString("daoHomeCapabilityReadStyle",
                             IDS_DAO_HOME_CAPABILITY_READ_STYLE);
  source->AddLocalizedString("daoHomeCapabilityScroll",
                             IDS_DAO_HOME_CAPABILITY_SCROLL);
  source->AddLocalizedString("daoHomeCancel", IDS_DAO_HOME_CANCEL);
  source->AddLocalizedString("daoHomeConnect", IDS_DAO_HOME_CONNECT);
  source->AddLocalizedString("daoHomeConfirm", IDS_DAO_HOME_CONFIRM);
  source->AddLocalizedString("daoHomeConfirmImportTitle",
                             IDS_DAO_HOME_CONFIRM_IMPORT_TITLE);
  source->AddLocalizedString("daoHomeConfirmImportDescription",
                             IDS_DAO_HOME_CONFIRM_IMPORT_DESCRIPTION);
  source->AddLocalizedString("daoHomeImportFailed", IDS_DAO_HOME_IMPORT_FAILED);
  source->AddLocalizedString("daoHomeConfirmResetTitle",
                             IDS_DAO_HOME_CONFIRM_RESET_TITLE);
  source->AddLocalizedString("daoHomeConfirmResetDescription",
                             IDS_DAO_HOME_CONFIRM_RESET_DESCRIPTION);
  source->AddLocalizedString("daoHomeResetFailed", IDS_DAO_HOME_RESET_FAILED);
  source->AddLocalizedString("daoHomeConfirmRestoreTitle",
                             IDS_DAO_HOME_CONFIRM_RESTORE_TITLE);
  source->AddLocalizedString("daoHomeConfirmRestoreDescription",
                             IDS_DAO_HOME_CONFIRM_RESTORE_DESCRIPTION);
  source->OverrideContentSecurityPolicy(
      network::mojom::CSPDirectiveName::ChildSrc,
      "child-src chrome-untrusted://dao-home-app "
      "chrome-untrusted://dao-home-connector;");
  source->OverrideContentSecurityPolicy(
      network::mojom::CSPDirectiveName::FrameSrc,
      "frame-src chrome-untrusted://dao-home-app "
      "chrome-untrusted://dao-home-connector;");
  source->OverrideContentSecurityPolicy(
      network::mojom::CSPDirectiveName::TrustedTypes,
      "trusted-types default lit-html-desktop;");
  auto handler = std::make_unique<DaoHomeUIHandler>(
      DaoHomeProjectServiceFactory::GetForProfile(profile));
  handler_ = handler.get();
  web_ui->AddMessageHandler(std::move(handler));
}

DaoHomeUI::~DaoHomeUI() = default;

void DaoHomeUI::CollectConnectorForAgent(std::string draft_id,
                                         std::string connector_id,
                                         base::Value input,
                                         ConnectorCallback callback) {
  if (!handler_) {
    std::move(callback).Run(
        ConnectorError("cancelled", "Dao Home is unavailable."));
    return;
  }
  handler_->CollectConnectorForAgent(std::move(draft_id),
                                     std::move(connector_id), std::move(input),
                                     std::move(callback));
}

void DaoHomeUI::PreviewDraftForAgent(std::string draft_id,
                                     std::string entry,
                                     HomePreviewRequirements requirements,
                                     PreviewCallback callback) {
  if (!handler_) {
    std::move(callback).Run(
        ConnectorError("cancelled", "Dao Home is unavailable."));
    return;
  }
  handler_->PreviewDraftForAgent(std::move(draft_id), std::move(entry),
                                 std::move(requirements), std::move(callback));
}

void DaoHomeUI::CancelAgentSession() {
  if (handler_) {
    handler_->CancelAgentSession();
  }
}

bool DaoHomeUI::IsReadyForExternal() const {
  return handler_ && handler_->IsReadyForExternal();
}

void DaoHomeUI::PreviewDraftForExternal(std::string draft_id,
                                        std::string entry,
                                        PreviewCallback callback) {
  if (!handler_) {
    std::move(callback).Run(
        ConnectorError("cancelled", "Dao Home is unavailable."));
    return;
  }
  handler_->PreviewDraftForExternal(std::move(draft_id), std::move(entry),
                                    std::move(callback));
}

bool DaoHomeUI::IsExternalPreviewValid(const std::string& draft_id) const {
  return handler_ && handler_->IsExternalPreviewValid(draft_id);
}

void DaoHomeUI::NotifyExternalSessionChanged() {
  if (handler_) {
    handler_->NotifyExternalSessionChanged();
  }
}

void DaoHomeUI::NotifyExternalEditorChanged() {
  if (handler_) {
    handler_->NotifyExternalEditorChanged();
  }
}

std::string DaoHomeUI::ConsumeEditToken(const std::string& token) {
  return handler_ ? handler_->ConsumeEditToken(token) : std::string();
}

bool DaoHomeUI::CanResumeEdit(const std::string& token) const {
  return handler_ && handler_->CanResumeEdit(token);
}

scoped_refptr<DaoHomeMutationLease> DaoHomeUI::CreateMutationLease() {
  return handler_ ? handler_->CreateMutationLease() : nullptr;
}

void DaoHomeUI::ArmAgentConnectorForTesting(ConnectorCallback callback) {
  CHECK(handler_);
  handler_->ArmAgentConnectorForTesting(std::move(callback));
}

bool DaoHomeUI::HasPendingAgentConnectorForTesting() const {
  return handler_ && handler_->HasPendingAgentConnectorForTesting();
}

void DaoHomeUI::StartRuntimeConnectorForTesting(HomeConnector connector,
                                                ConnectorCallback callback) {
  CHECK(handler_);
  handler_->StartRuntimeConnectorForTesting(std::move(connector),
                                            std::move(callback));
}

bool DaoHomeUI::HasActiveRuntimeConnectorForTesting() const {
  return handler_ && handler_->HasActiveRuntimeConnectorForTesting();
}

DaoHomeAppUI::DaoHomeAppUI(content::WebUI* web_ui)
    : UntrustedWebUIController(web_ui) {
  web_ui->SetBindings(content::BindingsPolicySet());
  Profile* profile = Profile::FromWebUI(web_ui);
  DaoHomeProjectService* service =
      DaoHomeProjectServiceFactory::GetForProfile(profile);
  content::WebUIDataSource* source =
      content::WebUIDataSource::CreateAndAdd(profile, kHomeAppUrl);
  source->AddFrameAncestor(GURL("dao://home"));
  source->AddResourcePath("generated_runtime.js",
                          IDR_DAO_HOME_GENERATED_RUNTIME_JS);
  source->SetRequestFilter(
      base::BindRepeating(&DaoHomeAppUI::ShouldHandleProjectRequest),
      base::BindRepeating(&DaoHomeAppUI::HandleProjectRequest, service));
  source->OverrideContentSecurityPolicy(
      network::mojom::CSPDirectiveName::DefaultSrc, "default-src 'self';");
  source->OverrideContentSecurityPolicy(
      network::mojom::CSPDirectiveName::ScriptSrc, "script-src 'self';");
  source->OverrideContentSecurityPolicy(
      network::mojom::CSPDirectiveName::StyleSrc,
      "style-src 'self' 'unsafe-inline';");
  source->OverrideContentSecurityPolicy(
      network::mojom::CSPDirectiveName::ImgSrc, "img-src 'self' data: blob:;");
  source->OverrideContentSecurityPolicy(
      network::mojom::CSPDirectiveName::ConnectSrc, "connect-src 'none';");
  source->OverrideContentSecurityPolicy(
      network::mojom::CSPDirectiveName::ChildSrc, "child-src 'none';");
}

DaoHomeAppUI::~DaoHomeAppUI() = default;

DaoHomeConnectorUI::DaoHomeConnectorUI(content::WebUI* web_ui)
    : UntrustedWebUIController(web_ui) {
  web_ui->SetBindings(content::BindingsPolicySet());
  Profile* profile = Profile::FromWebUI(web_ui);
  content::WebUIDataSource* source =
      content::WebUIDataSource::CreateAndAdd(profile, kHomeConnectorUrl);
  source->AddFrameAncestor(GURL("dao://home"));
  source->AddResourcePath("connector_sandbox.js",
                          IDR_DAO_HOME_CONNECTOR_SANDBOX_JS);
  source->SetDefaultResource(IDR_DAO_HOME_CONNECTOR_SANDBOX_HTML);
  source->OverrideContentSecurityPolicy(
      network::mojom::CSPDirectiveName::DefaultSrc, "default-src 'none';");
  source->OverrideContentSecurityPolicy(
      network::mojom::CSPDirectiveName::ScriptSrc, "script-src 'self' blob:;");
  source->OverrideContentSecurityPolicy(
      network::mojom::CSPDirectiveName::ConnectSrc, "connect-src 'none';");
  source->OverrideContentSecurityPolicy(
      network::mojom::CSPDirectiveName::ChildSrc, "child-src 'none';");
}

DaoHomeConnectorUI::~DaoHomeConnectorUI() = default;

// static
bool DaoHomeAppUI::ShouldHandleProjectRequest(const std::string& path) {
  return path == "generated_action_runtime.js" ||
         (path != "generated_runtime.js" &&
          ParseResourcePath(path).has_value());
}

// static
void DaoHomeAppUI::HandleProjectRequest(
    DaoHomeProjectService* service,
    const std::string& path,
    content::WebUIDataSource::GotDataCallback callback) {
  if (path == "generated_action_runtime.js") {
    std::move(callback).Run(base::MakeRefCounted<base::RefCountedString>(
        std::string(kGeneratedActionRuntime)));
    return;
  }
  std::optional<ProjectResourcePath> parsed = ParseResourcePath(path);
  if (!parsed) {
    std::move(callback).Run(
        base::MakeRefCounted<base::RefCountedString>(std::string()));
    return;
  }
  const bool inject_runtime = base::EndsWith(
      parsed->resource, ".html", base::CompareCase::INSENSITIVE_ASCII);
  auto reply = base::BindOnce(&DaoHomeAppUI::ReplyProjectResource,
                              inject_runtime, std::move(callback));
  if (parsed->preview) {
    service->ReadActivePreviewFile(parsed->id, parsed->resource,
                                   std::move(reply));
  } else {
    service->ReadFile(parsed->id, parsed->resource, std::move(reply));
  }
}

// static
void DaoHomeAppUI::ReplyProjectResource(
    bool inject_runtime,
    content::WebUIDataSource::GotDataCallback callback,
    base::expected<std::string, HomeError> contents) {
  if (!contents.has_value()) {
    std::move(callback).Run(
        base::MakeRefCounted<base::RefCountedString>(std::string()));
    return;
  }
  std::string body = std::move(contents.value());
  if (inject_runtime) {
    constexpr std::string_view prelude =
        "<style>html,body{margin:0}</style>"
        "<script src=\"/generated_action_runtime.js\"></script>"
        "<script type=\"module\" src=\"/generated_runtime.js\"></script>";
    body.insert(FindGeneratedRuntimeInjectionOffset(body), prelude);
  }
  std::move(callback).Run(
      base::MakeRefCounted<base::RefCountedString>(std::move(body)));
}

}  // namespace dao
