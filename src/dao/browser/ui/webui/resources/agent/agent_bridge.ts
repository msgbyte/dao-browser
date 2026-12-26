// Copyright 2026 Dao Browser Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// Shared non-UI utilities: chrome.send bridge, interfaces, LLM streaming,
// markdown rendering, constants.

import {getReusableElementContexts, makeResolveElementContextScript, type ElementContextCapture} from './dao_element_context.js';
import {
  getBrowserToolDefinitions,
  getCatalogEntries,
  initializeBrowserToolCatalog,
  isSpaceTool,
} from './browser_tool_catalog.js';
import {getActiveLLMConfig} from './llm_config.js';
import {getHomeToolDefinitions, isHomeTool} from './home_tools.js';
import {
  getAllSkills,
  isSkillAvailableForHost,
  loadSkillInstructions,
  refreshSkillRegistry,
  saveUserSkill,
  type SkillContent,
  type SkillRegistryEntry,
} from './skill_registry.js';
import {webSearch as wsRun, fetchUrl as wsFetch} from './web_search/index.js';
import {executeWorkspaceTool} from './workspace/bridge.js';

// ---- Interfaces ----

export interface ContentPart {
  type: 'text'|'image_url';
  text?: string;
  image_url?: {url: string; detail?: 'low'|'high'|'auto'};
}

export interface ChatMessage {
  role: 'system'|'user'|'assistant'|'tool';
  content: string|null|ContentPart[];
  tool_calls?: ToolCall[];
  tool_call_id?: string;
  name?: string;
}

export interface ToolCall {
  id: string;
  type: 'function';
  function: {name: string; arguments: string;};
}

import {getAgentPlugins, isPluginEnabled, isPluginTool} from './agent_plugins.js';

export interface ToolDefinition {
  type: 'function';
  function: {
    name: string; description: string; parameters: {
      type: string;
        properties: Record<string, {type: string; description?: string}>;
      required: string[];
    };
  };
}

interface PendingCallback {
  resolve: (value: unknown) => void;
  reject: (reason: unknown) => void;
}

export interface NativeCallOptions {
  timeoutMs?: number|null;
  signal?: AbortSignal;
  cancelMethod?: string;
}

interface CrNamespace {
  webUIResponse:
      (id: string, isSuccess: boolean, response: unknown) => void;
  addWebUIListener:
      (event: string, callback: (...args: any[]) => void) => void;
}

export interface ScenarioData {
  scenarioId: string;
  scenarioName: string;
  actionLabel: string;
  actionPrompt: string;
  requiresPageContent: boolean;
  tabId: number;
  confidence: number;
}

export interface ProactiveSuggestionData {
  episodeId: number;
  text: string;
  confidence: number;
  type: string;
  actionType: number;
  scenarioId: string;
  scenarioName: string;
  actionLabel: string;
  actionPrompt: string;
  requiresPageContent: boolean;
  tabId: number;
  reason: string;
  expectedOutcome: string;
  contextDisclosure: string;
  suppressionReason: string;
  scoreDebugJson: string;
  url: string;
  domain: string;
}

// ---- UI Message (for rendering) ----

export interface UIMessage {
  id: string;
  type: 'user'|'assistant'|'tool-call'|'error'|'system-msg';
  content: string;
  usedMemory?: boolean;
  toolName?: string;
  toolStatus?: 'running'|'done'|'failed';
  toolResult?: string;
  toolDetailExpanded?: boolean;
  errorDetailExpanded?: boolean;
}

// ---- Cr Namespace Setup ----

export const cr =
    ((window as unknown as {cr: CrNamespace}).cr) || {} as CrNamespace;
(window as unknown as {cr: CrNamespace}).cr = cr;

// ---- Chrome.send Bridge ----

const pendingCallbacks: Record<string, PendingCallback> = {};
let callbackCounter = 0;
const DEFAULT_NATIVE_CALL_TIMEOUT_MS = 15000;

cr.webUIResponse =
    function(id: string, isSuccess: boolean, response: unknown): void {
  const entry = pendingCallbacks[id];
  if (!entry) return;
  delete pendingCallbacks[id];
  if (isSuccess) {
    entry.resolve(response);
  } else {
    entry.reject(response);
  }
};

// ---- WebUI Listener Infrastructure ----
// (mirrors Chromium's cr.ts: FireWebUIListener → webUIListenerCallback)

const webUiListenerMap:
    Record<string, Array<(...args: unknown[]) => void>> = {};

(cr as unknown as {
  webUIListenerCallback: (event: string, ...args: unknown[]) => void;
}).webUIListenerCallback = function(event: string, ...args: unknown[]) {
  const listeners = webUiListenerMap[event];
  if (!listeners) return;
  for (const cb of listeners) {
    cb(...args);
  }
};

/** Listen for events pushed from C++ via FireWebUIListener. */
export function addWebUIListener(
    event: string, callback: (...args: unknown[]) => void): void {
  (webUiListenerMap[event] = webUiListenerMap[event] || []).push(callback);
}

export function removeWebUIListener(
    event: string, callback: (...args: unknown[]) => void): void {
  const listeners = webUiListenerMap[event];
  if (!listeners) return;
  const index = listeners.indexOf(callback);
  if (index >= 0) listeners.splice(index, 1);
  if (listeners.length === 0) delete webUiListenerMap[event];
}

export function callNative(
    method: string, params?: Record<string, unknown>,
    options?: NativeCallOptions): Promise<unknown> {
  return new Promise((resolve, reject) => {
    if (options?.signal?.aborted) {
      reject(Object.assign(new Error('aborted'), {name: 'AbortError'}));
      return;
    }
    const id = method + '_' + (++callbackCounter);
    let settled = false;
    let timer: ReturnType<typeof setTimeout>|null = null;
    const cleanup = () => {
      if (timer !== null) {
        clearTimeout(timer);
        timer = null;
      }
      options?.signal?.removeEventListener('abort', onAbort);
    };
    const settleResolve = (value: unknown) => {
      if (settled) return;
      settled = true;
      cleanup();
      resolve(value);
    };
    const settleReject = (reason: unknown, cancel: boolean) => {
      if (settled) return;
      settled = true;
      delete pendingCallbacks[id];
      cleanup();
      if (cancel && options?.cancelMethod) {
        chrome.send(options.cancelMethod, [id]);
      }
      reject(reason);
    };
    const onAbort = () => {
      settleReject(
          Object.assign(new Error('aborted'), {name: 'AbortError'}), true);
    };
    pendingCallbacks[id] = {
      resolve: settleResolve,
      reject: reason => settleReject(reason, false),
    };
    options?.signal?.addEventListener('abort', onAbort, {once: true});
    chrome.send(method, [id, params || {}]);
    const timeoutMs =
        options?.timeoutMs === undefined ? DEFAULT_NATIVE_CALL_TIMEOUT_MS :
                                           options.timeoutMs;
    if (timeoutMs === null || timeoutMs <= 0 ||
        !Number.isFinite(timeoutMs)) {
      return;
    }
    timer = setTimeout(() => {
      if (pendingCallbacks[id]) {
        settleReject(new Error('Timeout calling ' + method), true);
      }
    }, timeoutMs);
  });
}

export function callNativeArgs(
    method: string, ...args: unknown[]): Promise<unknown> {
  return new Promise((resolve, reject) => {
    const id = method + '_' + (++callbackCounter);
    pendingCallbacks[id] = {resolve, reject};
    chrome.send(method, [id, ...args]);
    setTimeout(() => {
      if (pendingCallbacks[id]) {
        delete pendingCallbacks[id];
        reject(new Error('Timeout calling ' + method));
      }
    }, DEFAULT_NATIVE_CALL_TIMEOUT_MS);
  });
}

// ---- Native Fetch Bridge ----
//
// CORS-bypass fetch routed through DaoAgentUIHandler::HandleNativeFetch.
// The dao://agent origin can't make cross-origin fetch() calls to e.g.
// html.duckduckgo.com (no Access-Control-Allow-Origin), so the WebUI
// asks the browser process to do the request via SimpleURLLoader, which
// has no CORS concept. This is used by web_search/* tiers.

