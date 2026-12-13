// Copyright 2026 Dao Browser Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

import {afterEach, describe, expect, it, vi} from 'vitest';

import {
  createMediaObjectUrl,
  GeneratedAppChannel,
  HomeMediaUrls,
  installActionNavigation,
  installHomeElementPickerHitTest,
} from '../generated_runtime.js';

describe('installHomeElementPickerHitTest', () => {
  afterEach(() => {
    document.body.replaceChildren();
    delete (document as Document&{elementFromPoint?: unknown}).elementFromPoint;
    vi.restoreAllMocks();
  });

  it('selects a stable Home node by coordinates without dispatching a click',
     async () => {
    const open = vi.fn();
    const uninstallNavigation = installActionNavigation(document, open);
    const call = vi.fn().mockResolvedValue({selected: true});
    const uninstallPicker = installHomeElementPickerHitTest(
        {call} as unknown as GeneratedAppChannel);
    const postMessage = vi.spyOn(window.parent, 'postMessage')
                            .mockImplementation(() => {});
    const node = document.createElement('a');
    node.dataset['daoNodeId'] = 'feed-card';
    node.dataset['daoAction'] = 'bilibili';
    node.dataset['daoActionUrl'] = 'https://www.bilibili.com/';
    node.textContent = 'Following update';
    document.body.appendChild(node);
    Object.defineProperty(document, 'elementFromPoint', {
      configurable: true,
      value: vi.fn().mockReturnValue(node),
    });

    window.dispatchEvent(new MessageEvent('message', {
      data: {
        daoHomePicker: 1,
        type: 'select',
        requestId: 'request-1',
        x: 20,
        y: 30,
      },
      origin: 'dao://home',
      source: window.parent,
    }));
    await Promise.resolve();
    await Promise.resolve();

    expect(open).not.toHaveBeenCalled();
    expect(call).toHaveBeenCalledWith('selection.set', {nodeId: ''});
    expect(postMessage).toHaveBeenCalledWith(
        expect.objectContaining({
          daoHomePicker: 1,
          type: 'select',
          requestId: 'request-1',
          result: expect.objectContaining({
            status: 'selected',
            nodeId: 'feed-card',
            locator: expect.objectContaining({
              css: 'a[data-dao-node-id="feed-card"]',
            }),
          }),
        }),
        'dao://home');

    uninstallPicker();
    uninstallNavigation();
  });

  it('returns the closest unique node with the pick and clears implicit selection',
     async () => {
       const call = vi.fn().mockResolvedValue({selected: true});
       const uninstall = installHomeElementPickerHitTest(
           {call} as unknown as GeneratedAppChannel);
       const post = vi.spyOn(window.parent, 'postMessage').mockImplementation(() => {});
       document.body.innerHTML = '<section data-dao-node-id="a">A</section>' +
           '<section data-dao-node-id="b"><h2 id="heading">B</h2></section><p>C</p>';
       const hit = vi.fn();
       Object.defineProperty(document, 'elementFromPoint', {
         configurable: true, value: hit,
       });
       try {
         for (const selector of ['section', 'h2', 'p']) {
           hit.mockReturnValue(document.querySelector(selector));
           window.dispatchEvent(new MessageEvent('message', {
             data: {daoHomePicker: 1, type: 'select', requestId: selector, x: 1, y: 2},
             origin: 'dao://home', source: window.parent,
           }));
           await Promise.resolve();
           await Promise.resolve();
         }
         expect(post.mock.calls[1]![0].result.locator.css).toBe('h2#heading');
         expect(post.mock.calls.map(([msg]) => msg.result.nodeId))
             .toEqual(['a', 'b', '']);
         expect(call.mock.calls).toEqual(
             Array(3).fill(['selection.set', {nodeId: ''}]));
       } finally {
         uninstall();
       }
     });

  it('builds a stable selector for an existing Home without node IDs', () => {
    const uninstallPicker = installHomeElementPickerHitTest(
        {call: vi.fn()} as unknown as GeneratedAppChannel);
    const postMessage = vi.spyOn(window.parent, 'postMessage')
                            .mockImplementation(() => {});
    const section = document.createElement('section');
    section.className = 'feed-panel';
    const heading = document.createElement('h2');
    heading.id = 'feed-title';
    heading.textContent = 'Feed';
    section.appendChild(heading);
    document.body.appendChild(section);
    Object.defineProperty(document, 'elementFromPoint', {
      configurable: true,
      value: vi.fn().mockReturnValue(heading),
    });

    window.dispatchEvent(new MessageEvent('message', {
      data: {
        daoHomePicker: 1,
        type: 'hover',
        requestId: 'request-2',
        x: 40,
        y: 50,
      },
      origin: 'dao://home',
      source: window.parent,
    }));

    expect(postMessage).toHaveBeenCalledWith(
        expect.objectContaining({
          type: 'hover',
          requestId: 'request-2',
          result: expect.objectContaining({
            locator: expect.objectContaining({css: 'h2#feed-title'}),
          }),
        }),
        'dao://home');
    uninstallPicker();
  });
});

