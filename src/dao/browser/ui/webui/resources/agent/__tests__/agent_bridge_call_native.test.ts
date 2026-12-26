// Copyright 2026 Dao Browser Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

import {afterEach, describe, expect, it, vi} from 'vitest';

import {
  applyAgentStatsSnapshot,
  BASE_SYSTEM_PROMPT,
  callNative,
  cr,
  executeTool,
  getAgentStats,
  recordApiCall,
  recordToolCall,
  resetAgentStats,
  saveSoul,
} from '../agent_bridge.js';

describe('Agent tab targeting', () => {
  it('resolves the target and verifies it before acting', () => {
    expect(BASE_SYSTEM_PROMPT).toContain('match the title and URL');
    expect(BASE_SYSTEM_PROMPT).toContain('which tab to select');
    expect(BASE_SYSTEM_PROMPT).toMatch(/\*\*request_user_help\*\*.*tab_id/);
    expect(BASE_SYSTEM_PROMPT).not.toContain('request_tab_access');
  });
});

describe('callNative', () => {
  afterEach(() => {
    vi.useRealTimers();
    vi.unstubAllGlobals();
  });

  it('honors custom timeouts for long-running native calls', async () => {
    vi.useFakeTimers();
    const send = vi.fn();
    vi.stubGlobal('chrome', {send});

    const promise = callNative('startManualDream', undefined, {
      timeoutMs: 360000,
    });
    let settled = false;
    promise.then(
        () => {
          settled = true;
        },
        () => {
          settled = true;
        });

    await vi.advanceTimersByTimeAsync(15000);

    expect(settled).toBe(false);
    expect(send).toHaveBeenCalledTimes(1);
    const [, args] = send.mock.calls[0] as [string, unknown[]];
    const [callbackId] = args as [string, Record<string, unknown>];
    cr.webUIResponse(callbackId, true, true);

    await expect(promise).resolves.toBe(true);
  });

  it('waits for the Home source decision within the current turn', async () => {
    vi.useFakeTimers();
    const send = vi.fn();
    vi.stubGlobal('chrome', {send});
    const promise = executeTool('home_request_source_access', {
      base_revision: 'head', draft_id: 'draft', connector_id: 'feed',
    });
    const settled = vi.fn();
    promise.then(settled, settled);
    await vi.advanceTimersByTimeAsync(60000);
    expect(settled).not.toHaveBeenCalled();
    const [, [callbackId]] = send.mock.calls[0]!;
    cr.webUIResponse(callbackId, true, {granted: false});
    await expect(promise).resolves.toEqual({granted: false});
  });

  it('does not time out while bootstrap source approval awaits the user',
     async () => {
       vi.useFakeTimers();
       const send = vi.fn();
       vi.stubGlobal('chrome', {send});

       const promise = executeTool('home_request_bootstrap_sources', {
         base_revision: '',
         draft_id: 'provisional-draft',
         sources: [{
           connector_id: 'github',
           collection_url: 'https://github.com/',
           content_intent: 'activity_feed',
           content_kinds: ['activity'],
         }],
       });
       let settled = false;
       promise.finally(() => {
         settled = true;
       });

       await vi.advanceTimersByTimeAsync(60000);

       expect(settled).toBe(false);
       expect(send).toHaveBeenCalledTimes(1);
       const [method, args] = send.mock.calls[0] as [string, unknown[]];
       expect(method).toBe('executeHomeTool');
       const [callbackId] = args as [string, Record<string, unknown>];
       cr.webUIResponse(callbackId, true, {connector_ids: []});
       await expect(promise).resolves.toEqual({connector_ids: []});
     });

  it('delivers hand-back to the original space tool after a manual takeover', async () => {
    vi.useFakeTimers();
    const send = vi.fn();
    vi.stubGlobal('chrome', {send});
    const promise = executeTool('get_page_info', {space_id: 'task'});
    const handoff = {
      success: false, interrupted: true, space_id: 'task',
      user_changes: {active_tab_id: 'tab'},
    };
    const delivered = expect(promise).resolves.toEqual(handoff);
    await vi.advanceTimersByTimeAsync(5 * 60_000);
    expect(send).toHaveBeenCalledTimes(1);
    expect(send).toHaveBeenCalledWith('executeSpaceTool', [
      expect.any(String), {name: 'get_page_info', arguments: {space_id: 'task'}},
    ]);
    cr.webUIResponse(send.mock.calls[0]![1][0], true, handoff);
    await delivered;
  });

  it('persists soul updates canonically before updating the local cache',
     async () => {
       localStorage.removeItem('dao_agent_soul');
       const send = vi.fn();
       vi.stubGlobal('chrome', {send});

       const promise = saveSoul('Canonical soul');
       expect(localStorage.getItem('dao_agent_soul')).toBeNull();
       expect(send).toHaveBeenCalledTimes(1);
       const [method, args] = send.mock.calls[0] as [string, unknown[]];
       expect(method).toBe('setDaoAgentSetting');
       const [callbackId, key, value] = args as [string, string, string];
       expect(key).toBe('dao_agent_soul');
       expect(value).toBe('Canonical soul');

       cr.webUIResponse(callbackId, true, true);
       await expect(promise).resolves.toBe(true);
       expect(localStorage.getItem('dao_agent_soul')).toBe('Canonical soul');
     });

  it('forwards usage records to native and replaces the immediate cache', () => {
    const send = vi.fn();
    vi.stubGlobal('chrome', {send});
    const setItem = vi.spyOn(Storage.prototype, 'setItem');
    const profileStats = {
      apiCalls: 7,
      toolCalls: {web_search: 3},
      promptTokens: 100,
      completionTokens: 25,
      totalTokens: 125,
      estimatedCost: 0.0002,
      lastReset: 1720000000000,
    };

    recordApiCall(10, 5, 1, 2);
    expect(send).toHaveBeenCalledWith(
        'recordDaoAgentApiUsage', [10, 5, 1, 2]);
    recordToolCall('web_search');
    expect(send).toHaveBeenCalledWith(
        'recordDaoAgentToolUsage', ['web_search']);
    resetAgentStats();
    const resetCall = send.mock.calls.find(
        call => call[0] === 'resetDaoAgentUsageStats');
    expect(resetCall).toBeDefined();
    expect(resetCall![1]).toEqual([expect.any(String)]);
    cr.webUIResponse((resetCall![1] as string[])[0]!, true, true);
    applyAgentStatsSnapshot(profileStats);
    expect(getAgentStats()).toEqual(profileStats);
    expect(setItem).not.toHaveBeenCalled();
  });

  it('rejects invalid usage records before they diverge from native stats', () => {
    const send = vi.fn();
    vi.stubGlobal('chrome', {send});
    const stats = {
      apiCalls: 3,
      toolCalls: {web_search: 2},
      promptTokens: 30,
      completionTokens: 10,
      totalTokens: 40,
      estimatedCost: 0.0001,
      lastReset: 1720000000000,
    };
    applyAgentStatsSnapshot(stats);

    recordApiCall(-1, 0, 0, 0);
    recordApiCall(Number.NaN, 0, 0, 0);
    recordApiCall(0, Number.POSITIVE_INFINITY, 0, 0);
    recordApiCall(0, 0, -1, 0);
    recordApiCall(0, 0, Number.NaN, 0);
    recordApiCall(0, 0, 0, Number.POSITIVE_INFINITY);
    recordToolCall('');
    recordToolCall('a'.repeat(129));
    recordToolCall('\ud800');

    expect(getAgentStats()).toEqual(stats);
    expect(send).not.toHaveBeenCalled();
  });

  it('cancels an in-flight native tool once and ignores a late response',
     async () => {
       const send = vi.fn();
       vi.stubGlobal('chrome', {send});
       const controller = new AbortController();

       const promise = callNative('agentClick', {selector: '#save'}, {
         signal: controller.signal,
         cancelMethod: 'cancelBrowserTool',
       });
       const callbackId =
           (send.mock.calls[0]![1] as unknown[])[0] as string;
       controller.abort();
       controller.abort();

       await expect(promise).rejects.toMatchObject({name: 'AbortError'});
       expect(send).toHaveBeenCalledWith(
           'cancelBrowserTool', [callbackId]);
       expect(send.mock.calls.filter(call => call[0] === 'cancelBrowserTool'))
           .toHaveLength(1);
       expect(() => cr.webUIResponse(callbackId, true, {success: true}))
           .not.toThrow();
     });

  it('marks only explicit legacy UI one-shot Page calls', async () => {
    const send = vi.fn();
    vi.stubGlobal('chrome', {send});

    const promise = executeTool(
        'get_page_info', {},
        {context: 'legacy_ui_one_shot'} as never);
    const [, args] = send.mock.calls[0] as [string, unknown[]];
    const [callbackId, params] =
        args as [string, Record<string, unknown>];

    expect(params).toEqual({
      __daoAgentExecutionContext: 'legacy_ui_one_shot',
    });
    cr.webUIResponse(callbackId, true, {url: 'https://example.com'});
    await expect(promise).resolves.toEqual({url: 'https://example.com'});

    await expect(executeTool(
                     'click_element', {selector: '#save'},
                     {context: 'legacy_ui_one_shot'} as never))
        .rejects.toThrow(
            'not authorized for legacy UI one-shot execution');
    expect(send).toHaveBeenCalledTimes(1);
  });

  it('does not mark default model Page calls', async () => {
    const send = vi.fn();
    vi.stubGlobal('chrome', {send});

    const promise = executeTool('get_page_info', {});
    const [, args] = send.mock.calls[0] as [string, unknown[]];
    const [callbackId, params] =
        args as [string, Record<string, unknown>];

    expect(params).toEqual({});
    cr.webUIResponse(callbackId, true, {code: 'LEASE_BUSY'});
    await expect(promise).resolves.toEqual({code: 'LEASE_BUSY'});
  });

  it('forwards stable and legacy tab selectors without a one-shot marker',
     async () => {
       const send = vi.fn();
       vi.stubGlobal('chrome', {send});

       const switchPromise = executeTool(
           'switch_tab', {tab_id: 'stable-switch', index: 7});
       const [, switchArgs] = send.mock.calls[0] as [string, unknown[]];
       const [switchCallbackId, switchParams] =
           switchArgs as [string, Record<string, unknown>];
       expect(switchParams).toEqual({
         tab_id: 'stable-switch',
         index: 7,
       });
       expect(switchParams).not.toHaveProperty('__daoAgentExecutionContext');
       cr.webUIResponse(switchCallbackId, true, {success: true});
       await expect(switchPromise).resolves.toEqual({success: true});

       const closePromise = executeTool('close_tab', {index: 3});
       const [, closeArgs] = send.mock.calls[1] as [string, unknown[]];
       const [closeCallbackId, closeParams] =
           closeArgs as [string, Record<string, unknown>];
       expect(closeParams).toEqual({
         index: 3,
       });
       expect(closeParams).not.toHaveProperty('tab_id');
       expect(closeParams).not.toHaveProperty('__daoAgentExecutionContext');
       cr.webUIResponse(closeCallbackId, true, {success: true});
       await expect(closePromise).resolves.toEqual({success: true});
     });

  it('delegates resource search to one native executor call', async () => {
    const send = vi.fn();
    vi.stubGlobal('chrome', {send});

    const promise = executeTool('search_in_resources', {
      pattern: 'api\\\\/v1',
      flags: 'i',
      types: 'Script,Document',
      max_matches: 7,
    });

    expect(send).toHaveBeenCalledTimes(1);
    const [method, args] = send.mock.calls[0] as [string, unknown[]];
    const [callbackId, params] =
        args as [string, Record<string, unknown>];
    expect(method).toBe('searchInResources');
    expect(params).toEqual({
      pattern: 'api\\\\/v1',
      flags: 'i',
      types: 'Script,Document',
      max_matches: 7,
    });
    cr.webUIResponse(callbackId, true, {
      searched: 3,
      matches: [],
      truncated: false,
    });

    await expect(promise).resolves.toEqual({
      searched: 3,
      matches: [],
      truncated: false,
    });
  });

  it.each([
    ['fill_by_ref', 'fillByRef', {ref_id: 'ref-1', document_id: 'doc-1',
      snapshot_id: 'snap-1', text: ''}],
    ['wait_for_element', 'waitForElement', {role: 'button', timeout_ms: 30000}],
    ['wait_for_network_response', 'waitForNetworkResponse', {timeout_ms: 180000}],
  ])('forwards %s with cancellation and its full wait budget', async (name, method, args) => {
    vi.useFakeTimers();
    const send = vi.fn();
    vi.stubGlobal('chrome', {send});
    const controller = new AbortController();
    const promise = executeTool(name as string, args as Record<string, unknown>, {
      signal: controller.signal,
    });
    const [callbackId, params] = send.mock.calls[0][1];
    expect(send.mock.calls[0][0]).toBe(method);
    expect(params).toEqual(args);
    if (name !== 'fill_by_ref') {
      await vi.advanceTimersByTimeAsync(name === 'wait_for_element' ? 30000 : 180000);
      expect(send).toHaveBeenCalledTimes(1);
    }
    const rejected = expect(promise).rejects.toMatchObject({name: 'AbortError'});
    controller.abort();
    await rejected;
    expect(send).toHaveBeenLastCalledWith('cancelBrowserTool', [callbackId]);
    cr.webUIResponse(callbackId, true, {late: true});
  });

  it('forwards the safe page and network workflow unchanged', async () => {
    const send = vi.fn();
    vi.stubGlobal('chrome', {send});
    const queryArgs = {
      scope: {selector: '[aria-label="Story panel"]', nth: 'last'},
      role: 'button',
      text: 'Generate',
      text_match: 'exact',
      visible: true,
      enabled: true,
      require_count: 1,
    };
    const queryPromise = executeTool('query_elements', queryArgs);
    const [queryMethod, queryCallArgs] = send.mock.calls[0] as
        [string, unknown[]];
    const [queryCallbackId, queryParams] = queryCallArgs as
        [string, Record<string, unknown>];
    expect(queryMethod).toBe('queryElements');
    expect(queryParams).toEqual(queryArgs);
    cr.webUIResponse(queryCallbackId, true, {
      document_id: 'doc-1', snapshot_id: 'snap-1', matches: [{ref_id: 'ref-1'}],
    });
    await queryPromise;

    const clickArgs = {
      ref_id: 'ref-1',
      document_id: 'doc-1',
      snapshot_id: 'snap-1',
      preconditions: {text: 'Generate', enabled: true},
    };
    const clickPromise = executeTool('click_by_ref', clickArgs);
    const [clickMethod, clickCallArgs] = send.mock.calls[1] as
        [string, unknown[]];
    const [clickCallbackId, clickParams] = clickCallArgs as
        [string, Record<string, unknown>];
    expect(clickMethod).toBe('clickByRef');
    expect(clickParams).toEqual(clickArgs);
    cr.webUIResponse(clickCallbackId, true, {success: true});
    await clickPromise;

    const waitArgs = {
      cursor: 7,
      url_pattern: '*/api/job?id=*',
      json_path: '$.status',
      any_of: ['done', 'failed'],
      select: ['$.status'],
      timeout_ms: 180000,
    };
    const waitPromise = executeTool('wait_for_network_response', waitArgs);
    const [waitMethod, waitCallArgs] = send.mock.calls[2] as
        [string, unknown[]];
    const [waitCallbackId, waitParams] = waitCallArgs as
        [string, Record<string, unknown>];
    expect(waitMethod).toBe('waitForNetworkResponse');
    expect(waitParams).toEqual(waitArgs);
    cr.webUIResponse(waitCallbackId, true, {
      next_cursor: 8, selected: {'$.status': 'done'},
    });
    await waitPromise;
  });
});