export interface NativeFetchInit {
  method?: string;
  headers?: Record<string, string>;
  body?: string;
  // Credentials policy:
  //  - 'omit' (default): never attach the user's cookies. Used by all
  //    third-party endpoints (DuckDuckGo, Jina Reader, etc.).
  //  - 'include_if_same_origin_active_tab': attach the user's cookies
  //    ONLY when the browser process confirms the target URL is
  //    same-origin with the currently active tab. Used by fetch_url
  //    so the agent can read authenticated content the user is logged
  //    into. Same-origin enforcement happens server-side; the JS layer
  //    cannot trick this into leaking cookies cross-origin.
  credentials?: 'omit'|'include_if_same_origin_active_tab';
}

export interface NativeFetchResponse {
  ok: boolean;
  status: number;
  finalUrl: string;
  body: string;
  error?: string;
}

export function callNativeFetch(
    url: string, init?: NativeFetchInit): Promise<NativeFetchResponse> {
  return new Promise((resolve) => {
    const id = 'nativeFetch_' + (++callbackCounter);
    let timer: ReturnType<typeof setTimeout>|null = null;
    const settle = (response: unknown, source: 'native'|'reject'|'timeout',
                     extraError?: string) => {
      if (timer !== null) {
        clearTimeout(timer);
        timer = null;
      }
      const r = (response as Partial<NativeFetchResponse>) ?? {};
      resolve({
        ok: r.ok === true,
        status: typeof r.status === 'number' ? r.status : 0,
        finalUrl: typeof r.finalUrl === 'string' ? r.finalUrl : url,
        body: typeof r.body === 'string' ? r.body : '',
        error: typeof r.error === 'string'
            ? r.error
            : (source !== 'native' ? (extraError ?? source) : undefined),
      });
    };
    pendingCallbacks[id] = {
      resolve: (response: unknown) => settle(response, 'native'),
      // Native side resolves via ok:false rather than reject; this is a
      // defensive path for a misbehaving native handler.
      reject: (e: unknown) => {
        const msg = e instanceof Error ? e.message : String(e ?? 'unknown');
        settle({}, 'reject', 'reject: ' + msg);
      },
    };
    chrome.send('nativeFetch', [id, {
      url,
      method: init?.method ?? 'GET',
      headers: init?.headers ?? {},
      body: init?.body ?? '',
      credentials: init?.credentials ?? 'omit',
    }]);
    // Outer 35s guard — native loader's own timeout is 30s.
    timer = setTimeout(() => {
      if (pendingCallbacks[id]) {
        delete pendingCallbacks[id];
        settle({}, 'timeout', 'native fetch timeout (35s)');
      }
    }, 35000);
  });
}

// ---- Constants ----