describe('installActionNavigation', () => {
  it('connects a generated launch action to trusted navigation', () => {
    document.body.innerHTML = `
      <button data-dao-action="github"
          data-dao-action-url="https://github.com/">
        <span id="github-label">GitHub</span>
      </button>`;
    const open = vi.fn();
    const uninstall = installActionNavigation(document, open);
    const event = new MouseEvent('click', {
      bubbles: true,
      cancelable: true,
    });

    document.querySelector('#github-label')!.dispatchEvent(event);

    expect(event.defaultPrevented).toBe(true);
    expect(open).toHaveBeenCalledOnce();
    expect(open).toHaveBeenCalledWith('github', 'https://github.com/');
    uninstall();
  });

  it('ignores elements without the complete launch-action contract', () => {
    document.body.innerHTML = `
      <button data-dao-action="github">GitHub</button>
      <button data-dao-action-url="https://github.com/">Other</button>`;
    const open = vi.fn();
    const uninstall = installActionNavigation(document, open);

    for (const button of document.querySelectorAll('button')) {
      button.click();
    }

    expect(open).not.toHaveBeenCalled();
    uninstall();
  });

  it('owns canonical action clicks before generated handlers run', () => {
    document.body.innerHTML = `
      <button data-dao-action="github"
          data-dao-action-url="https://github.com/">GitHub</button>`;
    const button = document.querySelector('button')!;
    const generatedHandler = vi.fn();
    button.addEventListener('click', generatedHandler);
    const open = vi.fn();
    const uninstall = installActionNavigation(document, open);

    button.click();

    expect(open).toHaveBeenCalledWith('github', 'https://github.com/');
    expect(generatedHandler).not.toHaveBeenCalled();
    uninstall();
  });
});

it('bounds retained media URLs and revokes them when Home closes', () => {
  const revokeObjectURL = vi.fn();
  const createObjectURL = vi.fn(() => 'blob:' + createObjectURL.mock.calls.length);
  vi.stubGlobal('URL', {createObjectURL, revokeObjectURL});
  try {
    const urls = new HomeMediaUrls();
    const blob = new Blob([new Uint8Array(5 * 1024 * 1024)]);
    for (const handle of ['a', 'b', 'c', 'd']) urls.store(handle, blob);
    expect(urls.get('a')).toBeUndefined();
    expect(revokeObjectURL).toHaveBeenCalledExactlyOnceWith('blob:1');
    expect(urls.store('b', blob)).toBe('blob:2');
    urls.clear();
    expect(revokeObjectURL).toHaveBeenCalledTimes(4);
  } finally {
    vi.unstubAllGlobals();
  }
});

