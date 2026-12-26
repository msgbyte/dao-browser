// Copyright 2026 Dao Browser Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

import {readFileSync} from 'node:fs';

import {afterEach, beforeEach, describe, expect, it, vi} from 'vitest';

const injectedCatalog = vi.hoisted(() => ({
  json: '',
  getString: vi.fn<(key: string) => string>(),
}));

vi.mock('//resources/js/load_time_data.js', () => ({
  loadTimeData: {
    getString: (key: string) => injectedCatalog.getString(key),
  },
}));

import {
  getBrowserToolDefinitions,
  getCatalogEntries,
  initializeBrowserToolCatalog,
  validateBrowserToolCatalog,
} from '../browser_tool_catalog.js';

function loadCatalogResource(): unknown {
  return JSON.parse(readFileSync(
      'src/dao/browser/ui/webui/resources/agent/browser_tool_catalog.json',
      'utf8'));
}

describe('browser_tool_catalog', () => {
  beforeEach(() => {
    injectedCatalog.json = JSON.stringify(loadCatalogResource());
    injectedCatalog.getString.mockImplementation((key: string) => {
      expect(key).toBe('browser_tool_catalog_json');
      return injectedCatalog.json;
    });
  });

  afterEach(() => {
    injectedCatalog.getString.mockReset();
  });

  it('retries after invalid injected catalog data is corrected', async () => {
    injectedCatalog.json = '{';

    await expect(initializeBrowserToolCatalog()).rejects.toThrow(
        'browser tool catalog load failed: invalid injected JSON');
    injectedCatalog.json = JSON.stringify(loadCatalogResource());
    await initializeBrowserToolCatalog();

    expect(injectedCatalog.getString).toHaveBeenCalledTimes(2);
    expect(getBrowserToolDefinitions('mcp')).toHaveLength(45);
  });

  it('exposes exactly 45 browser tools to MCP', async () => {
    await initializeBrowserToolCatalog();
    const names = getBrowserToolDefinitions('mcp').map(
        tool => tool.function.name);

    expect(names).toHaveLength(45);
    expect(names).not.toContain('resolve_element_context');
    expect([...names].sort()).toEqual([
      'agent_click',
      'capture_screenshot',
      'clear_console_messages',
      'clear_network_requests',
      'click_by_ref',
      'click_element',
      'close_tab',
      'create_space',
      'enable_console_tracking',
      'enable_network_tracking',
      'execute_script',
      'fill_by_ref',
      'finish_space',
      'get_accessibility_tree',
      'get_console_messages',
      'get_network_body',
      'get_network_requests',
      'get_page_html',
      'get_page_info',
      'get_resource_content',
      'get_site_skills',
      'handle_dialog',
      'highlight_element',
      'list_page_resources',
      'list_spaces',
      'list_tabs',
      'move_cursor',
      'open_tab',
      'press_key_chord',
      'query_elements',
      'request_tab_access',
      'request_user_help',
      'run_browser_script',
      'run_browser_task',
      'save_skill',
      'scroll_down',
      'scroll_to_element',
      'scroll_up',
      'search_in_resources',
      'set_space_status',
      'switch_tab',
      'type_text',
      'upload_files',
      'wait_for_element',
      'wait_for_network_response',
    ]);
    expect([...new Set(getCatalogEntries('mcp').map(entry => entry.group))]
               .sort())
        .toEqual(['devtools', 'page', 'space', 'tabs']);
  });

  it('limits file uploads to external agents and requires current refs', () => {
    const tool = validateBrowserToolCatalog(loadCatalogResource()).tools.find(
        entry => entry.name === 'upload_files');
    expect(tool?.clients).toEqual(['mcp']);
    expect(tool?.sideEffect).toBe('destructive');
    expect(tool?.inputSchema.required).toEqual(
        ['ref_id', 'document_id', 'snapshot_id']);
    expect(tool?.inputSchema.properties).toMatchObject({
      files: {type: 'array', items: {required: ['name']}},
      paths: {type: 'array', items: {type: 'string'}},
    });
  });

  it('keeps page approval MCP-only and requires a reason', async () => {
    await initializeBrowserToolCatalog();
    const tool = getCatalogEntries('mcp').find(
        entry => entry.name === 'request_tab_access');
    expect(tool?.clients).toEqual(['mcp']);
    expect(tool?.group).toBe('tabs');
    expect(tool?.inputSchema.required).toEqual(['reason']);
    expect(tool?.inputSchema.properties).toHaveProperty('tab_id');
    expect(tool?.inputSchema.properties).toMatchObject({
      tab_title: {type: 'string', description: expect.stringContaining('exact')},
      reason: {description: expect.stringContaining('which tab to select')},
    });
    expect(tool?.description).toContain('tab_title');
    expect(tool?.description).toContain('before calling');
    expect(tool?.description).toContain('verify');
    expect(getCatalogEntries('dao_agent').some(
        entry => entry.name === 'request_tab_access')).toBe(false);
  });

  it('directs both clients to the task tab for a user handoff', () => {
    const tools = validateBrowserToolCatalog(loadCatalogResource()).tools;
    const help = tools.find(entry => entry.name === 'request_user_help');
    expect(help?.clients).toEqual(['dao_agent', 'mcp']);
    expect(help?.description).toContain('tab_id');
    expect(help?.inputSchema.properties.reason.description).toContain('title');
    expect(tools.find(entry => entry.name === 'run_browser_script')?.description)
        .toContain('space.help(reason, {tabId})');
  });

  it('shares the bounded Jev task with Agent and MCP', () => {
    const task = validateBrowserToolCatalog(loadCatalogResource()).tools.find(
        entry => entry.name === 'run_browser_task');
    expect(task?.clients).toEqual(['dao_agent', 'mcp']);
    expect(task?.timeoutMs).toBe(65000);
    expect(task?.inputSchema.required).toEqual(['goal', 'completion']);
    expect(task?.inputSchema.additionalProperties).toBe(false);
  });

  it('exposes skill saving only to MCP without page or space routing', async () => {
    await initializeBrowserToolCatalog();
    const entry = getCatalogEntries('mcp').find(e => e.name === 'save_skill');
    expect(entry?.clients).toEqual(['mcp']);
    expect(entry?.sideEffect).toBe('destructive');
    expect(entry?.inputSchema.required).toEqual(['skill_id', 'skill_md', 'host']);
    expect(entry?.inputSchema.additionalProperties).toBe(false);
    const schema = getBrowserToolDefinitions('mcp').find(
        tool => tool.function.name === 'save_skill')?.function.parameters;
    expect(schema?.properties).not.toHaveProperty('space_id');
    expect(schema?.properties).not.toHaveProperty('tab_id');
    expect(getCatalogEntries('dao_agent').some(e => e.name === 'save_skill'))
        .toBe(false);
  });

  it('exposes the safe query-click-wait workflow', () => {
    const entries = validateBrowserToolCatalog(loadCatalogResource()).tools;
    const query = entries.find(entry => entry.name === 'query_elements');
    const click = entries.find(entry => entry.name === 'click_by_ref');
    const fill = entries.find(entry => entry.name === 'fill_by_ref');
    const elementWait = entries.find(entry => entry.name === 'wait_for_element');
    const enableNetwork =
        entries.find(entry => entry.name === 'enable_network_tracking');
    const wait =
        entries.find(entry => entry.name === 'wait_for_network_response');

    expect(query?.inputSchema.properties).toHaveProperty('scope');
    expect(query?.inputSchema.properties).toHaveProperty('require_count');
    for (const tool of [query, elementWait]) {
      expect(tool?.inputSchema.properties.editable).toMatchObject({type: 'boolean'});
    }
    expect(query?.inputSchema.properties.scope.properties).toEqual(
        expect.objectContaining({
          ref_id: expect.any(Object),
          document_id: expect.any(Object),
          snapshot_id: expect.any(Object),
        }));
    expect(query?.inputSchema.properties.scope.required).toEqual([]);
    expect(click?.inputSchema.required).toEqual(
        expect.arrayContaining(['ref_id', 'document_id', 'snapshot_id']));
    expect(click?.inputSchema.properties).toHaveProperty('preconditions');
    expect(click?.inputSchema.properties.preconditions.required).toEqual([]);
    for (const tool of [click, fill]) {
      expect(tool?.inputSchema.properties.preconditions.properties).toMatchObject({
        name: {type: 'string'}, value: {type: 'string'}, href: {type: 'string'},
        checked: {type: 'boolean'}, in_viewport: {type: 'boolean'},
        sensitive: {type: 'boolean'},
      });
    }
    expect(fill?.inputSchema.required).toEqual(
        expect.arrayContaining(['ref_id', 'document_id', 'snapshot_id', 'text']));
    expect(elementWait?.inputSchema.properties).toHaveProperty('enabled');
    expect(elementWait?.inputSchema.properties.timeout_ms)
        .toMatchObject({maximum: 30000});
    expect(enableNetwork?.description).toContain('cursor');
    expect(wait?.inputSchema.properties).toHaveProperty('cursor');
    expect(wait?.inputSchema.properties).toHaveProperty('json_path');
    expect(wait?.inputSchema.properties).toHaveProperty('any_of');
    expect(wait?.inputSchema.properties).toHaveProperty('select');
  });

  it('keeps resolve_element_context available to Dao Agent only', async () => {
    await initializeBrowserToolCatalog();

    expect(getBrowserToolDefinitions('dao_agent').some(
        tool => tool.function.name === 'resolve_element_context')).toBe(true);
    expect(getBrowserToolDefinitions('mcp').some(
        tool => tool.function.name === 'resolve_element_context')).toBe(false);
  });

  it('rejects duplicate browser tool names', () => {
    const catalog = loadCatalogResource() as {tools: unknown[]};
    expect(() => validateBrowserToolCatalog({
      version: 1,
      tools: [...catalog.tools, catalog.tools[0]],
    })).toThrow('duplicate browser tool name');
  });

  it('requires every browser tool to declare execution metadata', () => {
    const entries = validateBrowserToolCatalog(loadCatalogResource()).tools;
    for (const entry of entries) {
      expect(entry.name).toBeTruthy();
      expect(entry.description).toBeTruthy();
      expect(entry.inputSchema.type).toBe('object');
      expect(entry.group).toMatch(/^(devtools|page|space|tabs)$/);
      expect(entry.clients.length).toBeGreaterThan(0);
      expect(entry.sideEffect).toMatch(/^(read|interaction|destructive)$/);
      expect(entry.timeoutMs).toBeGreaterThan(0);
    }
  });

  it('documents exact frame matching for resource content', () => {
    const entries = validateBrowserToolCatalog(loadCatalogResource()).tools;
    const resource = entries.find(entry => entry.name === 'get_resource_content');
    const frameId =
        resource?.inputSchema.properties?.['frame_id'] as
        {description?: string}|undefined;

    expect(frameId?.description).toContain('omitted');
    expect(frameId?.description).toContain('exact');
    expect(frameId?.description).not.toContain('Defaults to the main frame');
  });

  it('keeps page interaction distinct from browser tab switching', () => {
    const entries = validateBrowserToolCatalog(loadCatalogResource()).tools;
    const accessibilityTree =
        entries.find(entry => entry.name === 'get_accessibility_tree');
    const switchTab = entries.find(entry => entry.name === 'switch_tab');

    expect(accessibilityTree?.description)
        .toContain('Use this before interacting with page elements');
    expect(switchTab?.description)
        .toContain('not for page-local tabs, links, buttons, or menu items');
  });

  it('asks get_site_skills callers to explain why existing site skills are needed',
     () => {
       const entries = validateBrowserToolCatalog(loadCatalogResource()).tools;
       const getSiteSkills =
           entries.find(entry => entry.name === 'get_site_skills');

       expect(getSiteSkills?.description)
           .toContain('why you need to read existing saved skills for this site');
       expect(getSiteSkills?.description)
           .toContain('rather than generically describing browsing or fetching site information');
     });
});