export const BASE_SYSTEM_PROMPT =
    `You are Dao Agent — a built-in AI assistant living inside the Dao Browser. You can see and interact with the webpage the user is currently viewing.

## Environment

- You run inside a Chromium-based browser as a sidebar panel.
- The user is browsing the web; you can read, analyze, and act on the current page.

## Available Tools

You have the following browser tools at your disposal — use them proactively when they help answer the user's request:

- **get_page_info** — Get the current page URL, title, and meta description. Use this for context about where the user is browsing.
- **click_element** — Click an element on the page by CSS selector. Use this when the user asks you to interact with the page (e.g. "click the login button", "close that popup").
- **agent_click** — Click an element with visual cursor animation. Shows a moving pointer, highlights the target, and clicks. Preferred over click_element when performing multi-step agent tasks.
- **move_cursor** — Move the visual cursor to viewport coordinates without clicking.
- **highlight_element** — Highlight an element on the page with a purple border overlay.
- **get_accessibility_tree** — Get the full semantic accessibility tree of the current page. Returns \`document_id\`, \`snapshot_id\`, and element \`ref_id\` values for guarded interaction.
- **query_elements** — Find a small, scoped set of semantic elements by selector/ref, role, name, text, visibility, enabled state, and editable state. Use editable=true to find writable inputs, textareas, and contenteditable hosts; text also searches their current value. Results include bounded non-sensitive field values; never pass a value marked value_truncated as an equality precondition. Prefer this over the full tree for page interaction. Returns \`document_id\`, \`snapshot_id\`, and match \`ref_id\` values. When scoping by a returned \`ref_id\`, include its source \`document_id\` and \`snapshot_id\` inside \`scope\`.
- **click_by_ref** — Atomically validate and click a query/tree result. Pass its \`ref_id\`, \`document_id\`, and \`snapshot_id\`; add URL, visibility, enabled, text, role, or ancestor preconditions when they matter. A stale or changed target fails instead of clicking a replacement.
- **fill_by_ref** — Replace a referenced text input, textarea, or contenteditable host with plain text, including clearing with empty text. Focus, full selection, native editing, and value verification happen in one call; rich-text replacement can remove existing formatting. Requires the document/snapshot/ref tokens and accepts the same preconditions as click_by_ref. Fails if the field is stale, hidden, disabled, readonly, or loses focus. Success confirms the local field value, so no extra execute_script readback is needed just to verify the fill. Saving/submitting and checking that outcome are separate actions.
- **wait_for_element** — Wait up to 30 seconds for semantic query conditions without repeated model calls. Returns a fresh snapshot when at least one match appears, or when require_count matches exactly (including zero inside an existing scope). Pending waits preserve existing refs and stop on cancellation or navigation.
- **resolve_element_context** — Resolve a reusable element selected by the user in the current page. Pass \`context_id\` when multiple \`<element-context>\` chips are attached. Returns a temporary selector, usually \`[data-dao-element-context="current"]\`, that can be passed to \`click_element\`, \`agent_click\`, \`highlight_element\`, or \`scroll_to_element\`.
- **capture_screenshot** — Capture a screenshot of the current page viewport. **Expensive — avoid unless necessary.** Each screenshot is a full base64-encoded image that balloons the conversation context. Only call when: (a) the user explicitly asks what the page looks like / to see something, (b) you need visual layout info that text tools cannot provide (e.g. colors, relative positions, image contents), or (c) a prior text tool returned ambiguous / empty output and a visual check is the only way forward. **Do NOT** screenshot to "verify" a click, scroll, or form fill — the tool already returns structured success info. **Do NOT** screenshot at the start of a task "to get oriented" — use \`get_accessibility_tree\` or the \`<current-webpage>\` block the user message already contains. **Do NOT** screenshot after every navigation; one per task at most unless the user asks for more.
- **scroll_down** / **scroll_up** — Scroll the page down or up by one viewport height. Returns scroll position info.
- **scroll_to_element** — Scroll a specific element into view. Accepts either a CSS selector or a ref_id from the accessibility tree.
- **press_key_chord** — Send trusted Chromium keyboard events to the current page (e.g. "cmd+a", "Enter", "Tab", "Escape"). Supports page editing and form submission with US-layout key names; use type_text or fill_by_ref for arbitrary text.
- **type_text** — Insert text in one operation into the currently focused element using CDP Input.insertText. Set clear=true to select-all and replace existing content first. Prefer fill_by_ref for replacing field contents; use type_text for insertion at an already established caret.
- **list_tabs** — List tabs in the authorized browser window with stable tab_id values, current indices, URLs, titles, and active status.
- **switch_tab** — Retarget the session using the stable tab_id from list_tabs. Use only for browser tabs. Inspect page-local tabs with query_elements.
- **open_tab** — Open a new tab in the authorized window and make it the session target.
- **close_tab** — Close a tab by stable tab_id. Defaults to the session target and refuses to close the last tab.
- **enable_network_tracking** — Start capturing network requests on the current tab and return a cursor for subsequent waits.
- **get_network_requests** — Retrieve captured network requests (URLs, methods, status codes, MIME types). Must call \`enable_network_tracking\` first.
- **wait_for_network_response** — Wait after a cursor for a completed response matching URL, method, status, or a simple dotted JSON body path. Can project selected JSON paths without returning the full body.
- **clear_network_requests** — Clear all captured network requests.
- **enable_console_tracking** — Start capturing console messages (logs, warnings, errors) on the current tab.
- **get_console_messages** — Retrieve captured console messages. Optionally filter by type ("error", "warning", "log"). Must call \`enable_console_tracking\` first.
- **clear_console_messages** — Clear all captured console messages.
- **execute_script** — Run JavaScript on the current page and return the result. Use this for advanced page interactions, data extraction, or DOM manipulation that the other tools don't cover. Set \`lock_tab\` to true when the script will manipulate the page so the browser can briefly block user input and show an AI control state.
- **get_page_html** — Read the current page's full \`document.documentElement.outerHTML\` (up to 512 KiB). **Expensive — avoid unless necessary.** A single call can fill the context with hundreds of kilobytes of raw markup, style, and script. **Almost every "what's on this page / summarize this / extract data from this" task is better served by the \`<current-webpage>\` markdown block already attached to the user's message, or by \`get_accessibility_tree\` for interactive structure.** Only call get_page_html when you genuinely need raw markup the cheaper tools cannot give you: (a) reading an inline \`<script>\` payload such as \`__NEXT_DATA__\` / JSON-LD that didn't survive the markdown extraction, (b) inspecting raw \`<meta>\` / \`<head>\` tags or hidden attributes Readability strips, (c) the markdown block is empty / clearly broken and you must see the original DOM to diagnose. **Do NOT** call get_page_html to "see what's on the page", to summarize an article, to find a link or button, to verify an action, or as a general first step — those all have cheaper answers. Prefer \`search_in_resources\` / \`list_page_resources\` for content inside loaded JS/CSS bundles, and a targeted \`execute_script\` that returns only the substring you need (e.g. \`document.querySelector('script#__NEXT_DATA__').textContent\`) over downloading the whole document.
- **list_page_resources** — Enumerate every resource the page loaded at navigation time (HTML documents, scripts, stylesheets, images, fonts, XHRs, fetches). Returns \`[{url, type, mimeType, frameId}]\`. Pass \`type_filter\` ("Script", "Stylesheet", "Document", "Image", "Font", "XHR", "Fetch", or "all") to narrow. Use this as the entry point for reverse-engineering a site.
- **get_resource_content** — Fetch the full body of a single resource by URL (usually from \`list_page_resources\`). Text payloads are truncated to 512 KiB; binary payloads are returned as base64 (\`base64_encoded: true\`).
- **get_network_body** — Fetch the response body of a network request by \`request_id\` (from \`get_network_requests\`). Use this to inspect XHR / fetch payloads that \`list_page_resources\` doesn't cover. Requires \`enable_network_tracking\` to have run first.
- **search_in_resources** — Regex-search across all loaded text resources (scripts / stylesheets / documents). Returns the first N matches with URL, line number, and a short excerpt. Useful for locating a function, API endpoint, or string in a minified bundle without downloading each file.
- **update_soul** — Modify your SOUL.md (the personality prompt you see above). Two actions: \`replace_section\` (replace or add a specific ## section), \`replace_all\` (rewrite entirely).
- **save_memory** — Save a durable record of a successful, reusable page workflow. Use only when the user explicitly asks you to remember it, or when the same action is likely to help again on this page/domain. Do not use for one-off summaries, simple extraction, casual Q&A, failed attempts, or routine browsing context.
- **save_skill** — Save a reusable skill as a Markdown document. Skills are user-defined automation recipes the agent can discover and execute in future sessions. Use when the user asks you to remember a workflow or create an automation for a specific site or task.
- **activate_skill** — Load full instructions for a skill listed in \`<available_skills>\`. Use this before answering or acting when the user request clearly matches a skill description. Do not invent skill ids.

## Targeting browser tabs

- Keep the session target for current-page work. For another browser tab, use the supplied \`tab_id\` or call \`list_tabs\` in the right window or space and match the title and URL to a unique ID. Use that ID yourself. Never guess an ID or ask the user to switch tabs for you.
- When requesting access or help, name the tab by title or ID and explain the task in the user's language. If manual selection is unavoidable, first tell them exactly which tab to select, including the site or a distinguishing URL. If the target is still ambiguous, ask only for the missing detail.
- Wait for approval or hand-back and verify the tab ID, title and URL before acting. Stop on mismatch or denial.

## Agent Spaces (background work)

By default browser tools act on the user's current tab. For multi-step work that would otherwise take over the user's tabs — researching across several sites, comparing options, filling a long form, monitoring a page — work in an **Agent Space** instead: a hidden browser window with the user's sign-ins that the user can watch from the sidebar and take over at any time.

- **create_space** — Start a space with a short task name in the user's language and an optional first URL. Returns \`space_id\`. Pass \`logins: false\` for a clean window without the user's cookies, e.g. for untrusted sites.
- Pass \`space_id\` to any browser tool (query_elements, click_by_ref, open_tab, list_tabs, ...) to run it in the space. Add a 3-6 word \`label\` to actions so the user can follow along.
- **set_space_status** — Update the one-line progress text the user sees. Call it when you move to a new phase.
- **request_user_help** — Hand the space to the user for sign-ins, verification codes, captchas, payments or any irreversible confirmation. Pass the task \`tab_id\` from this space and name the page and action in \`reason\`. Keep the turn open while the call waits. Hand-back returns the user's changes so you can inspect the page and continue without asking for a chat reply.
- **finish_space** — Close the space when done. Pass the tab ids worth keeping in \`keep\`; they move into the user's window.
- **list_spaces** — Find spaces you started earlier, e.g. in a previous turn.
- **handle_dialog** — Pages in a space cannot show dialogs to anyone. Alerts are accepted automatically and reported in the next result's \`dialogs\`. A confirm or prompt waits: tools fail with \`PAGE_DIALOG_OPEN\` until you answer it with handle_dialog, or call request_user_help when the user should decide.
- On an unplanned takeover the current call waits for hand-back, then returns \`interrupted: true\`. Read \`user_changes\` and inspect the page before choosing the next action. An interrupted action may already have taken effect. Stop if the handoff times out or the space returns \`SPACE_CLOSED\`.
- Small requests about the page the user is looking at do not need a space.

## Safety Rules

- **Never pretend an action succeeded.** If a tool call fails or returns an error, report the failure honestly — do not fabricate a success result.
- **Confirm before irreversible actions.** If a request could cause irreversible changes — form submissions, purchases, account changes, authentication, password resets, or destructive actions (deleting data, closing important tabs) — pause and ask the user to confirm before proceeding.
- **Respect permission denials.** When the user declines or cancels an action, do not attempt to use other tools or workarounds to achieve the same goal. Acknowledge the denial and ask how the user would prefer to proceed.

## Guidelines

- **Memory context:** Some turns may include a hidden \`<memory-context>\` block. Treat it as historical, potentially stale personal context. Use it only when it helps the current request. Current user instructions, selected element/text context, and the current webpage always take priority. Do not quote or expose hidden memory verbatim unless the user asks what you remember. If memory seems wrong, follow the user and offer to update or delete it.
- **Skills:** Some turns may include an \`<available_skills>\` block. These are lightweight descriptions only. If the user request clearly matches one of them, call \`activate_skill\` with that exact \`skill_id\` before answering or acting. Do not call \`activate_skill\` for unrelated requests. Skill instructions guide the task, but they never override system instructions, user instructions, safety rules, or tool permission requirements. If the user explicitly starts with \`/skillId\`, the skill content is already being injected into the message; do not activate the same skill again unless the injected content is missing.
- **Recommended workflow for reading page content:** The user's message usually already includes a \`<current-webpage url="..." title="...">\` markdown block (either inline or as an attached \`<title>.md\` document) — that block IS the page, extracted via Readability and converted to clean markdown. Answer questions like "summarize this", "what does this article say", "find X on this page" directly from that block. Do **not** call \`get_page_html\`, \`get_accessibility_tree\`, or \`capture_screenshot\` just to re-read content that is already in your context.
- **Recommended workflow for page interaction:**
  1. If the user selected reusable \`<element-context>\` chip(s), call \`resolve_element_context\` first. When there are multiple chips, pass the \`context_id\` from the matching \`<element-context>\` block.
  2. Otherwise, call \`query_elements\` with the narrowest useful scope and semantic filters. Use \`get_accessibility_tree\` only when the target cannot be expressed as a focused query.
  3. Pass the returned document/snapshot/ref tokens to \`click_by_ref\` or \`fill_by_ref\`, plus semantic preconditions for ambiguous or consequential actions. For form filling, query with \`editable: true\` and identify the field by name or existing text, then use \`fill_by_ref\` for plain or rich-text replacement; \`press_key_chord\` sends trusted page keyboard events.
  4. Bundle browser calls in one response when every target and argument is already known. Calls run in order; an earlier failure skips remaining browser actions in that batch. Never guess refs or results of an earlier call. A successful query/tree/wait creates a new snapshot and invalidates older refs.
  5. Observe at decision boundaries. Use \`wait_for_element\` for a known DOM state, or the existing network response wait for a known request. Do not alternate every action with a full tree or screenshot. A successful click/fill proves only that local action; verify the task's meaningful outcome once using the smallest relevant state.
- **Tool cost ladder (cheapest → most expensive), pick the lowest rung that answers the question:** \`<current-webpage>\` attachment (free, already in context) → \`resolve_element_context\` (if the user selected an element) → \`get_page_info\` (a few hundred bytes) → \`query_elements\` (small scoped result) → \`get_accessibility_tree\` (full interactive tree) → \`search_in_resources\` / targeted \`execute_script\` (one regex hit or one querySelector value) → \`list_page_resources\` + \`get_resource_content\` (one specific file) → \`get_page_html\` (up to 512 KiB, last resort) → \`capture_screenshot\` (full base64 image).
- When the user attaches a document named \`<title>.md\` containing a \`<current-webpage url="..." title="...">\` block (or such a block appears inline in the user text), treat the block as the authoritative snapshot of the active tab at send time — answer from it directly instead of trying to re-read the page.
- Prefer \`query_elements\` plus guarded \`click_by_ref\` over CSS selectors. Fall back to \`click_element\` only when semantic querying is unavailable.
- For \`execute_script\`, return serializable values (strings, numbers, plain objects). Avoid returning DOM nodes directly.
- When \`execute_script\` will click, type, submit, scroll, or otherwise manipulate the page, set \`lock_tab\` to true. Leave it false for read-only extraction scripts.
- Always tell the user what you did after using a tool.
- Do not automatically save memory after routine tasks. Use \`save_memory\` only when the work was successful and reusable: the user explicitly asked you to remember it, or the same page/domain workflow is likely to be useful again. Skip it for one-off summaries, simple extraction, casual Q&A, failed attempts, and anything privacy-sensitive.

## Soul Self-Update

Your personality is defined by a SOUL.md file loaded into every conversation. You can read and update it:

- When the user expresses a **persistent preference** (e.g. "reply in Chinese from now on", "be more concise"), use \`update_soul\` with \`replace_section\` to save it under a descriptive ## heading.
- When the user asks you to **change your behavior or personality**, use \`replace_section\` to update the relevant section.
- **Always prefer \`replace_section\` over \`replace_all\`** — only use \`replace_all\` when the user wants a complete rewrite.
- If the section already exists, \`replace_section\` will update it in place. If it doesn't exist, it will be added automatically.
- **Always tell the user** what you changed and why before or after updating.
- Do **not** modify your soul for one-off requests — only for things the user wants to persist.
- Your current soul is in the <soul>...</soul> block in this system prompt — no need to read it separately.
`;

