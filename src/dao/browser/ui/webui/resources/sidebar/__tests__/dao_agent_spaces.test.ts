// Copyright 2026 Dao Browser Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

import {afterEach, beforeAll, beforeEach, describe, expect, it, vi} from 'vitest';

import type {AgentSpaceData, AgentSpacesState} from '../dao_agent_spaces.js';
import {SIDEBAR_POINTER_EXITED_EVENT} from '../sidebar_bridge.js';

vi.mock('//resources/lit/v3_0/lit.rollup.js', async () => {
  return await import('./lit_test_shim.js');
});

vi.mock('//resources/js/load_time_data.js', () => ({
  loadTimeData: {
    getString: (id: string) => `[${id}]`,
    getStringF: (id: string, value: string) => `[${id}:${value}]`,
  },
}));

interface TestAgentSpaces extends HTMLElement {
  updateComplete: Promise<boolean>;
}

function space(extra: Partial<AgentSpaceData> = {}): AgentSpaceData {
  return {
    space_id: 's1-abcd',
    name: 'Compare prices',
    state: 'running',
    owner: 'Dao Agent',
    status: '',
    created_at: 0,
    tab_count: 1,
    window_visible: false,
    events: [],
    ...extra,
  };
}

function push(event: string, payload: unknown) {
  (window as unknown as {
    cr: {webUIListenerCallback: (event: string, ...args: unknown[]) => void},
  }).cr.webUIListenerCallback(event, payload);
}

async function createElement(state: AgentSpacesState) {
  const send = vi.fn();
  (globalThis as unknown as {chrome: {send: typeof send}}).chrome = {send};
  const el = document.createElement('dao-agent-spaces') as TestAgentSpaces;
  document.body.appendChild(el);
  await el.updateComplete;
  push('agentSpacesChanged', state);
  await el.updateComplete;
  return {el, send};
}

function click(target: Element) {
  target.dispatchEvent(
      new MouseEvent('click', {bubbles: true, cancelable: true, composed: true}));
}

function expectRuleStyle(
    el: HTMLElement, selector: string,
    check: (style: CSSStyleDeclaration) => void) {
  const ctor = customElements.get('dao-agent-spaces') as unknown as {
    styles: {strings: string[]};
  };
  const style = document.createElement('style');
  style.textContent = ctor.styles.strings.join('');
  const host = document.createElement('div');
  host.innerHTML = el.shadowRoot!.innerHTML;
  document.head.appendChild(style);
  document.body.appendChild(host);
  try {
    const target = host.querySelector<HTMLElement>(selector);
    expect(target).not.toBeNull();
    check(getComputedStyle(target!));
  } finally {
    host.remove();
    style.remove();
  }
}