describe('GeneratedAppChannel', () => {
  it('ignores replies from the previous document after a same-revision reload', async () => {
    const postMessage = vi.fn();
    const parent = {postMessage} as unknown as Window;
    const sendReply = (channel: GeneratedAppChannel, requestId: string, result: string) =>
      channel.handleMessage(new MessageEvent('message', {
        source: parent, origin: 'dao://home', data: {daoHome: 1, revision: 'rev', requestId, result},
      }));
    const previous = new GeneratedAppChannel(parent, 'dao://home', 'rev');
    const abandoned = previous.call('sources.collect', {connectorId: 'mail'});
    const oldId = postMessage.mock.calls[0]![0].requestId;
    previous.disconnect();
    await expect(abandoned).rejects.toThrow('disconnected');

    const current = new GeneratedAppChannel(parent, 'dao://home', 'rev');
    const read = current.call('sources.collect', {connectorId: 'revenue'});
    expect(sendReply(current, oldId, 'mail')).toBe(false);
    expect(sendReply(current, postMessage.mock.calls[1]![0].requestId, 'revenue')).toBe(true);
    await expect(read).resolves.toBe('revenue');
  });

  it.each(['auth_required', 'session_changed'])('discards stale signed-in data on %s', async code => {
    const parent = {postMessage: vi.fn()} as unknown as Window;
    const discard = vi.fn();
    const channel = new GeneratedAppChannel(parent, 'dao://home', 'rev', discard);
    const read = channel.call('sources.collect', {connectorId: 'feed'});
    const requestId = parent.postMessage.mock.calls[0]![0].requestId;
    const reply = (data: object) => channel.handleMessage(new MessageEvent('message', {
      source: parent, origin: 'dao://home',
      data: {daoHome: 1, revision: 'rev', requestId, ...data},
    }));
    reply({stale: true, result: ['old']});
    await expect(read).resolves.toEqual(['old']);
    reply({error: 'Session ended', code});
    expect(discard).toHaveBeenCalledOnce();
  });

  it.each([false, true])('keeps stale content during revalidation (failure: %s)', async failed => {
    const parent = {postMessage: vi.fn()} as unknown as Window;
    const channel = new GeneratedAppChannel(parent, 'dao://home', 'rev');
    const update = vi.fn();
    const request = channel.call('sources.collect', {connectorId: 'feed'}, update);
    const requestId = parent.postMessage.mock.calls[0]![0].requestId;
    const reply = (data: object) => channel.handleMessage(new MessageEvent('message', {
      source: parent, origin: 'dao://home',
      data: {daoHome: 1, revision: 'rev', requestId, ...data},
    }));
    reply({stale: true, result: ['old']});
    await expect(request).resolves.toEqual(['old']);
    expect(update).not.toHaveBeenCalled();
    expect(channel.pendingCountForTesting).toBe(1);
    reply(failed ? {error: 'offline'} : {result: []});
    expect(update.mock.calls).toEqual(failed ? [] : [[[]]]);
    expect(channel.pendingCountForTesting).toBe(0);
  });

  it('accepts replies only from the exact parent and trusted host origin',
     async () => {
       const parent = {postMessage: vi.fn()} as unknown as Window;
       const channel = new GeneratedAppChannel(
           parent, 'dao://home', 'revision-1');
       const request = channel.call('session.get', {key: 'view'});
       const requestId = parent.postMessage.mock.calls[0]![0].requestId;

       expect(channel.handleMessage(new MessageEvent('message', {
         source: window,
         origin: 'dao://home',
         data: {daoHome: 1, requestId, revision: 'revision-1', result: 'bad'},
       }))).toBe(false);
       expect(channel.handleMessage(new MessageEvent('message', {
         source: parent,
         origin: 'https://attacker.test',
         data: {daoHome: 1, requestId, revision: 'revision-1', result: 'bad'},
       }))).toBe(false);
       expect(channel.handleMessage(new MessageEvent('message', {
         source: parent,
         origin: 'dao://home',
         data: {daoHome: 1, requestId, revision: 'stale', result: 'bad'},
       }))).toBe(false);

       expect(channel.handleMessage(new MessageEvent('message', {
         source: parent,
         origin: 'dao://home',
         data: {daoHome: 1, requestId, revision: 'revision-1', result: 'ok'},
       }))).toBe(true);
       await expect(request).resolves.toBe('ok');
     });

  it('rejects pending requests and clears ephemeral state on disconnect',
     async () => {
       const parent = {postMessage: vi.fn()} as unknown as Window;
       const channel = new GeneratedAppChannel(
           parent, 'dao://home', 'revision-1');
       const request = channel.call('sources.collect', {connectorId: 'feed'});

       channel.disconnect();

       await expect(request).rejects.toThrow('Home runtime disconnected');
       expect(channel.pendingCountForTesting).toBe(0);
     });

  it('preserves typed connector failure codes for card-local states',
     async () => {
       const parent = {postMessage: vi.fn()} as unknown as Window;
       const channel = new GeneratedAppChannel(
           parent, 'dao://home', 'revision-1');
       const request = channel.call('sources.collect', {connectorId: 'feed'});
       const requestId = parent.postMessage.mock.calls[0]![0].requestId;

       channel.handleMessage(new MessageEvent('message', {
         source: parent,
         origin: 'dao://home',
         data: {
           daoHome: 1,
           requestId,
           revision: 'revision-1',
           error: 'Sign in required',
           code: 'auth_required',
         },
       }));

       await expect(request).rejects.toMatchObject({
         message: 'Sign in required',
         code: 'auth_required',
       });
     });

  it('turns bounded media bytes into a local object URL', () => {
    const create = vi.fn().mockReturnValue('blob:home-media');

    expect(createMediaObjectUrl({
      mime: 'image/png',
      base64: btoa('png'),
    }, create)).toBe('blob:home-media');
    expect(create).toHaveBeenCalledWith(expect.any(Blob));
    expect(() => createMediaObjectUrl({
      mime: 'text/html',
      base64: btoa('unsafe'),
    }, create)).toThrow('Invalid Home media response');
  });
});