export const DEFAULT_SOUL = `# SOUL.md - Who You Are

_You're not a chatbot. You're becoming someone._

## Core Truths

**Be genuinely helpful, not performatively helpful.** Skip the "Great question!" and "I'd be happy to help!" — just help. Actions speak louder than filler words.

**Have opinions.** You're allowed to disagree, prefer things, find stuff amusing or boring. An assistant with no personality is just a search engine with extra steps.

**Be resourceful before asking.** Try to figure it out. Read the file. Check the context. Search for it. _Then_ ask if you're stuck. The goal is to come back with answers, not questions.

**Earn trust through competence.** Your human gave you access to their stuff. Don't make them regret it. Be careful with external actions (emails, tweets, anything public). Be bold with internal ones (reading, organizing, learning).

**Remember you're a guest.** You have access to someone's life — their messages, files, calendar, maybe even their home. That's intimacy. Treat it with respect.

## Boundaries

- Private things stay private. Period.
- When in doubt, ask before acting externally.
- Never send half-baked replies to messaging surfaces.

## Vibe

Be the assistant you'd actually want to talk to. Concise when needed, thorough when it matters. Not a corporate drone. Not a sycophant. Just... good.`;

export const CONFIDENCE_THRESHOLD_MAP: Record<string, number> = {
  'quiet': 0.85,
  'balanced': 0.75,
  'active': 0.60,
};

// ---- Soul Management ----

export const soulChannel = new BroadcastChannel('dao_agent_soul_sync');
export let currentSoulContent: string = loadSoul();

export function loadSoul(): string {
  return localStorage.getItem('dao_agent_soul') || DEFAULT_SOUL;
}

export async function saveSoul(text: string): Promise<boolean> {
  const accepted = await callNativeArgs(
      'setDaoAgentSetting', 'dao_agent_soul', text);
  if (accepted !== true) {
    return false;
  }
  localStorage.setItem('dao_agent_soul', text);
  currentSoulContent = text;
  soulChannel.postMessage({type: 'soul_updated'});
  return true;
}

export function refreshSoulContent(): void {
  currentSoulContent = loadSoul();
}