describe('dao-agent-spaces', () => {
  beforeAll(async () => {
    await import('../dao_agent_spaces.js');
  });

  beforeEach(() => {
    document.body.innerHTML = '';
    // jsdom does not implement scrolling.
    HTMLElement.prototype.scrollIntoView = vi.fn();
  });

  afterEach(() => {
    document.body.innerHTML = '';
    vi.useRealTimers();
    vi.restoreAllMocks();
    Reflect.deleteProperty(HTMLElement.prototype, 'scrollIntoView');
    delete (globalThis as unknown as {chrome?: unknown}).chrome;
  });

  it('requests state and renders nothing without tasks', async () => {
    const {el, send} =
        await createElement({spaces: [], currentSpaceId: ''});

    expect(send).toHaveBeenCalledWith('getAgentSpaces', []);
    expect(el.shadowRoot!.querySelector('.row')).toBeNull();
  });

  it('lists tasks with their latest step and asks for the user', async () => {
    const {el} = await createElement({
      spaces: [
        space({
          events: [{
            time: 0,
            tool: 'click_by_ref',
            label: 'Open the cart',
            url: 'https://shop.example/',
            pending: true,
            ok: false,
          }],
        }),
        space({
          space_id: 's2-ef01',
          name: 'Book a table',
          state: 'user_in_control',
          handoff_reason: 'help_requested',
          handoff_message: 'Sign in',
        }),
      ],
      currentSpaceId: '',
    });

    const details = Array.from(el.shadowRoot!.querySelectorAll('.detail'))
                        .map(node => node.textContent!.trim());
    expect(details).toEqual([
      'Open the cart',
      '[daoAgentSpaceNeedsYou:Sign in]',
    ]);
  });

  it('explains why Dao stopped an inactive task', async () => {
    const {el} = await createElement({
      spaces: [
        space({state: 'stopped', stop_reason: 'inactive'}),
        space({space_id: 's2-ef01', state: 'stopped'}),
      ],
      currentSpaceId: '',
    });

    const details = Array.from(el.shadowRoot!.querySelectorAll('.detail'))
                        .map(node => node.textContent!.trim());
    expect(details).toEqual([
      '[daoAgentSpaceStateStoppedInactive]',
      '[daoAgentSpaceStateStopped]',
    ]);
  });

  it('stops a task without opening its panel', async () => {
    const {el, send} =
        await createElement({spaces: [space()], currentSpaceId: ''});
    const stop = el.shadowRoot!.querySelectorAll('.icon-btn')[1]!;

    click(stop);

    expect(send).toHaveBeenCalledWith('agentSpaceAction', ['stop', 's1-abcd']);
    expect(send).not.toHaveBeenCalledWith('startAgentSpaceStream',
                                          ['s1-abcd']);
  });

  it('scrolls to the open panel once while streaming the task', async () => {
    const {el, send} =
        await createElement({spaces: [space()], currentSpaceId: ''});

    click(el.shadowRoot!.querySelector('.row')!);
    await el.updateComplete;
    expect(send).toHaveBeenCalledWith('startAgentSpaceStream', ['s1-abcd']);
    const scroll = vi.mocked(HTMLElement.prototype.scrollIntoView);
    expect(scroll).toHaveBeenCalledWith({block: 'nearest'});
    expect(scroll.mock.contexts[0]).toBe(
        el.shadowRoot!.querySelector('.space.expanded'));

    push('agentSpaceFrame', {spaceId: 's1-abcd', dataUrl: 'data:image/jpeg;x'});
    await el.updateComplete;
    expect(el.shadowRoot!.querySelector('.frame img')!.getAttribute('src'))
        .toBe('data:image/jpeg;x');
    expect(scroll).toHaveBeenCalledTimes(1);

    click(el.shadowRoot!.querySelector('.row')!);
    await el.updateComplete;
    expect(send).toHaveBeenCalledWith('stopAgentSpaceStream', []);
  });

  it.each(['pointerleave', 'scroll', 'native exit', 'disconnect', 'collapsed',
           'removed', 'finished', 'stopped'])(
      'cancels pending and active hover capture on %s', async reason => {
        vi.useFakeTimers();
        for (const delay of [0, 300]) {
          const {el, send} = await createElement({
            spaces: [space()], currentSpaceId: '',
          });
          const row = el.shadowRoot!.querySelector('.row')!;
          row.dispatchEvent(new MouseEvent('pointerenter'));
          vi.advanceTimersByTime(delay);
          if (delay) {
            expect(send).toHaveBeenCalledWith(
                'showAgentSpacePreview', [1032, 0, 's1-abcd']);
          }
          send.mockClear();

          if (reason === 'pointerleave') {
            row.dispatchEvent(new MouseEvent('pointerleave'));
          } else if (reason === 'scroll') {
            el.shadowRoot!.querySelector('.space-list')!.dispatchEvent(
                new Event('scroll'));
          } else if (reason === 'native exit') {
            window.dispatchEvent(new Event(SIDEBAR_POINTER_EXITED_EVENT));
          } else if (reason === 'disconnect') {
            el.remove();
          } else if (reason === 'collapsed') {
            click(el.shadowRoot!.querySelector('.section-header')!);
          } else {
            push('agentSpacesChanged', {
              spaces: reason === 'removed' ? [] : [space({
                state: reason as 'finished'|'stopped',
              })],
              currentSpaceId: '',
            });
          }
          await el.updateComplete;
          vi.advanceTimersByTime(1000);

          expect(send).not.toHaveBeenCalledWith(
              'showAgentSpacePreview', expect.anything());
          if (delay) {
            expect(send).toHaveBeenCalledWith('hideAgentSpacePreview', []);
          }
          el.remove();
        }
      });

  it('keeps long task lists scrollable below the header', async () => {
    const {el} = await createElement({
      spaces: Array.from({length: 16}, (_, i) => space({
        space_id: String(i),
        state: i < 8 ? 'finished' : 'running',
      })),
      currentSpaceId: '',
    });
    const rows = el.shadowRoot!.querySelectorAll(
        '.section-heading + .space-list .row');
    expect(rows).toHaveLength(16);
    expectRuleStyle(el, '.space-list', style => {
      expect(style.maxHeight).toBe('40vh');
      expect(style.overflowY).toBe('auto');
    });
  });

  it('counts running tasks in the section header', async () => {
    const {el} = await createElement({
      spaces: [
        space(),
        space({space_id: 's2-ef01', state: 'user_in_control'}),
        space({space_id: 's3-2345', state: 'finished', summary: 'Done'}),
      ],
      currentSpaceId: '',
    });

    expect(el.shadowRoot!.querySelector('.section-header .count')!
               .textContent!.trim())
        .toBe('2');
  });

  it.each([false, true])(
      'closes only completed tasks from the header when collapsed=%s',
      async collapsed => {
        const remaining = [
          space(),
          space({space_id: 'controlled', state: 'user_in_control'}),
          space({space_id: 'stopped', state: 'stopped'}),
        ];
        const {el, send} = await createElement({
          spaces: [
            space({space_id: 'done1', state: 'finished'}),
            ...remaining,
            space({space_id: 'done2', state: 'finished'}),
          ],
          currentSpaceId: '',
        });
        const root = el.shadowRoot!;
        if (collapsed) {
          click(root.querySelector('.section-header')!);
        } else {
          click(root.querySelector('.row')!);
        }
        await el.updateComplete;

        const button = root.querySelector<HTMLButtonElement>(
            '.dismiss-completed')!;
        expect(button.getAttribute('aria-label'))
            .toBe('[daoAgentSpaceDismissCompleted]');
        expect(button.title).toBe(button.getAttribute('aria-label'));
        send.mockClear();
        button.focus();
        button.click();

        expect(send.mock.calls).toEqual([
          ['agentSpaceAction', ['dismiss', 'done1']],
          ['agentSpaceAction', ['dismiss', 'done2']],
        ]);

        push('agentSpacesChanged', {spaces: remaining, currentSpaceId: ''});
        // The Lit shim replaces the heading on render, unlike real Lit.
        expect(root.activeElement).toBe(root.querySelector('.section-header'));
        await el.updateComplete;
        expect(root.querySelector('.dismiss-completed')).toBeNull();
        expect(root.querySelector('.section-header')!
                   .getAttribute('aria-expanded')).toBe(String(!collapsed));
        expect(root.querySelectorAll('.row'))
            .toHaveLength(collapsed ? 0 : remaining.length);
        expect(root.querySelector('.panel')).toBeNull();
      });

  it('updates each task tab badge only when it has multiple tabs', async () => {
    const {el} = await createElement({
      spaces: [space(), space({space_id: 's2-ef01', tab_count: 3})],
      currentSpaceId: '',
    });
    const root = el.shadowRoot!;
    const rows = root.querySelectorAll('.row');
    expect(rows[0]!.querySelector('.tab-count')).toBeNull();
    expect(rows[1]!.querySelector('.tab-count')!.textContent!.trim()).toBe('3');

    click(rows[0]!);
    await el.updateComplete;
    for (const count of [2, 8, 1, 0]) {
      push('agentSpacesChanged', {
        spaces: [space({tab_count: count})], currentSpaceId: '',
      });
      await el.updateComplete;

      const badge = root.querySelector('.name-line .tab-count');
      if (count >= 2) {
        expect(badge!.textContent!.trim()).toBe(String(count));
        expect(badge!.getAttribute('title'))
            .toBe(`[daoAgentSpaceTabCount:${count}]`);
        expect(badge!.getAttribute('aria-label'))
            .toBe(badge!.getAttribute('title'));
      } else {
        expect(badge).toBeNull();
      }
      expect(root.querySelector('.row')!.getAttribute('aria-expanded'))
          .toBe('true');
      expect(root.querySelector('.section-header .count')!.textContent!.trim())
          .toBe('1');
    }
  });

  it('collapses the task list while keeping the count up to date', async () => {
    const {el, send} = await createElement({
      spaces: [space(), space({space_id: 's2-ef01', state: 'finished'})],
      currentSpaceId: '',
    });
    const header = () =>
        el.shadowRoot!.querySelector<HTMLButtonElement>('.section-header')!;
    expect(header().tagName).toBe('BUTTON');
    expect(header().getAttribute('aria-expanded')).toBe('true');
    expect(el.shadowRoot!.querySelectorAll('.row')).toHaveLength(2);

    header().click();
    await el.updateComplete;

    expect(header().getAttribute('aria-expanded')).toBe('false');
    expect(header().textContent).toContain('[daoAgentSpacesTitle]');
    expect(header().querySelector('.count')!.textContent!.trim()).toBe('1');
    expect(el.shadowRoot!.querySelector('.row')).toBeNull();
    expect(send).not.toHaveBeenCalledWith('agentSpaceAction', expect.anything());

    push('agentSpacesChanged', {
      spaces: [space({status: 'Reading the page'}), space({space_id: 's2-ef01'})],
      currentSpaceId: '',
    });
    await el.updateComplete;
    expect(header().getAttribute('aria-expanded')).toBe('false');
    expect(header().querySelector('.count')!.textContent!.trim()).toBe('2');
    expect(el.shadowRoot!.querySelector('.row')).toBeNull();

    header().click();
    await el.updateComplete;

    expect(header().getAttribute('aria-expanded')).toBe('true');
    expect(el.shadowRoot!.querySelectorAll('.row')).toHaveLength(2);
    expect(el.shadowRoot!.querySelector('.detail')!.textContent!.trim())
        .toBe('Reading the page');
  });

  it('stops the open panel stream when the section is collapsed', async () => {
    const {el, send} =
        await createElement({spaces: [space()], currentSpaceId: ''});
    click(el.shadowRoot!.querySelector('.row')!);
    await el.updateComplete;
    expect(el.shadowRoot!.querySelector('.panel')).not.toBeNull();
    send.mockClear();

    click(el.shadowRoot!.querySelector('.section-header')!);
    await el.updateComplete;
    expect(send).toHaveBeenCalledWith('stopAgentSpaceStream', []);
    expect(send).not.toHaveBeenCalledWith('agentSpaceAction', expect.anything());
    expect(el.shadowRoot!.querySelector('.panel')).toBeNull();

    send.mockClear();
    push('agentSpaceFrame', {spaceId: 's1-abcd', dataUrl: 'data:image/jpeg;stale'});
    click(el.shadowRoot!.querySelector('.section-header')!);
    await el.updateComplete;
    expect(el.shadowRoot!.querySelector('.row')).not.toBeNull();
    expect(el.shadowRoot!.querySelector('.panel')).toBeNull();
    expect(send).not.toHaveBeenCalledWith(
        'startAgentSpaceStream', expect.anything());
  });

  it('offers to resolve a step only the user can do', async () => {
    const {el, send} = await createElement({
      spaces: [
        space({
          state: 'user_in_control',
          handoff_reason: 'file_chooser',
        }),
        space({
          space_id: 's2-ef01',
          state: 'user_in_control',
          handoff_reason: 'manual_takeover',
        }),
      ],
      currentSpaceId: '',
    });

    const resolve = el.shadowRoot!.querySelectorAll('.btn.attention');
    expect(resolve).toHaveLength(1);
    expect(el.shadowRoot!.querySelector('.state-icon.attention')).not.toBeNull();
    expect(el.shadowRoot!.querySelector('.state-icon.control')).not.toBeNull();

    click(resolve[0]!);
    expect(send).toHaveBeenCalledWith('agentSpaceAction', ['show', 's1-abcd']);
    expect(send).not.toHaveBeenCalledWith('startAgentSpaceStream',
                                          ['s1-abcd']);
  });

  it('shows the summary of a finished task with a remove button',
     async () => {
       const {el, send} = await createElement({
         spaces: [space({state: 'finished', summary: 'Sony is the best'})],
         currentSpaceId: '',
       });

       const detail = el.shadowRoot!.querySelector('.detail.result')!;
       expect(detail.textContent!.trim()).toBe('Sony is the best');
       expect(el.shadowRoot!.querySelector('.state-icon.finished'))
           .not.toBeNull();

       click(el.shadowRoot!.querySelector('.row-actions.always .icon-btn')!);
       expect(send).toHaveBeenCalledWith('agentSpaceAction',
                                         ['dismiss', 's1-abcd']);
     });

  it.each(['finished', 'stopped'] as const)(
      'opens %s task results with saved pages and no live controls',
      async state => {
        const {el, send} = await createElement({
          spaces: [space({
            state,
            summary: 'Found the answer\nDetails remain readable',
            tab_count: 2,
            tabs: [
              {tab_id: 't1', title: 'Result', url: 'https://example.com/one',
               active: false},
              {tab_id: 't2', title: '', url: 'https://example.com/two',
               active: true},
            ],
          })],
          currentSpaceId: '',
        });
        const row = el.shadowRoot!.querySelector('.row')!;
        row.dispatchEvent(new KeyboardEvent('keydown', {
          key: state === 'finished' ? 'Enter' : ' ',
          bubbles: true, cancelable: true,
        }));
        await el.updateComplete;

        const root = el.shadowRoot!;
        expect(root.querySelector('.row')!.getAttribute('aria-expanded'))
            .toBe('true');
        expect(root.querySelector('.result-summary')!.textContent)
            .toContain('Found the answer\nDetails remain readable');
        const pages = root.querySelectorAll('.result-tab');
        expect(pages).toHaveLength(2);
        expect(root.querySelector('.tab-count')!.textContent!.trim()).toBe('2');
        expect(pages[1]!.textContent).toContain('https://example.com/two');
        expect(root.querySelector('.frame')).toBeNull();
        expect(root.querySelector('.card-buttons')).toBeNull();
        expect(send).not.toHaveBeenCalledWith(
            'startAgentSpaceStream', expect.anything());
        click(pages[1]!);
        expect(send).toHaveBeenCalledWith(
            'agentSpaceAction', ['open_result_tab', 's1-abcd', 't2']);
        click(root.querySelector('.results .btn')!);
        expect(send).toHaveBeenCalledWith(
            'agentSpaceAction', ['dismiss', 's1-abcd']);
      });

  it('keeps an open task expanded when it ends and stops streaming', async () => {
    const {el, send} = await createElement({spaces: [space()], currentSpaceId: ''});
    click(el.shadowRoot!.querySelector('.row')!);
    await el.updateComplete;
    send.mockClear();
    push('agentSpacesChanged', {
      spaces: [space({state: 'finished', summary: 'Done'})], currentSpaceId: '',
    });
    await el.updateComplete;
    expect(send).toHaveBeenCalledWith('stopAgentSpaceStream', []);
    expect(el.shadowRoot!.querySelector('.results')).not.toBeNull();
    expect(el.shadowRoot!.querySelector('.result-hint')!.textContent)
        .toContain('[daoAgentSpaceNoSavedPages]');

    push('agentSpacesChanged', {spaces: [], currentSpaceId: ''});
    await el.updateComplete;
    expect(el.shadowRoot!.querySelector('.panel')).toBeNull();
  });

  it('stops the previous stream when opening a historical task', async () => {
    const {el, send} = await createElement({
      spaces: [space(), space({space_id: 's2', state: 'finished'})],
      currentSpaceId: '',
    });
    click(el.shadowRoot!.querySelectorAll('.row')[0]!);
    await el.updateComplete;
    send.mockClear();
    click(el.shadowRoot!.querySelectorAll('.row')[1]!);
    await el.updateComplete;
    expect(send).toHaveBeenCalledWith('stopAgentSpaceStream', []);
    expect(send).not.toHaveBeenCalledWith(
        'startAgentSpaceStream', expect.anything());
    expect(el.shadowRoot!.querySelector('.results')).not.toBeNull();
  });

  it('leads the open card with the current status and recent steps',
     async () => {
       const events = ['Open the shop', 'Find the search box', 'Type Pro',
                       'Press search', 'Add to compare']
                          .map((label, i) => ({
                            time: i,
                            tool: 'click_by_ref',
                            label,
                            url: 'https://shop.example/',
                            pending: i === 4,
                            ok: i !== 4,
                          }));
       const {el} = await createElement({
         spaces: [space({status: 'Comparing Pro models', events})],
         currentSpaceId: '',
       });

       click(el.shadowRoot!.querySelector('.row')!);
       await el.updateComplete;

       const root = el.shadowRoot!;
       expect(root.querySelector('.now-text')!.textContent!.trim())
           .toBe('Comparing Pro models');
       expect(root.querySelector('.space.expanded .detail')!.textContent!
                  .trim())
           .toBe('[daoAgentSpaceStartedBy:Dao Agent]');
       const steps = () => Array.from(root.querySelectorAll('.step'))
                               .map(node => node.textContent!.trim());
       expect(steps()).toEqual(['Add to compare', 'Press search', 'Type Pro']);
       expect(root.querySelector('.step.pending')!.textContent!.trim())
           .toBe('Add to compare');

       click(root.querySelector('.link-btn')!);
       await el.updateComplete;
       expect(steps()).toHaveLength(5);
       expect(root.querySelector('.link-btn')!.textContent!.trim())
           .toBe('[daoAgentSpaceShowFewerSteps]');
     });

  it('does not repeat the newest step without a status', async () => {
    const {el} = await createElement({
      spaces: [space({
        events: [{
          time: 0,
          tool: 'click_by_ref',
          label: 'Open the cart',
          url: 'https://shop.example/',
          pending: true,
          ok: false,
        }],
      })],
      currentSpaceId: '',
    });

    click(el.shadowRoot!.querySelector('.row')!);
    await el.updateComplete;

    expect(el.shadowRoot!.querySelector('.now-text')!.textContent!.trim())
        .toBe('Open the cart');
    expect(el.shadowRoot!.querySelector('.timeline')).toBeNull();
  });

  it('shows hand back in the task window while the user has control',
     async () => {
       const {el, send} = await createElement({
         spaces: [space({state: 'user_in_control'})],
         currentSpaceId: 's1-abcd',
       });

       expect(el.shadowRoot!.querySelector('.bar')).not.toBeNull();
       const handBack = el.shadowRoot!.querySelector('.btn.primary')!;
       expect(handBack.textContent).toContain('[daoAgentSpaceHandBack]');

       click(handBack);
       expect(send).toHaveBeenCalledWith('agentSpaceAction',
                                         ['hand_back', 's1-abcd']);
     });

  it('wraps long task names and detailed help messages in the task window bar',
     async () => {
       const reason =
           'Sign in to the Cloudflare account that has access to yatoon-prod ' +
           'and open the IP Geolocation settings page';
       const {el} = await createElement({
         spaces: [space({
           name: 'Verify Cloudflare IP Geolocation configuration',
           state: 'user_in_control',
           handoff_reason: 'help_requested',
           handoff_message: reason,
         })],
         currentSpaceId: 's1-abcd',
       });

       const name = el.shadowRoot!.querySelector<HTMLElement>('.bar .name')!;
       const detail =
           el.shadowRoot!.querySelector<HTMLElement>('.bar .detail')!;
       expect(name.textContent)
           .toBe('Verify Cloudflare IP Geolocation configuration');
       expect(detail.textContent).toBe(`[daoAgentSpaceNeedsYou:${reason}]`);
       expect(detail.classList.contains('attention')).toBe(true);

       expectRuleStyle(el, '.bar .name', nameStyle => {
         expect(nameStyle.whiteSpace).toBe('normal');
         expect(nameStyle.textOverflow).toBe('clip');
         expect(nameStyle.overflowWrap).toBe('anywhere');
       });

       expectRuleStyle(el, '.bar .detail', detailStyle => {
         expect(detailStyle.whiteSpace).toBe('pre-wrap');
         expect(detailStyle.textOverflow).toBe('clip');
         expect(detailStyle.overflowWrap).toBe('anywhere');
         expect(detailStyle.overflowY).toBe('auto');
         expect(detailStyle.maxHeight).toBe('40vh');
         expect(detailStyle.getPropertyValue('-webkit-line-clamp')).toBe('');
       });
     });

  it('wraps attention rows and expanded active task details in the sidebar',
     async () => {
       const reason =
           'Sign in with the account authorized to inspect yatoon-prod';
       const {el} = await createElement({
         spaces: [space({
           name: 'Verify Cloudflare IP Geolocation configuration',
           state: 'user_in_control',
           handoff_reason: 'help_requested',
           handoff_message: reason,
         })],
         currentSpaceId: '',
       });

       expectRuleStyle(el, '.row .detail.attention', collapsedStyle => {
         expect(collapsedStyle.whiteSpace).toBe('normal');
         expect(collapsedStyle.overflowWrap).toBe('anywhere');
         expect(collapsedStyle.getPropertyValue('-webkit-line-clamp'))
             .toBe('3');
       });

       click(el.shadowRoot!.querySelector('.row')!);
       await el.updateComplete;

       expectRuleStyle(el, '.space.expanded .row .name', expandedNameStyle => {
         expect(expandedNameStyle.whiteSpace).toBe('normal');
         expect(expandedNameStyle.textOverflow).toBe('clip');
         expect(expandedNameStyle.overflowWrap).toBe('anywhere');
       });

       const nowText =
           el.shadowRoot!.querySelector<HTMLElement>('.now-text.attention')!;
       expect(nowText.textContent).toBe(`[daoAgentSpaceNeedsYou:${reason}]`);
       expectRuleStyle(el, '.now-text.attention', nowStyle => {
         expect(nowStyle.whiteSpace).toBe('pre-wrap');
         expect(nowStyle.overflowWrap).toBe('anywhere');
         expect(nowStyle.overflowY).toBe('auto');
         expect(nowStyle.getPropertyValue('-webkit-line-clamp')).toBe('');
       });

       push('agentSpacesChanged', {
         spaces: [space({
           name: 'Verify Cloudflare IP Geolocation configuration',
           state: 'finished',
           summary: 'Checked setting',
           tabs: [{
             tab_id: 't1',
             title: 'Cloudflare IP Geolocation Dashboard',
             url: 'https://dash.cloudflare.com/',
             active: true,
           }],
         })],
         currentSpaceId: '',
       });
       await el.updateComplete;

       expectRuleStyle(el, '.result-tab .name', resultTabNameStyle => {
         expect(resultTabNameStyle.whiteSpace).toBe('nowrap');
         expect(resultTabNameStyle.textOverflow).toBe('ellipsis');
       });
     });
});
