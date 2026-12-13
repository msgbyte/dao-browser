// Copyright 2026 Dao Browser Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

import {isPluginEnabled, isPluginTool} from './agent_plugins.js';

// Hardcoded catalog of agent tools, grouped by purpose. The source of truth
// for tool definitions themselves still lives in agent_bridge.ts — this
// file only adds category metadata and a persisted enable/disable set so
// the settings UI can present them in groups and users can opt out of
// individual tools or entire groups.
//
// Semantics: we store ONLY the disabled tool names in localStorage. Tools
// absent from the set are enabled. That means newly added tools in future
// releases are enabled by default without a migration.

export interface ToolGroup {
  id: string;
  label: string;
  toolNames: string[];
}

export const TOOL_GROUPS: ToolGroup[] = [
  {
    id: 'page',
    label: 'Page',
    toolNames: [
      'get_page_info',
      'get_page_html',
      'get_accessibility_tree',
      'query_elements',
      'wait_for_element',
      'resolve_element_context',
      'capture_screenshot',
      'click_element',
      'agent_click',
      'click_by_ref',
      'fill_by_ref',
      'move_cursor',
      'highlight_element',
      'scroll_down',
      'scroll_up',
      'scroll_to_element',
      'press_key_chord',
      'type_text',
      'execute_script',
    ],
  },
  {
    id: 'tabs',
    label: 'Tabs',
    toolNames: ['list_tabs', 'switch_tab', 'open_tab', 'close_tab'],
  },
  {
    id: 'space',
    label: 'Agent Spaces',
    toolNames: [
      'create_space',
      'list_spaces',
      'set_space_status',
      'request_user_help',
      'finish_space',
      'handle_dialog',
      'run_browser_script',
    ],
  },
  {
    id: 'devtools',
    label: 'DevTools',
    toolNames: [
      'enable_network_tracking',
      'get_network_requests',
      'wait_for_network_response',
      'clear_network_requests',
      'get_network_body',
      'enable_console_tracking',
      'get_console_messages',
      'clear_console_messages',
      'list_page_resources',
      'get_resource_content',
      'search_in_resources',
    ],
  },
  {
    id: 'memory-skills',
    label: 'Memory & Skills',
    toolNames: ['update_soul', 'save_memory', 'save_skill', 'activate_skill'],
  },
  {
    id: 'web',
    label: 'Web',
    toolNames: ['web_search', 'fetch_url'],
  },
  {
    id: 'workspace',
    label: 'Workspace',
    toolNames: [
      'workspace_read',
      'workspace_write',
      'workspace_edit',
      'apply_patch',
      'list_files',
      'download',
    ],
  },
  {
    id: 'home',
    label: 'Home',
    toolNames: [
      'home_get_manifest',
      'home_list_files',
      'home_read_file',
      'home_get_diagnostics',
      'home_get_selected_element',
      'home_apply_patch',
      'home_replace_files',
      'home_add_asset',
      'home_read_draft',
      'home_diff',
      'home_preview',
      'home_inspect',
      'home_screenshot',
      'home_publish',
      'home_rollback',
      'home_list_connectors',
      'home_collect_sample',
      'home_test_connector',
      'home_request_source_access',
      'home_list_versions',
      'home_export_project',
      'home_get_bootstrap_brief',
      'home_request_bootstrap_sources',
    ],
  },
];

const STORAGE_KEY = 'dao_disabled_tools';
const COLLAPSED_STORAGE_KEY = 'dao_tool_groups_expanded';
const CHANNEL_NAME = 'dao-tool-config';

// Cross-view notification channel. Settings view posts after a change,
// chat view listens to push the new tool list into the live agent.
export const toolConfigChannel = new BroadcastChannel(CHANNEL_NAME);

function readDisabled(): Set<string> {
  try {
    const raw = localStorage.getItem(STORAGE_KEY);
    if (!raw) return new Set();
    const parsed = JSON.parse(raw);
    if (Array.isArray(parsed)) {
      return new Set(parsed.filter((v): v is string => typeof v === 'string'));
    }
  } catch (_) { /* fall through */ }
  return new Set();
}

function writeDisabled(set: Set<string>) {
  try {
    localStorage.setItem(STORAGE_KEY, JSON.stringify([...set]));
  } catch (_) { /* storage full / disabled — ignore */ }
  // Notify other views in the same document AND other agent tabs.
  toolConfigChannel.postMessage({type: 'changed'});
  // BroadcastChannel does not echo to the poster, so also dispatch a
  // same-window event for views inside the same document to observe.
  window.dispatchEvent(new Event('dao-tool-config-changed'));
}

export function isToolEnabled(name: string): boolean {
  return isPluginTool(name) ? isPluginEnabled(name) : !readDisabled().has(name);
}

export function getDisabledTools(): Set<string> {
  return readDisabled();
}

export function setToolEnabled(name: string, enabled: boolean): void {
  const set = readDisabled();
  if (enabled) {
    set.delete(name);
  } else {
    set.add(name);
  }
  writeDisabled(set);
}

export function setGroupEnabled(groupId: string, enabled: boolean): void {
  const group = TOOL_GROUPS.find(g => g.id === groupId);
  if (!group) return;
  const set = readDisabled();
  for (const name of group.toolNames) {
    if (enabled) set.delete(name);
    else set.add(name);
  }
  writeDisabled(set);
}

export type GroupState = 'all' | 'some' | 'none';

export function getGroupState(groupId: string): GroupState {
  const group = TOOL_GROUPS.find(g => g.id === groupId);
  if (!group || group.toolNames.length === 0) return 'none';
  const disabled = readDisabled();
  let enabledCount = 0;
  for (const name of group.toolNames) {
    if (!disabled.has(name)) enabledCount++;
  }
  if (enabledCount === group.toolNames.length) return 'all';
  if (enabledCount === 0) return 'none';
  return 'some';
}

export function countEnabled(groupId: string): {enabled: number; total: number} {
  const group = TOOL_GROUPS.find(g => g.id === groupId);
  if (!group) return {enabled: 0, total: 0};
  const disabled = readDisabled();
  let enabledCount = 0;
  for (const name of group.toolNames) {
    if (!disabled.has(name)) enabledCount++;
  }
  return {enabled: enabledCount, total: group.toolNames.length};
}

// Collapse state: we persist the set of EXPANDED group ids (opposite of
// the disabled-tools scheme) so groups default to collapsed when the user
// has never touched the settings — the Tools panel stays compact on first
// open, and unknown future group ids also default to collapsed.
function readExpanded(): Set<string> {
  try {
    const raw = localStorage.getItem(COLLAPSED_STORAGE_KEY);
    if (!raw) return new Set();
    const parsed = JSON.parse(raw);
    if (Array.isArray(parsed)) {
      return new Set(parsed.filter((v): v is string => typeof v === 'string'));
    }
  } catch (_) { /* fall through */ }
  return new Set();
}

function writeExpanded(set: Set<string>) {
  try {
    localStorage.setItem(COLLAPSED_STORAGE_KEY, JSON.stringify([...set]));
  } catch (_) { /* ignore */ }
}

export function isGroupExpanded(groupId: string): boolean {
  return readExpanded().has(groupId);
}

export function setGroupExpanded(groupId: string, expanded: boolean): void {
  const set = readExpanded();
  if (expanded) set.add(groupId);
  else set.delete(groupId);
  writeExpanded(set);
}