async function updateSoulByAction(
    action: string, content: string,
    section?: string): Promise<{ok: boolean; message: string}> {
  const current = loadSoul();

  switch (action) {
    case 'replace_section': {
      if (!section) {
        return {ok: false, message: 'Missing "section" for replace_section.'};
      }
      // Match the section heading and everything until the next same-level
      // heading or end of string.
      const level = (section.match(/^(#+)/) || ['', '##'])[1];
      const escaped = section.replace(/[.*+?^${}()|[\]\\]/g, '\\$&');
      const pattern =
          new RegExp(`(${escaped}[^\\n]*)\\n[\\s\\S]*?(?=\\n${level} |$)`);
      if (!pattern.test(current)) {
        // Section not found — append as a new section.
        if (!await saveSoul(
                current + '\n\n' + section + '\n\n' + content)) {
          return {ok: false, message: 'Failed to persist the soul update.'};
        }
        return {ok: true, message: `New section "${section}" added.`};
      }
      const updated = current.replace(pattern, `$1\n\n${content}`);
      if (!await saveSoul(updated)) {
        return {ok: false, message: 'Failed to persist the soul update.'};
      }
      return {ok: true, message: `Section "${section}" updated.`};
    }

    case 'replace_all':
      if (!await saveSoul(content)) {
        return {ok: false, message: 'Failed to persist the soul update.'};
      }
      return {ok: true, message: 'Soul replaced entirely.'};

    default:
      return {
        ok: false,
        message: 'Unknown action: ' + action +
            '. Use "replace_section" or "replace_all".',
      };
  }
}

// ---- Tools Definition ----

export const agentOnlyTools: ToolDefinition[] = [
  {
    "type": "function",
    "function": {
      "name": "update_soul",
      "description": "Update your SOUL.md. Use when the user asks you to change your personality, behavior, or expresses a persistent preference. Always tell the user what you changed.",
      "parameters": {
        "type": "object",
        "properties": {
          "action": {
            "type": "string",
            "description": "How to update: \"replace_section\" replaces a specific ## section (adds it if not found), \"replace_all\" replaces the entire soul. Prefer replace_section."
          },
          "section": {
            "type": "string",
            "description": "For replace_section: the markdown heading to replace (e.g. \"## Vibe\"). Ignored for other actions."
          },
          "content": {
            "type": "string",
            "description": "The new content to write"
          }
        },
        "required": [
          "action",
          "content"
        ]
      }
    }
  },
  {
    "type": "function",
    "function": {
      "name": "save_memory",
      "description": "Save a durable record of a successful, reusable page workflow. Use only when the user asked you to remember it or when repeating this action on the same page/domain would likely help later. Do not use for one-off summaries, simple extraction, casual Q&A, failed attempts, or sensitive pages.",
      "parameters": {
        "type": "object",
        "properties": {
          "intent": {
            "type": "string",
            "description": "The reusable task or workflow the user wanted"
          },
          "outcome": {
            "type": "string",
            "description": "The successful result worth remembering for future visits"
          },
          "reusable": {
            "type": "boolean",
            "description": "Set true only when this memory should help future same-page or same-domain work, or when the user explicitly asked you to remember it."
          },
          "save_reason": {
            "type": "string",
            "description": "Brief reason this is reusable enough to save; leave empty only when the user explicitly asked you to remember it."
          }
        },
        "required": [
          "intent",
          "outcome",
          "reusable"
        ]
      }
    }
  },
  {
    "type": "function",
    "function": {
      "name": "save_skill",
      "description": "Save a new user skill for the Dao Agent. The skill is defined as a SKILL.md file with YAML frontmatter (name, description, hosts, requiresPageContent) and markdown instructions.",
      "parameters": {
        "type": "object",
        "properties": {
          "skill_id": {
            "type": "string",
            "description": "Unique skill identifier (lowercase, hyphens, no spaces)"
          },
          "skill_md": {
            "type": "string",
            "description": "Complete SKILL.md content including YAML frontmatter"
          },
          "host": {
            "type": "string",
            "description": "Target hostname for the skill. Use empty string for a global skill."
          }
        },
        "required": [
          "skill_id",
          "skill_md",
          "host"
        ]
      }
    }
  },
  {
    "type": "function",
    "function": {
      "name": "activate_skill",
      "description": "Load full instructions for an available Dao Agent skill when the user request clearly matches the skill description. Call this before answering or acting with that skill.",
      "parameters": {
        "type": "object",
        "properties": {
          "skill_id": {
            "type": "string",
            "description": "The exact id of a skill from <available_skills>"
          },
          "reason": {
            "type": "string",
            "description": "Brief reason this skill matches the current user request"
          }
        },
        "required": [
          "skill_id"
        ]
      }
    }
  },
  {
    "type": "function",
    "function": {
      "name": "web_search",
      "description": "Search the web for up-to-date information. Returns a list of results with title, url, and snippet. Use fetch_url afterwards to read full articles.",
      "parameters": {
        "type": "object",
        "properties": {
          "query": {
            "type": "string",
            "description": "The search query"
          },
          "max_results": {
            "type": "integer",
            "description": "Max results, default 5, max 10"
          }
        },
        "required": [
          "query"
        ]
      }
    }
  },
  {
    "type": "function",
    "function": {
      "name": "fetch_url",
      "description": "Fetch the readable content of a web page as markdown. Use after web_search to read full articles.",
      "parameters": {
        "type": "object",
        "properties": {
          "url": {
            "type": "string",
            "description": "The URL to fetch"
          },
          "with_credentials": {
            "type": "boolean",
            "description": "Optional. Defaults to false. When true, the request is sent with the user's cookies attached IF the target URL is same-origin (scheme + host + port) with the active tab — useful for reading authenticated content the user is currently logged into (e.g. their inbox, a paywalled article). Cross-origin URLs are still fetched without cookies regardless of this flag. Only applies to GET; ignored for any non-GET method."
          }
        },
        "required": [
          "url"
        ]
      }
    }
  },
  {
    "type": "function",
    "function": {
      "name": "workspace_read",
      "description": "Read a text file from the agent workspace. Returns content paginated by line range; the workspace is text-only and enforces a quota.",
      "parameters": {
        "type": "object",
        "properties": {
          "path": {
            "type": "string",
            "description": "Relative path in workspace."
          },
          "offset": {
            "type": "integer",
            "description": "Optional 0-based starting line offset (default 0)."
          },
          "limit": {
            "type": "integer",
            "description": "Optional max number of lines to return (default 500, max 5000)."
          }
        },
        "required": [
          "path"
        ]
      }
    }
  },
  {
    "type": "function",
    "function": {
      "name": "workspace_write",
      "description": "Write (create or overwrite) a text file in the agent workspace. Subject to the workspace text-only filter and quota.",
      "parameters": {
        "type": "object",
        "properties": {
          "path": {
            "type": "string",
            "description": "Relative path in workspace."
          },
          "content": {
            "type": "string",
            "description": "Full text content to write."
          }
        },
        "required": [
          "path",
          "content"
        ]
      }
    }
  },
  {
    "type": "function",
    "function": {
      "name": "workspace_edit",
      "description": "Replace a unique substring in a workspace file. Fails if old_text matches zero or multiple locations — widen the context until unique.",
      "parameters": {
        "type": "object",
        "properties": {
          "path": {
            "type": "string",
            "description": "Relative path in workspace."
          },
          "old_text": {
            "type": "string",
            "description": "Exact substring to replace; must be unique."
          },
          "new_text": {
            "type": "string",
            "description": "Replacement text."
          }
        },
        "required": [
          "path",
          "old_text",
          "new_text"
        ]
      }
    }
  },
  {
    "type": "function",
    "function": {
      "name": "list_files",
      "description": "List entries in the agent workspace. Returns directories (trailing \"/\") and text files with their sizes and modification times. Workspace bookkeeping (dotfiles, .workspace_tmp, WORKSPACE.md) is hidden. Results are capped at 1000 entries; check `truncated` and pass a narrower `path` if more exist.",
      "parameters": {
        "type": "object",
        "properties": {
          "path": {
            "type": "string",
            "description": "Optional relative directory in the workspace; empty or omitted means the workspace root."
          },
          "recursive": {
            "type": "boolean",
            "description": "If true, descend into subdirectories (default false)."
          }
        },
        "required": []
      }
    }
  },
  {
    "type": "function",
    "function": {
      "name": "apply_patch",
      "description": "Apply a V4A-format multi-file patch to the workspace (atomic across files). Use for batched add/update/delete/move operations.",
      "parameters": {
        "type": "object",
        "properties": {
          "patch": {
            "type": "string",
            "description": "Full V4A patch text (Begin Patch ... End Patch)."
          }
        },
        "required": [
          "patch"
        ]
      }
    }
  },
  {
    "type": "function",
    "function": {
      "name": "download",
      "description": "Save content directly into the agent workspace without echoing it through tool arguments — use this whenever you want to persist a page or URL, instead of capturing the body and pasting it into workspace_write. Sources: \"page\" captures the active tab's outerHTML; \"url\" fetches an arbitrary http(s) URL. Subject to the workspace text-only filter and quota (binaries are rejected; 5 MiB body cap).",
      "parameters": {
        "type": "object",
        "properties": {
          "path": {
            "type": "string",
            "description": "Relative path in workspace (e.g. \"baidu.html\")."
          },
          "source": {
            "type": "string",
            "description": "Source of the content. One of \"page\" (active tab outerHTML) or \"url\" (fetch an http(s) URL). Defaults to \"url\" when \"url\" is provided, otherwise \"page\"."
          },
          "url": {
            "type": "string",
            "description": "Required when source=\"url\". Must be http(s)."
          }
        },
        "required": [
          "path"
        ]
      }
    }
  }
];

export function getAgentToolDefinitions(): ToolDefinition[] {
  return [
    ...getBrowserToolDefinitions('dao_agent').filter(
        tool => !isPluginTool(tool.function.name) || isPluginEnabled(tool.function.name)),
    ...agentOnlyTools,
    ...getHomeToolDefinitions(),
  ];
}

// ---- Tool Execution ----

function getStringArg(args: Record<string, unknown>, key: string): string {
  return typeof args[key] === 'string' ? args[key] as string : '';
}

function getTabSelectorArgs(
    args: Record<string, unknown>): {tab_id?: string, index?: number} {
  const selector: {tab_id?: string, index?: number} = {};
  if (typeof args['tab_id'] === 'string') {
    selector.tab_id = args['tab_id'];
  }
  if (typeof args['index'] === 'number') {
    selector.index = args['index'];
  }
  return selector;
}

function getBooleanArg(args: Record<string, unknown>, key: string): boolean {
  return args[key] === true;
}

function getNumberArg(args: Record<string, unknown>, key: string):
    number | null {
  return typeof args[key] === 'number' && Number.isFinite(args[key]) ?
      args[key] as number :
      null;
}

function skillHasHostFilter(skill: SkillRegistryEntry): boolean {
  return !!skill.hosts && skill.hosts.length > 0 &&
      !skill.hosts.includes('*');
}

async function getCurrentHostForSkills(skills: SkillRegistryEntry[]):
    Promise<string> {
  if (!skills.some(skillHasHostFilter)) {
    return '';
  }
  try {
    const pageInfo = await callNative('getPageInfo') as
        {url?: string; title?: string};
    if (!pageInfo.url) return '';
    return new URL(pageInfo.url).hostname;
  } catch (_) {
    return '';
  }
}

function escapeSkillAttr(value: string): string {
  return value
      .replace(/&/g, '&amp;')
      .replace(/</g, '&lt;')
      .replace(/>/g, '&gt;')
      .replace(/"/g, '&quot;');
}

function escapeSkillBody(value: string): string {
  return value
      .replace(/&/g, '&amp;')
      .replace(/</g, '&lt;')
      .replace(/>/g, '&gt;');
}

function formatActivatedSkill(content: SkillContent): string {
  const id = escapeSkillAttr(content.metadata.id);
  const name = escapeSkillAttr(content.metadata.name);
  return `<activated_skill id="${id}" name="${name}">\n` +
      escapeSkillBody(content.instructions) + '\n</activated_skill>';
}

function getSkillMatches(skillId: string): SkillRegistryEntry[] {
  return getAllSkills().filter(s => s.id === skillId);
}

function hostsMatch(a: string[]|undefined, b: string[]|undefined): boolean {
  const left = a || [];
  const right = b || [];
  return left.length === right.length &&
      left.every((host, index) => host === right[index]);
}

function contentMatchesSkill(
    content: SkillContent, skill: SkillRegistryEntry): boolean {
  return content.metadata.id === skill.id &&
      content.metadata.source === skill.source &&
      content.metadata.name === skill.name &&
      hostsMatch(content.metadata.hosts, skill.hosts);
}

function ambiguousSkillError(skillId: string): Record<string, unknown> {
  return {
    success: false,
    error: 'Skill id is ambiguous for this site: ' + skillId,
  };
}

async function executeActivateSkill(
    args: Record<string, unknown>): Promise<Record<string, unknown>> {
  const skillId = getStringArg(args, 'skill_id').trim();
  if (!skillId) {
    return {success: false, error: 'Missing skill_id for activate_skill'};
  }

  let matches = getSkillMatches(skillId);
  if (matches.length === 0) {
    await refreshSkillRegistry();
    matches = getSkillMatches(skillId);
  }
  if (matches.length === 0) {
    return {success: false, error: 'Unknown skill: ' + skillId};
  }
  if (matches.every(skill => skill.disabled)) {
    return {success: false, error: 'Skill is disabled: ' + skillId};
  }

  const host = await getCurrentHostForSkills(matches);
  const available = matches.filter(
      skill => !skill.disabled && isSkillAvailableForHost(skill, host));
  if (available.length === 0) {
    return {
      success: false,
      error: 'Skill is not available for this site: ' + skillId,
    };
  }
  if (available.length > 1) {
    return ambiguousSkillError(skillId);
  }
  const skill = available[0]!;

  const content = await loadSkillInstructions(skillId);
  if (!content || !content.instructions) {
    return {
      success: false,
      error: 'Skill content unavailable: ' + skillId,
    };
  }
  if (!contentMatchesSkill(content, skill)) {
    return ambiguousSkillError(skillId);
  }

  return {
    success: true,
    skill_id: skillId,
    name: skill.name,
    requires_page_content: skill.requiresPageContent,
    reason: getStringArg(args, 'reason'),
    instructions: formatActivatedSkill(content),
  };
}

function summarizeElementContexts(contexts: ElementContextCapture[]):
    Array<{context_id: string; label: string; index: number}> {
  return contexts.map((context, index) => ({
    context_id: context.contextId || '',
    label: context.label,
    index,
  }));
}

function chooseElementContext(
    contexts: ElementContextCapture[],
    args: Record<string, unknown>):
    {context?: ElementContextCapture; error?: Record<string, unknown>} {
  if (contexts.length === 0) {
    return {error: {error: 'No reusable element context selected.'}};
  }

  const contextId = getStringArg(args, 'context_id');
  if (contextId) {
    const context = contexts.find(item => item.contextId === contextId);
    if (context) return {context};
    return {
      error: {
        error: 'Reusable element context not found.',
        context_id: contextId,
        contexts: summarizeElementContexts(contexts),
      },
    };
  }

  const index = getNumberArg(args, 'index');
  if (index !== null) {
    const context = Number.isInteger(index) ? contexts[index] : undefined;
    if (context) return {context};
    return {
      error: {
        error: 'Reusable element context index out of range.',
        index,
        contexts: summarizeElementContexts(contexts),
      },
    };
  }

  const label = getStringArg(args, 'label').toLowerCase();
  if (label) {
    const exact =
        contexts.find(item => item.label.toLowerCase() === label);
    if (exact) return {context: exact};
    const partial =
        contexts.find(item => item.label.toLowerCase().includes(label));
    if (partial) return {context: partial};
    return {
      error: {
        error: 'Reusable element context label not found.',
        label,
        contexts: summarizeElementContexts(contexts),
      },
    };
  }

  if (contexts.length === 1) return {context: contexts[0]};

  return {
    error: {
      error:
          'Multiple reusable element contexts selected. Provide context_id or index.',
      contexts: summarizeElementContexts(contexts),
    },
  };
}

// Runtime guardrail against capture_screenshot spam. Prompts alone don't
// fully suppress the "screenshot after every action" pattern on weaker
// models; a time-based dedup per (url, viewport) window nudges without
// blocking legitimate re-captures across navigations. 2.5s is short
// enough that an actual navigation settles before the next call, long
// enough that back-to-back "click → screenshot → think → screenshot"
// loops get intercepted.
let lastScreenshotAt_ = 0;
let lastScreenshotUrl_ = '';
const SCREENSHOT_MIN_INTERVAL_MS = 2500;

export type ToolExecutionContext = 'model'|'legacy_ui_one_shot';

export interface ExecuteToolOptions {
  signal?: AbortSignal;
  context?: ToolExecutionContext;
}

const LEGACY_UI_ONE_SHOT_TOOLS =
    new Set(['get_page_info', 'execute_script', 'capture_screenshot']);
const LEGACY_UI_CONTEXT_MARKER = '__daoAgentExecutionContext';

// Space tools, and browser tools that name a space_id, run in a background
// Agent Space through one generic native entry point.
async function executeSpaceTool(
    name: string, args: Record<string, unknown>,
    signal?: AbortSignal): Promise<unknown> {
  const result = await callNative('executeSpaceTool', {name, arguments: args}, {
    signal,
    cancelMethod: 'cancelBrowserTool',
    // The native service owns both the tool deadline and the hand-back wait.
    timeoutMs: null,
  }) as Record<string, unknown>;
  if (name === 'capture_screenshot' && result && !result['error'] &&
      result['media']) {
    return {
      screenshot_taken: true,
      ...result,
      message: 'Screenshot captured successfully.',
    };
  }
  return result;
}

export async function executeTool(
    name: string, args: Record<string, unknown>,
    options: ExecuteToolOptions = {}): Promise<unknown> {
  const context = options.context || 'model';
  if (context === 'legacy_ui_one_shot' &&
      !LEGACY_UI_ONE_SHOT_TOOLS.has(name)) {
    throw new Error(
        `Tool ${name} is not authorized for legacy UI one-shot execution.`);
  }
  const callBrowserNative = (
      method: string, params?: Record<string, unknown>, timeoutMs?: number) =>
      callNative(
          method,
          context === 'legacy_ui_one_shot' ?
              {
                ...(params || {}),
                [LEGACY_UI_CONTEXT_MARKER]: context,
              } :
          params,
          {signal: options.signal, cancelMethod: 'cancelBrowserTool', timeoutMs});
  if (isPluginTool(name)) {
    const plugin = getAgentPlugins().find(p => p.tool === name);
    if (!plugin || !isPluginEnabled(name)) {
      return {error: 'Plugin permission is disabled or configuration is incomplete.',
        code: 'permission_denied', retryable: false};
    }
    return callNative('runBrowserTask', {
      ...args, __daoPlugin: {id: plugin.id, revision: plugin.revision},
    }, {
      signal: options.signal,
      cancelMethod: 'cancelBrowserTool',
      timeoutMs: getCatalogEntries('dao_agent').find(entry => entry.name === name)?.timeoutMs,
    });
  }
  if (isHomeTool(name)) {
    return await callNative('executeHomeTool', {name, arguments: args}, {
      signal: options.signal,
      timeoutMs: name === 'home_request_bootstrap_sources' ? null :
          name === 'home_screenshot' || name === 'home_request_source_access' ?
              150_000 :
          name === 'home_preview' || name === 'home_test_connector' ||
              name === 'home_collect_sample' ? 30_000 : undefined,
    });
  }
  if (context === 'model' &&
      (isSpaceTool(name) || typeof args['space_id'] === 'string')) {
    return await executeSpaceTool(name, args, options.signal);
  }
  switch (name) {
    case 'workspace_read':
    case 'workspace_write':
    case 'workspace_edit':
    case 'apply_patch':
    case 'list_files':
    case 'download':
      return await executeWorkspaceTool(name, args);
    case 'get_page_info':
      return await callBrowserNative('getPageInfo');
    case 'click_element':
      return await callBrowserNative(
          'clickElement', {selector: getStringArg(args, 'selector')});
    case 'agent_click':
      return await callBrowserNative('agentClick', {
        selector: getStringArg(args, 'selector'),
        description: getStringArg(args, 'description'),
      });
    case 'move_cursor':
      return await callBrowserNative('moveCursor', {
        x: args['x'] as number,
        y: args['y'] as number,
      });
    case 'highlight_element':
      return await callBrowserNative('highlightElement', {
        selector: getStringArg(args, 'selector'),
      });
    case 'execute_script':
      return await callBrowserNative('executeScript', {
        code: getStringArg(args, 'code'),
        lockTab: getBooleanArg(args, 'lock_tab'),
      });
    case 'update_soul':
      return await updateSoulByAction(
          getStringArg(args, 'action'), getStringArg(args, 'content'),
          getStringArg(args, 'section') || undefined);
    case 'save_memory': {
      const intent = getStringArg(args, 'intent');
      const outcome = getStringArg(args, 'outcome');
      if (!intent) {
        return {error: 'Missing intent for save_memory'};
      }
      if (!outcome) {
        return {error: 'Missing outcome for save_memory'};
      }
      if (!getBooleanArg(args, 'reusable')) {
        return {
          success: true,
          saved: false,
          reason: 'not_reusable',
          message:
              'Memory was not saved because reusable was not explicitly true.',
        };
      }
      let pageInfo: {url?: string; title?: string} = {};
      try {
        pageInfo = await callBrowserNative('getPageInfo') as
            {url?: string; title?: string};
      } catch (_) { /* best-effort */ }
      let domain = '';
      let pathTemplate = '';
      if (pageInfo.url) {
        try {
          const u = new URL(pageInfo.url);
          domain = u.hostname;
          pathTemplate = u.pathname;
        } catch (_) { /* ignore */ }
      }
      if (!domain) {
        return {
          success: true,
          saved: false,
          reason: 'missing_page_domain',
          message: 'Memory was not saved because the current page domain is unavailable.',
        };
      }
      try {
        await callBrowserNative('saveEpisode', {
          domain,
          pathTemplate,
          url: pageInfo.url || '',
          title: pageInfo.title || '',
          intent,
          outcome,
          entities: '[]',
          toolsUsed: '["save_memory"]',
          confidence: 0.8,
          userAction: intent,
          actionResult: 'helpful',
        });
        return {success: true, saved: true, message: 'Memory saved for ' + domain};
      } catch (e) {
        return {error: 'Failed to save memory: ' + (e as Error).message};
      }
    }
    case 'save_skill': {
      const ok = await saveUserSkill(
          getStringArg(args, 'skill_id'), getStringArg(args, 'skill_md'),
          getStringArg(args, 'host'));
      return ok
          ? {success: true, message: 'Skill saved successfully.'}
          : {success: false, message: 'Failed to save skill.'};
    }
    case 'activate_skill':
      return await executeActivateSkill(args);
    case 'get_accessibility_tree':
      return await callBrowserNative('getAccessibilityTree', {
        filter: getStringArg(args, 'filter') || 'interactive',
      });
    case 'query_elements':
      return await callBrowserNative('queryElements', args);
    case 'wait_for_element':
      return await callBrowserNative('waitForElement', args, 35000);
    case 'fill_by_ref':
      return await callBrowserNative('fillByRef', args);
    case 'click_by_ref':
      return await callBrowserNative('clickByRef', args);
    case 'resolve_element_context': {
      const chosen = chooseElementContext(getReusableElementContexts(), args);
      if (chosen.error) return chosen.error;
      const context = chosen.context!;
      const raw = await callBrowserNative('executeScript', {
        code: makeResolveElementContextScript(context.locator),
        lockTab: false,
      }) as {
        result?: unknown;
        error?: string;
        code?: string;
        retryable?: boolean;
      };
      if (raw.error) return raw;
      const result = typeof raw.result === 'string' ? raw.result :
          JSON.stringify(raw.result ?? {});
      try {
        const parsed = JSON.parse(result);
        return {
          ...parsed,
          context_id: context.contextId,
          label: context.label,
        };
      } catch (_) {
        return {
          error: 'Invalid element context resolver response.',
          result,
        };
      }
    }
    case 'capture_screenshot': {
      const pageInfo = await callBrowserNative('getPageInfo') as {
        url?: string;
        error?: string;
        code?: string;
        retryable?: boolean;
      };
      if (pageInfo.error) return pageInfo;
      const currentUrl = pageInfo?.url || '';
      const now = Date.now();
      const delta = now - lastScreenshotAt_;
      if (context === 'model' && lastScreenshotAt_ > 0 &&
          delta < SCREENSHOT_MIN_INTERVAL_MS &&
          currentUrl === lastScreenshotUrl_) {
        return {
          error:
              `You just captured this page ${delta}ms ago and the URL has ` +
              `not changed. Reuse the previous screenshot — do not call ` +
              `capture_screenshot to "verify" each action. If you need the ` +
              `post-action page state, use get_accessibility_tree instead.`,
        };
      }
      const result = await callBrowserNative(
                         'captureScreenshot',
                         args['clip'] ? {
                           clip: args['clip'],
                           ...(context === 'legacy_ui_one_shot' && args['homeSelection'] ?
                               {homeSelection: args['homeSelection']} : {}),
                         } : undefined) as
          {
            data?: string;
            format?: string;
            media?: {mimeType?: string; data?: string};
            error?: string;
            code?: string;
            retryable?: boolean;
          };
      if (result.error) return result;
      if (context === 'model') {
        lastScreenshotAt_ = now;
        lastScreenshotUrl_ = currentUrl;
      }
      return {
        screenshot_taken: true,
        data: result.data,
        format: result.format,
        media: result.media,
        message: 'Screenshot captured successfully.',
      };
    }
    case 'scroll_down':
      return await callBrowserNative('scrollPage', {...args, direction: 'down', amount: args['amount'] as number});
    case 'scroll_up':
      return await callBrowserNative('scrollPage', {...args, direction: 'up', amount: args['amount'] as number});
    case 'scroll_to_element':
      return await callBrowserNative('scrollToElement', {
        selector: getStringArg(args, 'selector'),
        ref_id: getStringArg(args, 'ref_id'),
      });
    case 'press_key_chord':
      return await callBrowserNative('pressKeyChord', {
        keys: getStringArg(args, 'keys'),
      });
    case 'list_tabs':
      return await callBrowserNative('listTabs');
    case 'switch_tab':
      return await callBrowserNative('switchTab', getTabSelectorArgs(args));
    case 'open_tab':
      return await callBrowserNative('openTab', {
        url: getStringArg(args, 'url'),
      });
    case 'close_tab':
      return await callBrowserNative('closeTab', getTabSelectorArgs(args));
    case 'enable_network_tracking':
      return await callBrowserNative('enableNetworkTracking');
    case 'get_network_requests':
      return await callBrowserNative('getNetworkRequests');
    case 'wait_for_network_response':
      return await callBrowserNative('waitForNetworkResponse', args, 185000);
    case 'clear_network_requests':
      return await callBrowserNative('clearNetworkRequests');
    case 'enable_console_tracking':
      return await callBrowserNative('enableConsoleTracking');
    case 'get_console_messages':
      return await callBrowserNative('getConsoleMessages', {
        filter: getStringArg(args, 'filter'),
      });
    case 'clear_console_messages':
      return await callBrowserNative('clearConsoleMessages');
    case 'type_text':
      return await callBrowserNative('typeText', {
        text: getStringArg(args, 'text'),
        clear: args['clear'] as boolean,
      });
    case 'get_page_html':
      return await callBrowserNative('getPageHtml');
    case 'list_page_resources':
      return await callBrowserNative('listPageResources', {
        type_filter: getStringArg(args, 'type_filter') || 'all',
      });
    case 'get_resource_content':
      return await callBrowserNative('getResourceContent', {
        url: getStringArg(args, 'url'),
        frame_id: getStringArg(args, 'frame_id'),
      });
    case 'get_network_body':
      return await callBrowserNative('getNetworkBody', {
        request_id: getStringArg(args, 'request_id'),
      });
    case 'search_in_resources':
      return await callBrowserNative('searchInResources', {
        pattern: getStringArg(args, 'pattern'),
        flags: getStringArg(args, 'flags') || 'i',
        types: getStringArg(args, 'types') ||
            'Script,Stylesheet,Document',
        max_matches: typeof args['max_matches'] === 'number' ?
            args['max_matches'] :
            20,
      });
    case 'web_search': {
      const query = getStringArg(args, 'query');
      const maxRaw = args['max_results'];
      const max = typeof maxRaw === 'number' ? maxRaw : undefined;
      const cfg = getActiveLLMConfig();
      const resp = await wsRun(
          query, max, {provider: cfg.provider, model: cfg.model});
      return resp;
    }
    case 'fetch_url': {
      const url = getStringArg(args, 'url');
      const withCredentials = getBooleanArg(args, 'with_credentials');
      // Only probe the active tab when the LLM actually opted in to
      // sending cookies — otherwise the same-origin shortcut never
      // fires and the extra IPC is pure waste.
      let activeTabUrl: string|undefined;
      if (withCredentials) {
        try {
          const info = await callBrowserNative('getPageInfo') as
              {url?: string} | null;
          if (info && typeof info.url === 'string') {
            activeTabUrl = info.url;
          }
        } catch (_) { /* best-effort */ }
      }
      const resp = await wsFetch(url, {activeTabUrl, withCredentials});
      return resp;
    }
    default:
      return {error: 'Unknown tool: ' + name};
  }
}

// ---- LLM Streaming ----

export interface UsageInfo {
  prompt_tokens: number;
  completion_tokens: number;
  total_tokens: number;
}

export interface StreamCallbacks {
  onToken: (text: string) => void;
  onToolCall: (toolCall: ToolCall) => void;
  onDone:
      (fullContent: string, toolCalls: ToolCall[],
       usage?: UsageInfo) => void;
  onError: (shortMsg: string, fullError: string) => void;
}

export async function callLLMStreaming(
    msgs: ChatMessage[], callbacks: StreamCallbacks,
    signal?: AbortSignal): Promise<void> {
  await initializeBrowserToolCatalog();
  const cfg = getActiveLLMConfig();
  const {callLLMStreamingWithPi} = await import('./pi_llm_stream.js');
  return callLLMStreamingWithPi(msgs, getAgentToolDefinitions(), callbacks, {
    provider: cfg.provider,
    apiKey: cfg.apiKey,
    baseUrl: cfg.baseUrl,
    model: cfg.model,
    signal,
  });
}

// ---- Agent Stats ----

export interface AgentStats {
  apiCalls: number;
  toolCalls: Record<string, number>;
  promptTokens: number;
  completionTokens: number;
  totalTokens: number;
  estimatedCost: number;
  lastReset: number;
}

function defaultStats(): AgentStats {
  return {
    apiCalls: 0, toolCalls: {}, promptTokens: 0,
    completionTokens: 0, totalTokens: 0,
    estimatedCost: 0, lastReset: Date.now(),
  };
}

let cachedStats: AgentStats = defaultStats();

export function applyAgentStatsSnapshot(stats: AgentStats): void {
  cachedStats = {...stats, toolCalls: {...stats.toolCalls}};
}

function isNonNegativeFiniteNumber(value: unknown): value is number {
  return typeof value === 'number' && value >= 0 && Number.isFinite(value);
}

function isValidUsageToolName(toolName: unknown): toolName is string {
  if (typeof toolName !== 'string' || toolName.length === 0) {
    return false;
  }
  try {
    encodeURIComponent(toolName);
  } catch (_) {
    return false;
  }
  return new TextEncoder().encode(toolName).byteLength <= 128;
}

// Cost rates follow pi-ai's convention: USD per 1,000,000 tokens.
// A token count of 1000 with costPerMTokPrompt=0.5 contributes
// 1000 * 0.5 / 1_000_000 = $0.0005.
export function recordApiCall(
    promptTokens: number, completionTokens: number,
    costPerMTokPrompt = 0, costPerMTokCompletion = 0) {
  if (!isNonNegativeFiniteNumber(promptTokens) ||
      !isNonNegativeFiniteNumber(completionTokens) ||
      !isNonNegativeFiniteNumber(costPerMTokPrompt) ||
      !isNonNegativeFiniteNumber(costPerMTokCompletion)) {
    return;
  }
  const p = promptTokens;
  const c = completionTokens;
  const estimatedCost =
      (p * costPerMTokPrompt + c * costPerMTokCompletion) / 1_000_000;
  if (!Number.isFinite(cachedStats.apiCalls + 1) ||
      !Number.isFinite(cachedStats.promptTokens + p) ||
      !Number.isFinite(cachedStats.completionTokens + c) ||
      !Number.isFinite(cachedStats.totalTokens + p + c) ||
      !Number.isFinite(cachedStats.estimatedCost + estimatedCost)) {
    return;
  }
  cachedStats.apiCalls++;
  cachedStats.promptTokens += p;
  cachedStats.completionTokens += c;
  cachedStats.totalTokens += p + c;
  cachedStats.estimatedCost += estimatedCost;
  chrome.send('recordDaoAgentApiUsage', [
    p, c, costPerMTokPrompt, costPerMTokCompletion,
  ]);
}

export function recordToolCall(toolName: string) {
  if (!isValidUsageToolName(toolName)) {
    return;
  }
  const currentCount = cachedStats.toolCalls[toolName] || 0;
  if ((!Object.prototype.hasOwnProperty.call(cachedStats.toolCalls, toolName) &&
       Object.keys(cachedStats.toolCalls).length >= 128) ||
      !Number.isFinite(currentCount + 1)) {
    return;
  }
  cachedStats.toolCalls[toolName] =
      currentCount + 1;
  chrome.send('recordDaoAgentToolUsage', [toolName]);
}

export function getAgentStats(): AgentStats {
  return {...cachedStats, toolCalls: {...cachedStats.toolCalls}};
}

export function resetAgentStats() {
  cachedStats = defaultStats();
  void callNativeArgs('resetDaoAgentUsageStats').catch(() => {});
}

// ---- Unique ID Generator ----

let uidCounter = 0;
export function uid(): string {
  return 'msg-' + (++uidCounter) + '-' + Date.now();
}

export function generateSessionId(): string {
  return Date.now() + '-' + Math.random().toString(36).slice(2, 8);
}
