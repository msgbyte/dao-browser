// Copyright 2026 Dao Browser Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

import {readFileSync} from 'node:fs';

import {beforeEach, describe, expect, it, vi} from 'vitest';

const bridge = vi.hoisted(() => ({
  getHomeSnapshot: vi.fn(),
  getHomeVersions: vi.fn(),
  getHomeFiles: vi.fn(),
  readHomeFile: vi.fn(),
  getHomePermission: vi.fn(),
  getHomeExternalEditor: vi.fn(),
  stopHomeExternalEditor: vi.fn(),
  getHomeExternalSession: vi.fn(),
  getHomeSessionActive: vi.fn(),
  stopHomeExternalSession: vi.fn(),
  notifyHomeExternalSessionReady: vi.fn(),
  approveHomePermission: vi.fn(),
  cancelHomePermission: vi.fn(),
  resolveHomeBootstrapPermission: vi.fn(),
  addListener: vi.fn(),
  removeListener: vi.fn(),
  openHomeAgent: vi.fn(),
  rollbackHome: vi.fn(),
  resetHome: vi.fn(),
  revokeHomeConnector: vi.fn(),
  exportHome: vi.fn(),
  importHome: vi.fn(),
  cancelHomeSession: vi.fn(),
  openHomeNavigation: vi.fn(),
  setHomeSelection: vi.fn(),
  startHomeConnector: vi.fn(),
  startHomeDraftConnector: vi.fn(),
  callHomeConnectorPage: vi.fn(),
  finishHomeConnector: vi.fn(),
  resolveHomeMedia: vi.fn(),
  completeHomeAgentConnector: vi.fn(),
  notifyHomeAgentPreviewLoaded: vi.fn(),
  resolveHomeScreenshot: vi.fn(),
  recordHomeRuntimeError: vi.fn(),
}));

vi.mock('//resources/lit/v3_0/lit.rollup.js', async () => {
  return await import('../../sidebar/__tests__/lit_test_shim.js');
});

vi.mock('//resources/js/load_time_data.js', () => ({
  loadTimeData: {
    getString: (key: string) => key,
    getStringF: (key: string, ...values: string[]) =>
        `${key}:${values.join(':')}`,
  },
}));

vi.mock('../home_bridge.js', () => bridge);

type HomeApp = HTMLElement&{
  loading_: boolean;
  snapshot_: {hasProject: boolean; revision: string; entry: string}|null;
  readSource_: (path: string) => Promise<void>;
  updateComplete: Promise<boolean>;
};

async function createApp(): Promise<HomeApp> {
  await import('../dao_home_app.js');
  const appClass = customElements.get('dao-home-app') as typeof HTMLElement&{
    invokeLifecycleCallbacksForTesting?: boolean;
  };
  appClass.invokeLifecycleCallbacksForTesting = true;
  const app = document.createElement('dao-home-app') as HomeApp;
  document.body.appendChild(app);
  await vi.waitFor(() => expect(app.loading_).toBe(false));
  await vi.waitFor(() => {
    expect(app.shadowRoot!.querySelector('.loading')).toBeNull();
  });
  return app;
}

async function selectBackup(app: HomeApp, contents: string): Promise<void> {
  const input = app.shadowRoot!.querySelector<HTMLInputElement>(
      'input[type="file"]')!;
  Object.defineProperty(input, 'files', {
    value: [new File([contents], 'backup.json')],
    configurable: true,
  });
  input.dispatchEvent(new Event('change'));
  await vi.waitFor(() => expect(app.shadowRoot!.querySelector(
      '[data-test="project-confirmation"]')).not.toBeNull());
}

describe('dao-home-app', () => {
  beforeEach(() => {
    document.body.innerHTML = '';
    Object.defineProperty(document, 'hidden', {
      configurable: true,
      value: false,
    });
    vi.clearAllMocks();
    bridge.getHomeVersions.mockResolvedValue([]);
    bridge.getHomeFiles.mockResolvedValue([]);
    bridge.readHomeFile.mockResolvedValue('');
    bridge.getHomePermission.mockResolvedValue(null);
    bridge.getHomeExternalEditor.mockResolvedValue(null);
    bridge.getHomeExternalSession.mockResolvedValue(null);
    bridge.getHomeSessionActive.mockResolvedValue(true);
    bridge.approveHomePermission.mockResolvedValue({});
    bridge.cancelHomePermission.mockResolvedValue(true);
    bridge.resolveHomeBootstrapPermission.mockResolvedValue({});
    bridge.resetHome.mockResolvedValue({
      hasProject: false,
      revision: '',
      entry: '',
      connectors: [],
    });
    bridge.addListener.mockImplementation((eventName, listener) => ({
      eventName,
      uid: 1,
      listener,
    }));
    bridge.getHomeSnapshot.mockResolvedValue({
      hasProject: false,
      revision: '',
      entry: '',
      connectors: [],
    });
  });

  it('exposes exactly the two approved primary empty-state actions',
     async () => {
       const app = await createApp();
       const actions = [...app.shadowRoot!.querySelectorAll<HTMLElement>(
           '[data-empty-action]')];

       expect(actions.map(action => action.dataset.emptyAction)).toEqual([
         'create', 'history',
       ]);

       actions[0]!.click();
       actions[1]!.click();
       expect(bridge.openHomeAgent).toHaveBeenNthCalledWith(1, 'create');
       expect(bridge.openHomeAgent).toHaveBeenNthCalledWith(2, 'history');
     });

  it('opens the Agent in edit mode from a published Home', async () => {
    bridge.getHomeSnapshot.mockResolvedValue({
      hasProject: true, revision: 'revision-1', entry: 'index.html', connectors: [],
    });
    const app = await createApp();
    const menu = app.shadowRoot!.querySelector<HTMLDetailsElement>(
        '[data-test="project-menu"]')!;
    menu.querySelector('summary')!.click();
    const edit = [...menu.querySelectorAll('button')].find(
        button => button.textContent.trim() === 'daoHomeEditWithDao')!;
    edit.click();
    expect(bridge.openHomeAgent).toHaveBeenCalledExactlyOnceWith('edit', 'revision-1');
  });

  it('frames a published project only at the untrusted app origin', async () => {
    bridge.getHomeSnapshot.mockResolvedValue({
      hasProject: true,
      revision: 'revision-1',
      entry: 'index.html',
      connectors: [],
    });
    const app = await createApp();
    const frame = app.shadowRoot!.querySelector<HTMLIFrameElement>(
        '[data-test="project-frame"]');

    expect(frame).not.toBeNull();
    expect(frame!.src).toBe(
        'chrome-untrusted://dao-home-app/revision-1/index.html?route=%2F');
    expect(frame!.getAttribute('sandbox'))
        .toBe('allow-scripts allow-forms');
  });

  it('lets the published project fill the browser-owned content card',
     async () => {
       await import('../dao_home_app.js');
       const ctor = customElements.get('dao-home-app') as
           typeof HTMLElement&{styles: {strings: string[]}};
       const cssText = ctor.styles.strings.join('');

       expect(cssText).toMatch(/\.canvas\s*{[^}]*inset:\s*0;/s);
       expect(cssText).not.toMatch(/\.canvas\s*{[^}]*border(?:-radius)?:/s);
     });

  it.each([
    {url: 'https://example.test/path?q=home#section', active: true, opens: true},
    {url: 'http://example.test/', active: true, opens: true},
    {url: 'https://example.test/', active: false, opens: false},
    {url: 'file:///private/example', active: true, opens: false},
  ])('handles navigation to $url with user activation $active',
     async ({url, active, opens}) => {
       bridge.getHomeSnapshot.mockResolvedValue({
         hasProject: true, revision: 'revision-1', entry: 'index.html', connectors: [],
       });
       const app = await createApp();
       const frame = app.shadowRoot!.querySelector<HTMLIFrameElement>(
           '[data-test="project-frame"]')!;
       const postMessage = vi.fn();
       Object.defineProperty(frame, 'contentWindow', {value: {postMessage}});

       const message = new MessageEvent('message', {
         source: frame.contentWindow,
         origin: 'null',
         data: {
           daoHome: 1, requestId: 'link', revision: 'revision-1',
           method: 'navigation.open', params: {url},
         },
       });
       Object.defineProperty(message, 'userActivation', {value: {isActive: active}});
       window.dispatchEvent(message);

       await vi.waitFor(() => expect(postMessage).toHaveBeenCalledWith(
           expect.objectContaining(opens ? {result: {opened: true}} :
                                           {error: expect.any(String)}), '*'));
       expect(app.shadowRoot!.querySelector('[role="dialog"]')).toBeNull();
       if (opens) {
         expect(bridge.openHomeNavigation).toHaveBeenCalledExactlyOnceWith(url);
       } else {
         expect(bridge.openHomeNavigation).not.toHaveBeenCalled();
       }
     });

  it('opens a validated launch action without a confirmation dialog',
     async () => {
       bridge.getHomeSnapshot.mockResolvedValue({
         hasProject: true,
         revision: 'revision-1',
         entry: 'index.html',
         connectors: [],
       });
       const app = await createApp();
       const frame = app.shadowRoot!.querySelector<HTMLIFrameElement>(
           '[data-test="project-frame"]')!;
       Object.defineProperty(frame, 'contentWindow', {value: {postMessage: vi.fn()}});

       window.dispatchEvent(new MessageEvent('message', {
         source: frame.contentWindow,
         origin: 'null',
         data: {
           daoHome: 1,
           requestId: 'action-1',
           revision: 'revision-1',
           method: 'navigation.openAction',
           params: {
             actionId: 'github',
             url: 'https://github.com/',
           },
         },
       }));

       await vi.waitFor(() => {
         expect(bridge.openHomeNavigation).toHaveBeenCalledWith(
             'https://github.com/');
       });
       expect(app.shadowRoot!.querySelector(
           '[data-test="navigation-dialog"]')).toBeNull();
     });

  it('opens a collected feed item without a confirmation dialog', async () => {
    bridge.getHomeSnapshot.mockResolvedValue({
      hasProject: true,
      revision: 'revision-1',
      entry: 'index.html',
      connectors: [],
    });
    const app = await createApp();
    const frame = app.shadowRoot!.querySelector<HTMLIFrameElement>(
        '[data-test="project-frame"]')!;
    Object.defineProperty(frame, 'contentWindow', {value: {postMessage: vi.fn()}});

    window.dispatchEvent(new MessageEvent('message', {
      source: frame.contentWindow,
      origin: 'null',
      data: {
        daoHome: 1,
        requestId: 'feed-1',
        revision: 'revision-1',
        method: 'navigation.openFeedItem',
        params: {
          sourceId: 'github',
          url: 'https://github.com/example/project',
        },
      },
    }));

    await vi.waitFor(() => {
      expect(bridge.openHomeNavigation).toHaveBeenCalledWith(
          'https://github.com/example/project');
    });
    expect(app.shadowRoot!.querySelector(
        '[data-test="navigation-dialog"]')).toBeNull();
  });

  it('destroys the untrusted session whenever Home becomes hidden',
     async () => {
       bridge.getHomeSnapshot.mockResolvedValue({
         hasProject: true,
         revision: 'revision-1',
         entry: 'index.html',
         connectors: [],
       });
       const app = await createApp();
       expect(app.shadowRoot!.querySelectorAll('iframe')).toHaveLength(2);

       Object.defineProperty(document, 'hidden', {
         configurable: true,
         value: true,
       });
       bridge.getHomeSessionActive.mockResolvedValue(false);
       document.dispatchEvent(new Event('visibilitychange'));

       await vi.waitFor(() => {
         expect(app.shadowRoot!.querySelectorAll('iframe')).toHaveLength(0);
       });
       expect(bridge.cancelHomeSession).toHaveBeenCalled();

       Object.defineProperty(document, 'hidden', {
         configurable: true,
         value: false,
       });
       bridge.getHomeSessionActive.mockResolvedValue(true);
       document.dispatchEvent(new Event('visibilitychange'));

       await vi.waitFor(() => {
         expect(app.shadowRoot!.querySelectorAll('iframe')).toHaveLength(2);
       });
     });

  it('restores a backup on an empty Home without starting an Agent', async () => {
    const app = await createApp();
    expect(app.shadowRoot!.textContent).toContain('daoHomeHistoryScope');
    await selectBackup(app, '{}');
    expect(app.shadowRoot!.textContent).toContain('daoHomeRestoreBackupTitle');
    expect(bridge.importHome).not.toHaveBeenCalled();
    bridge.importHome.mockResolvedValue({code: 'invalid', error: 'bad file'});
    app.shadowRoot!.querySelector<HTMLButtonElement>(
        '[data-test="confirm-project-action"]')!.click();
    await vi.waitFor(() => expect(app.shadowRoot!.textContent)
        .toContain('daoHomeImportFailed'));
    expect(bridge.importHome).toHaveBeenCalledExactlyOnceWith('', '{}');
    expect(bridge.openHomeAgent).not.toHaveBeenCalled();
  });

  it.each(['reset', 'rollback', 'import'])(
      'cancels a pending %s if another user publishes', async action => {
        const published = {
          hasProject: true, revision: 'v1', entry: 'index.html', connectors: [],
        };
        bridge.getHomeSnapshot.mockResolvedValue(published);
        bridge.getHomeVersions.mockResolvedValue([
          {id: 'v0', summary: 'Initial'}, {id: 'v1', summary: 'New'},
        ]);
        const app = await createApp();
        const root = app.shadowRoot!;
        if (action === 'reset') {
          root.querySelector<HTMLButtonElement>('[data-test="reset-home"]')!.click();
        } else if (action === 'import') {
          await selectBackup(app, '{}');
        } else {
          [...root.querySelectorAll('button')].find(
              el => el.textContent.trim() === 'daoHomeVersionHistory')!.click();
          await app.updateComplete;
          root.querySelector<HTMLButtonElement>('.version-card:not(:disabled)')!.click();
        }
        await app.updateComplete;
        const oldButton = root.querySelector<HTMLButtonElement>(
            '[data-test="project-confirmation"] .dialog-actions button:last-child')!;
        expect(oldButton).not.toBeNull();
        bridge.getHomeSnapshot.mockResolvedValue({...published, revision: 'v2'});
        bridge.addListener.mock.calls.find(
            ([name]) => name === 'dao-home-project-changed')![1]();
        await vi.waitFor(() => expect(app.snapshot_?.revision).toBe('v2'));
        expect(root.querySelector('[data-test="project-confirmation"]')).toBeNull();
        oldButton.click();
        expect(bridge.resetHome).not.toHaveBeenCalled();
        expect(bridge.rollbackHome).not.toHaveBeenCalled();
        expect(bridge.importHome).not.toHaveBeenCalled();
      });

  it('never downloads an empty or failed export', async () => {
    bridge.getHomeSnapshot.mockResolvedValue({
      hasProject: true, revision: 'v1', entry: 'index.html', connectors: [],
    });
    const app = await createApp();
    const download = vi.spyOn(HTMLAnchorElement.prototype, 'click')
        .mockImplementation(() => {});
    try {
      for (const result of ['', {code: 'export_failed', error: 'private'}]) {
        bridge.exportHome.mockResolvedValueOnce(result);
        app.shadowRoot!.querySelector<HTMLButtonElement>(
            '[data-test="export-home"]')!.click();
        await vi.waitFor(() => expect(app.shadowRoot!.textContent)
            .toContain('daoHomeExportFailed'));
        expect(download).not.toHaveBeenCalled();
      }
    } finally {
      download.mockRestore();
    }
  });

  it('offers current-only export on a history limit, only after consent',
     async () => {
       bridge.getHomeSnapshot.mockResolvedValue({
         hasProject: true, revision: 'v1', entry: 'index.html', connectors: [],
       });
       const app = await createApp();
       const download = vi.spyOn(HTMLAnchorElement.prototype, 'click')
           .mockImplementation(() => {});
       const create = vi.fn(() => 'blob:test');
       vi.stubGlobal('URL', class extends URL {
         static override createObjectURL = create;
         static override revokeObjectURL = vi.fn();
       });
       try {
         bridge.exportHome
             .mockResolvedValueOnce({code: 'quota_exceeded', error: 'limit'})
             .mockResolvedValueOnce('{"kind":"dao-home-project"}');
         app.shadowRoot!.querySelector<HTMLButtonElement>(
             '[data-test="export-home"]')!.click();
         await vi.waitFor(() => expect(app.shadowRoot!.textContent)
             .toContain('daoHomeExportCurrent'));
         expect(download).not.toHaveBeenCalled();
         expect(bridge.exportHome).toHaveBeenCalledExactlyOnceWith(false);
         app.shadowRoot!.querySelector<HTMLButtonElement>(
             '[data-test="confirm-project-action"]')!.click();
         await vi.waitFor(() => expect(download).toHaveBeenCalledOnce());
         expect(bridge.exportHome).toHaveBeenLastCalledWith(true);
         expect(create).toHaveBeenCalledOnce();
       } finally {
         vi.unstubAllGlobals();
         download.mockRestore();
       }
     });

  it('disconnects just the selected grant on the displayed revision',
     async () => {
       bridge.getHomeSnapshot.mockResolvedValue({
         hasProject: true, revision: 'v1', entry: 'index.html',
         connectors: [
           {id: 'a', granted: true, origins: ['https://a.test']},
           {id: 'b', granted: true, origins: ['https://b.test']},
           {id: 'c', granted: false, origins: ['https://c.test']},
         ],
       });
       bridge.revokeHomeConnector.mockResolvedValue({code: 'failed', error: 'private'});
       const app = await createApp();
       app.shadowRoot!.querySelector<HTMLButtonElement>(
           '[data-test="authorized-sites"]')!.click();
       await app.updateComplete;
       const rows = app.shadowRoot!.querySelectorAll<HTMLElement>('.authorized-site');
       expect(rows).toHaveLength(2);
       expect(rows[1]!.textContent).toContain('https://b.test');
       rows[1]!.querySelector('button')!.click();
       expect(bridge.revokeHomeConnector).toHaveBeenCalledExactlyOnceWith('v1', 'b');
       await vi.waitFor(() => expect(app.shadowRoot!.textContent)
           .toContain('daoHomeDisconnectFailed'));
     });

  it('shows a localized error when an import is rejected', async () => {
    bridge.getHomeSnapshot.mockResolvedValue({
      hasProject: true,
      revision: 'revision-1',
      entry: 'index.html',
      connectors: [],
    });
    bridge.importHome.mockResolvedValue({
      code: 'runtime_error',
      error: 'Untrusted native error text',
    });
    const app = await createApp();
    await selectBackup(app, '{}');
    const confirm = await vi.waitFor(() => {
      const button = app.shadowRoot!.querySelector<HTMLButtonElement>(
          '[data-test="confirm-project-action"]');
      expect(button).not.toBeNull();
      return button!;
    });
    confirm.click();

    const error = await vi.waitFor(() => {
      const alert = app.shadowRoot!.querySelector<HTMLElement>(
          '[data-test="import-error"]');
      expect(alert).not.toBeNull();
      return alert!;
    });
    expect(error.getAttribute('role')).toBe('alert');
    expect(error.textContent).toContain('daoHomeImportFailed');
    expect(error.textContent).not.toContain('Untrusted native error text');
  });

  it('keeps trusted recovery controls available after a frame failure',
     async () => {
       bridge.getHomeSnapshot.mockResolvedValue({
         hasProject: true,
         revision: 'revision-1',
         entry: 'index.html',
         connectors: [],
       });
       const app = await createApp();
       const frame = app.shadowRoot!.querySelector<HTMLIFrameElement>(
           '[data-test="project-frame"]')!;

       frame.dispatchEvent(new Event('error'));
       await app.updateComplete;

       expect(app.shadowRoot!.querySelector('[data-test="runtime-error"]'))
           .not.toBeNull();
       expect(app.shadowRoot!.querySelector('[data-test="project-menu"]'))
           .not.toBeNull();
       expect(app.shadowRoot!.querySelector('[data-test="retry"]'))
           .not.toBeNull();
       app.shadowRoot!
           .querySelector<HTMLButtonElement>('[data-test="ask-dao-to-fix"]')!
           .click();
       expect(bridge.openHomeAgent).toHaveBeenCalledWith('repair');
     });

  it('requires destructive confirmation before resetting Home', async () => {
    const published = {
      hasProject: true,
      revision: 'revision-1',
      entry: 'index.html',
      connectors: [],
    };
    const empty = {
      hasProject: false,
      revision: '',
      entry: '',
      connectors: [],
    };
    bridge.getHomeSnapshot
        .mockResolvedValueOnce(published)
        .mockResolvedValue(empty);
    const app = await createApp();

    app.shadowRoot!
        .querySelector<HTMLButtonElement>('[data-test="reset-home"]')!
        .click();
    await app.updateComplete;
    expect(app.shadowRoot!.querySelector('[data-test="project-confirmation"]')!
               .textContent)
        .toContain('daoHomeConfirmResetDescription');
    expect(bridge.resetHome).not.toHaveBeenCalled();

    app.shadowRoot!
        .querySelector<HTMLButtonElement>(
            '[data-test="cancel-project-action"]')!
        .click();
    await app.updateComplete;
    expect(app.shadowRoot!.querySelector('[data-test="project-confirmation"]'))
        .toBeNull();

    app.shadowRoot!
        .querySelector<HTMLButtonElement>('[data-test="reset-home"]')!
        .click();
    await app.updateComplete;
    app.shadowRoot!
        .querySelector<HTMLButtonElement>('[data-test="confirm-reset"]')!
        .click();

    await vi.waitFor(() => {
      expect(bridge.resetHome).toHaveBeenCalledWith('revision-1');
      expect(app.shadowRoot!.querySelector('[data-empty-action="create"]'))
          .not.toBeNull();
    });
  });

  it('keeps the published Home visible when reset fails', async () => {
    bridge.getHomeSnapshot.mockResolvedValue({
      hasProject: true,
      revision: 'revision-1',
      entry: 'index.html',
      connectors: [],
    });
    bridge.resetHome.mockResolvedValue({
      error: 'Untrusted native error text',
      code: 'reset_failed',
    });
    const app = await createApp();

    app.shadowRoot!
        .querySelector<HTMLButtonElement>('[data-test="reset-home"]')!
        .click();
    await app.updateComplete;
    app.shadowRoot!
        .querySelector<HTMLButtonElement>('[data-test="confirm-reset"]')!
        .click();

    const alert = await vi.waitFor(() => {
      const value = app.shadowRoot!.querySelector<HTMLElement>(
          '[data-test="reset-error"]');
      expect(value).not.toBeNull();
      return value!;
    });
    expect(alert.textContent).toContain('daoHomeResetFailed');
    expect(alert.textContent).not.toContain('Untrusted native error text');
    expect(app.shadowRoot!.querySelector('[data-test="project-frame"]'))
        .not.toBeNull();
  });

  it('shows and resolves source permission only in the trusted host',
     async () => {
       bridge.getHomeSnapshot.mockResolvedValue({
         hasProject: true,
         revision: 'revision-1',
         entry: 'index.html',
         connectors: [],
       });
       bridge.getHomePermission.mockResolvedValue({
         kind: 'single',
         id: 'permission-1',
         draftId: 'draft-1',
         baseRevision: 'revision-1',
         connectorId: 'feed',
         origins: ['https://example.test'],
         paths: ['/feed'],
         capabilities: ['read_dom', 'scroll'],
         mode: 'read',
         requestedLimits: {
           maxResultBytes: 1024 * 1024,
           maxItemsPerConnector: 100,
         },
       });
       const app = await createApp();
       const dialog = app.shadowRoot!.querySelector<HTMLElement>(
           '[data-test="permission-dialog"]')!;

       expect(dialog.textContent).toContain('example.test');
       expect(dialog.textContent).toContain('/feed');
       expect(dialog.textContent).toContain('daoHomeResultBytesLimit:1,048,576');
       expect(dialog.textContent).toContain('daoHomeItemLimit:100');
       dialog.querySelector<HTMLButtonElement>('[data-test="approve"]')!.click();
       await vi.waitFor(() => {
         expect(bridge.approveHomePermission).toHaveBeenCalledWith('permission-1');
       });
     });

  it('shows the exact resource budget expansion before approval', async () => {
    bridge.getHomeSnapshot.mockResolvedValue({
      hasProject: true,
      revision: 'revision-1',
      entry: 'index.html',
      connectors: [],
    });
    bridge.getHomePermission.mockResolvedValue({
      kind: 'single',
      id: 'permission-1',
      draftId: 'draft-1',
      baseRevision: 'revision-1',
      connectorId: 'feed',
      origins: ['https://example.test'],
      paths: ['/feed'],
      capabilities: ['read_dom'],
      mode: 'read',
      previousLimits: {
        maxResultBytes: 65536,
        maxItemsPerConnector: 25,
      },
      requestedLimits: {
        maxResultBytes: 5242880,
        maxItemsPerConnector: 250,
      },
    });

    const app = await createApp();
    const dialog = app.shadowRoot!.querySelector<HTMLElement>(
        '[data-test="permission-dialog"]')!;

    expect(dialog.textContent)
        .toContain('daoHomeResultBytesIncrease:65,536:5,242,880');
    expect(dialog.textContent)
        .toContain('daoHomeItemLimitIncrease:25:250');
  });

  it.each(['batch', 'external-batch'])('shows the exact %s scopes and approves only selected sources',
     async kind => {
       bridge.getHomeSnapshot.mockResolvedValue({
         hasProject: true,
         revision: 'revision-1',
         entry: 'index.html',
         connectors: [],
       });
       bridge.getHomePermission.mockResolvedValue({
         kind,
         id: 'batch-1',
         draftId: 'draft-1',
         baseRevision: 'revision-1',
         items: [
           {
             connectorId: 'github',
             label: 'GitHub',
             origins: ['https://github.com'],
             paths: ['/notifications'],
             capabilities: ['read_dom', 'scroll'],
             mode: 'read',
             requestedLimits: {
               maxResultBytes: 1048576,
               maxItemsPerConnector: 100,
             },
             authenticationMayBeRequired: true,
           },
           {
             connectorId: 'bilibili',
             label: 'Bilibili',
             origins: ['https://www.bilibili.com'],
             paths: ['/video', '/v/popular'],
             capabilities: ['read_dom', 'read_style'],
             mode: 'read',
             previousLimits: {
               maxResultBytes: 65536,
               maxItemsPerConnector: 25,
             },
             requestedLimits: {
               maxResultBytes: 5242880,
               maxItemsPerConnector: 250,
             },
             authenticationMayBeRequired: false,
           },
           {
             connectorId: 'forum',
             label: 'Forum',
             origins: ['https://forum.example'],
             paths: ['/latest'],
             capabilities: ['read_dom'],
             mode: 'read',
             requestedLimits: {
               maxResultBytes: 2048,
               maxItemsPerConnector: 10,
             },
             authenticationMayBeRequired: true,
           },
         ],
       });

       const app = await createApp();
       const dialogs = app.shadowRoot!.querySelectorAll(
           '[data-test="permission-dialog"]');
       expect(dialogs).toHaveLength(1);
       const rows = [...dialogs[0]!.querySelectorAll<HTMLElement>(
           '[data-connector-id]')];
       expect(rows.map(row => row.dataset.connectorId)).toEqual([
         'github', 'bilibili', 'forum',
       ]);
       for (const row of rows) {
         expect(row.querySelector<HTMLInputElement>('input[type="checkbox"]')!
                    .checked)
             .toBe(true);
         expect(row.textContent).toContain('daoHomeActiveOnly');
         expect(row.textContent).toContain('daoHomeNotAllowed');
       }
       expect(rows[0]!.textContent).toContain('GitHub');
       expect(rows[0]!.textContent).toContain('https://github.com');
       expect(rows[0]!.textContent).toContain('/notifications');
       expect(rows[0]!.textContent).toContain(
           'daoHomeCapabilityReadContent');
       expect(rows[0]!.textContent).toContain('daoHomeCapabilityScroll');
       expect(rows[0]!.textContent).toContain(
           'daoHomeAuthenticationMayBeRequired');
       expect(rows[0]!.textContent).toContain(
           'daoHomeResultBytesLimit:1,048,576');
       expect(rows[0]!.textContent).toContain('daoHomeItemLimit:100');
       expect(rows[1]!.textContent).toContain('Bilibili');
       expect(rows[1]!.textContent).toContain('https://www.bilibili.com');
       expect(rows[1]!.textContent).toContain('/video');
       expect(rows[1]!.textContent).toContain('/v/popular');
       expect(rows[1]!.textContent).toContain('daoHomeCapabilityReadStyle');
       expect(rows[1]!.textContent).not.toContain(
           'daoHomeAuthenticationMayBeRequired');
       expect(rows[1]!.textContent).toContain(
           'daoHomeResultBytesIncrease:65,536:5,242,880');
       expect(rows[1]!.textContent).toContain(
           'daoHomeItemLimitIncrease:25:250');
       expect(rows[2]!.textContent).toContain('Forum');
       expect(rows[2]!.textContent).toContain('https://forum.example');
       expect(rows[2]!.textContent).toContain('/latest');
       expect(rows[2]!.textContent).toContain(
           'daoHomeResultBytesLimit:2,048');
       expect(rows[2]!.textContent).toContain('daoHomeItemLimit:10');

       rows[1]!
           .querySelector<HTMLInputElement>('input[type="checkbox"]')!
           .click();
       await app.updateComplete;
       dialogs[0]!.querySelector<HTMLButtonElement>(
           '[data-test="confirm-bootstrap-permission"]')!.click();

       await vi.waitFor(() => {
         const approve = kind === 'batch' ? bridge.resolveHomeBootstrapPermission :
                                            bridge.approveHomePermission;
         expect(approve).toHaveBeenCalledExactlyOnceWith(
             'batch-1', ['github', 'forum']);
         expect(app.shadowRoot!.querySelector(
             '[data-test="permission-dialog"]')).toBeNull();
       });
     });

  it('rejects the batch with an empty selection and removes the dialog',
     async () => {
       bridge.getHomeSnapshot.mockResolvedValue({
         hasProject: false,
         revision: '',
         entry: '',
         connectors: [],
       });
       bridge.getHomePermission.mockResolvedValue({
         kind: 'batch',
         id: 'batch-1',
         draftId: 'draft-1',
         baseRevision: '',
         items: [{
           connectorId: 'github',
           label: 'GitHub',
           origins: ['https://github.com'],
           paths: ['/notifications'],
           capabilities: ['read_dom'],
           mode: 'read',
           requestedLimits: {
             maxResultBytes: 1048576,
             maxItemsPerConnector: 100,
           },
           authenticationMayBeRequired: false,
         }],
       });

       const app = await createApp();
       app.shadowRoot!.querySelector<HTMLButtonElement>(
           '[data-test="reject-bootstrap-permission"]')!.click();

       await vi.waitFor(() => {
         expect(bridge.resolveHomeBootstrapPermission).toHaveBeenCalledOnce();
         expect(bridge.resolveHomeBootstrapPermission).toHaveBeenCalledWith(
             'batch-1', []);
         expect(app.shadowRoot!.querySelector(
             '[data-test="permission-dialog"]')).toBeNull();
       });
     });

  it('keeps project source read-only and behind a secondary action',
     async () => {
       bridge.getHomeSnapshot.mockResolvedValue({
         hasProject: true,
         revision: 'revision-1',
         entry: 'index.html',
         connectors: [],
       });
       bridge.getHomeFiles.mockResolvedValue(['index.html', 'src/app.js']);
       bridge.readHomeFile.mockResolvedValue('<main>Home</main>');
       const app = await createApp();

       app.shadowRoot!.querySelector<HTMLButtonElement>(
           '[data-test="view-source"]')!.click();
       await vi.waitFor(() => {
         expect(bridge.getHomeFiles).toHaveBeenCalledWith('revision-1');
         expect(app.shadowRoot!.querySelector(
             '[data-source-path="index.html"]')).not.toBeNull();
       });
       await app.readSource_('index.html');
       await vi.waitFor(() => {
         expect(bridge.readHomeFile).toHaveBeenCalledWith(
             'revision-1', 'index.html');
       });
       expect(app.shadowRoot!.querySelector('pre')!.textContent)
           .toContain('<main>Home</main>');
       expect(app.shadowRoot!.querySelector('textarea')).toBeNull();
     });

  it('runs an explicit Agent sample through the active trusted host',
     async () => {
       bridge.getHomeSnapshot.mockResolvedValue({
         hasProject: true,
         revision: 'revision-1',
         entry: 'index.html',
         connectors: [],
       });
       bridge.startHomeConnector.mockResolvedValue({
         error: 'Sign in required',
         code: 'auth_required',
       });
       await createApp();
       const registration = bridge.addListener.mock.calls.find(
           ([eventName]) =>
               eventName === 'dao-home-agent-connector-request');
       expect(registration).toBeDefined();

       registration![1]({
         requestId: 'request-1',
         connectorId: 'feed',
         input: {page: 1},
       });

       await vi.waitFor(() => {
         expect(bridge.completeHomeAgentConnector).toHaveBeenCalledWith(
             'request-1', {
               ok: false,
               code: 'auth_required',
             });
       });
     });

  it('runs an approved Agent draft sample without publishing first',
     async () => {
       bridge.getHomeSnapshot.mockResolvedValue({
         hasProject: true,
         revision: 'revision-1',
         entry: 'index.html',
         connectors: [],
       });
       bridge.startHomeDraftConnector.mockResolvedValue({
         error: 'Sign in required',
         code: 'auth_required',
       });
       await createApp();
       const registration = bridge.addListener.mock.calls.find(
           ([eventName]) =>
               eventName === 'dao-home-agent-connector-request');

       registration![1]({
         requestId: 'request-1',
         draftId: 'draft-1',
         connectorId: 'feed',
         input: {page: 1},
       });

       await vi.waitFor(() => {
         expect(bridge.startHomeDraftConnector).toHaveBeenCalledWith(
             'draft-1', 'feed', {page: 1}, true);
       });
     });

  it('runs the first connector draft before a project exists', async () => {
    bridge.startHomeDraftConnector.mockResolvedValue({
      error: 'Sign in required',
      code: 'auth_required',
    });
    await createApp();
    const registration = bridge.addListener.mock.calls.find(
        ([eventName]) =>
            eventName === 'dao-home-agent-connector-request');

    registration![1]({
      requestId: 'request-1',
      draftId: 'draft-1',
      connectorId: 'feed',
      input: {page: 1},
    });

    await vi.waitFor(() => {
      expect(bridge.startHomeDraftConnector).toHaveBeenCalledWith(
          'draft-1', 'feed', {page: 1}, true);
    });
  });

  it('does not package a generated-realm preview verdict script', () => {
    const build = readFileSync(
        'src/dao/browser/ui/webui/resources/home/BUILD.gn', 'utf8');

    expect(build).not.toContain('preview_bootstrap');
  });

  it('reviews only the requested screenshot and never shares it automatically', async () => {
    const app = await createApp();
    const listener = (name: string) =>
        bridge.addListener.mock.calls.find(([event]) => event === name)?.[1];
    // jsdom has no dialog top layer.
    Object.defineProperty(HTMLDialogElement.prototype, 'showModal', {
      configurable: true, value(this: HTMLDialogElement) { this.open = true; },
    });
    const requestId = 'shot-1';
    listener('dao-home-agent-preview-request')({
      requestId, entry: 'index.html', inspect: true, captureForReview: true,
      draftId: '11111111-1111-4111-8111-111111111111',
    });
    await app.updateComplete;
    expect(app.shadowRoot!.querySelector('.preview-sandbox.capture')).not.toBeNull();
    const ready = listener('dao-home-screenshot-ready');
    ready('replaced', 'AAAA');
    await app.updateComplete;
    expect(app.shadowRoot!.querySelector('dialog')).toBeNull();
    ready(requestId, 'BBBB');
    await app.updateComplete;
    const review = app.shadowRoot!.querySelector('dialog')!;
    Reflect.deleteProperty(HTMLDialogElement.prototype, 'showModal');
    expect(review.open).toBe(true);
    expect(review.querySelector('img')!.getAttribute('src')).toBe('data:image/png;base64,BBBB');
    expect(review.querySelector<HTMLButtonElement>('[data-test=share-image]')!.disabled).toBe(true);
    expect(bridge.resolveHomeScreenshot).not.toHaveBeenCalled();
    review.querySelector<HTMLButtonElement>('[data-test=decline-image]')!.click();
    expect(bridge.resolveHomeScreenshot).toHaveBeenCalledExactlyOnceWith(requestId, false);
    listener('dao-home-agent-preview-ended')(requestId);
    await app.updateComplete;
    expect(app.shadowRoot!.querySelector('dialog')).toBeNull();
  });

  it('keeps the trusted preview frame until native validation completes',
     async () => {
       const app = await createApp();
       const registration = bridge.addListener.mock.calls.find(
           ([eventName]) => eventName === 'dao-home-agent-preview-request');
       const completion = bridge.addListener.mock.calls.find(
           ([eventName]) => eventName === 'dao-home-agent-preview-ended');
       expect(registration).toBeDefined();
       expect(completion).toBeDefined();

       registration![1]({
         requestId: 'preview-1',
         draftId: '11111111-1111-4111-8111-111111111111',
         entry: 'index.html',
       });

       const frame = await vi.waitFor(() => {
         const value = app.shadowRoot!.querySelector<HTMLIFrameElement>(
             '[data-test="preview-frame"]');
         expect(value).not.toBeNull();
         return value!;
       });
       expect(frame.src).toBe(
           'chrome-untrusted://dao-home-app/preview/11111111-1111-4111-8111-111111111111/index.html');
       expect(frame.getAttribute('sandbox')).toBe('allow-scripts allow-forms');

       window.dispatchEvent(new MessageEvent('message', {
         source: frame.contentWindow,
         origin: 'null',
         data: {
           daoHome: 1,
           requestId: 'runtime-1',
           revision: '11111111-1111-4111-8111-111111111111',
           method: 'runtime.previewReady',
           params: {},
         },
       }));

       await Promise.resolve();
       expect(bridge.notifyHomeAgentPreviewLoaded).not.toHaveBeenCalled();
       expect(app.shadowRoot!.querySelector('[data-test="preview-frame"]'))
           .toBe(frame);

       frame.dispatchEvent(new Event('load'));
       await vi.waitFor(() => {
         expect(bridge.notifyHomeAgentPreviewLoaded).toHaveBeenCalledWith(
             'preview-1');
         expect(app.shadowRoot!.querySelector('[data-test="preview-frame"]'))
             .toBe(frame);
       });

       completion![1]('another-preview');
       await app.updateComplete;
       expect(app.shadowRoot!.querySelector('[data-test="preview-frame"]'))
           .toBe(frame);

       completion![1]('preview-1');
       await vi.waitFor(() => {
         expect(app.shadowRoot!.querySelector('[data-test="preview-frame"]'))
             .toBeNull();
       });
     });

  it('waits for ordinary preview reads without routing published reads to the draft',
     async () => {
       bridge.getHomeSnapshot.mockResolvedValue({
         hasProject: true, revision: 'published', entry: 'index.html', connectors: [],
       });
       const app = await createApp();
       const request = bridge.addListener.mock.calls.find(
           ([name]) => name === 'dao-home-agent-preview-request')!;
       const draft = '11111111-1111-4111-8111-111111111111';
       request[1]({requestId: 'inspection', draftId: draft,
         entry: 'index.html', inspect: true});
       await app.updateComplete;
       const preview = app.shadowRoot!.querySelector<HTMLIFrameElement>(
           '[data-test="preview-frame"]')!;
       const published = app.shadowRoot!.querySelector<HTMLIFrameElement>(
           '[data-test="project-frame"]')!;
       expect(preview.classList.contains('inspected')).toBe(true);
       const read = Promise.withResolvers<unknown[]>();
       const media = Promise.withResolvers<unknown>();
       bridge.resolveHomeMedia.mockReturnValueOnce(media.promise);
       const collectDraft = vi.fn().mockReturnValueOnce(read.promise)
           .mockRejectedValueOnce(new Error('Rejected source'));
       const collect = vi.fn().mockResolvedValue([]);
       (app as unknown as {connectorHost_: unknown}).connectorHost_ = {
         handleMessage: vi.fn().mockResolvedValue(false), collect, collectDraft,
         disconnect: vi.fn(),
       };
       const reply = vi.fn();
       Object.defineProperty(preview, 'contentWindow', {value: {postMessage: reply}});
       Object.defineProperty(published, 'contentWindow', {value: {postMessage: vi.fn()}});
       const send = (frame: HTMLIFrameElement, revision: string, method: string,
                     params: object, requestId = 'read') =>
           window.dispatchEvent(new MessageEvent('message', {
             source: frame.contentWindow, origin: 'null',
             data: {daoHome: 1, requestId, revision, method, params},
           }));
       send(preview, draft, 'sources.collect', {connectorId: 'news'});
       send(preview, draft, 'sources.collect', {connectorId: 'blocked'}, 'rejected');
       const handle = 'dao-media:12345678-1234-4321-8123-123456789abc';
       send(preview, draft, 'media.resolve', {handle}, 'media');
       send(preview, draft, 'selection.set', {nodeId: 'hidden'});
       send(preview, draft, 'navigation.openAction',
            {actionId: 'link', url: 'https://example.test/'});
       send(published, draft, 'sources.collect', {connectorId: 'wrong-context'});
       send(preview, 'published', 'sources.collect', {connectorId: 'wrong-context'});
       send(published, 'published', 'sources.collect', {connectorId: 'live'});
       await vi.waitFor(() => expect(collectDraft).toHaveBeenCalledTimes(2));
       expect(collectDraft).toHaveBeenCalledWith(
           draft, 'news', {}, false, expect.any(Function));
       expect(collect).toHaveBeenCalledExactlyOnceWith(
           'live', {}, false, expect.any(Function));
       expect(bridge.resolveHomeMedia).toHaveBeenCalledWith(handle, draft, false);
       expect(bridge.openHomeNavigation).not.toHaveBeenCalled();
       expect(bridge.setHomeSelection).not.toHaveBeenCalled();
       preview.dispatchEvent(new Event('load'));
       read.resolve([{title: 'Private card'}]);
       await vi.waitFor(() => expect(reply).toHaveBeenCalledWith(
           expect.objectContaining({result: [{title: 'Private card'}]}), '*'));
       expect(bridge.notifyHomeAgentPreviewLoaded).not.toHaveBeenCalled();
       media.resolve({mime: 'image/png', base64: 'AAAA'});
       await vi.waitFor(() => expect(bridge.notifyHomeAgentPreviewLoaded)
           .toHaveBeenCalledExactlyOnceWith(
               'inspection', true, {succeeded: 1, failed: 1}));
       send(preview, draft, 'runtime.report', {kind: 'error'});
       await vi.waitFor(() => expect(bridge.recordHomeRuntimeError)
           .toHaveBeenCalledWith(draft, 'error'));
       expect(app.shadowRoot!.querySelector('[data-test="runtime-error"]')).toBeNull();
     });

  it('offers the active external editor and Stop before the first preview',
     async () => {
       bridge.getHomeExternalEditor.mockResolvedValue({client: 'Local editor'});
       const app = await createApp();
       const stop = app.shadowRoot!.querySelector<HTMLButtonElement>(
           '.empty .actions [data-test="stop-external-editor"]');
       expect(stop).not.toBeNull();
       expect(stop!.textContent).toContain('Local editor');
       expect(stop!.textContent).toContain('daoHomeExternalStop');
       expect(app.shadowRoot!.querySelector('[data-test="external-preview-status"]'))
           .toBeNull();
       stop!.click();
       expect(bridge.stopHomeExternalEditor).toHaveBeenCalledOnce();
       expect(bridge.stopHomeExternalSession).not.toHaveBeenCalled();
       expect(bridge.notifyHomeExternalSessionReady).not.toHaveBeenCalled();
     });

  it('updates ordinary Home editor controls without refreshing project state or readiness',
     async () => {
       bridge.getHomeSnapshot.mockResolvedValue({
         hasProject: true, revision: 'published', entry: 'index.html', connectors: [],
       });
       const app = await createApp();
       const snapshot = app.snapshot_;
       const host = (app as unknown as {connectorHost_: unknown}).connectorHost_;
       const changed = bridge.addListener.mock.calls.find(
           ([name]) => name === 'dao-home-external-editor-changed');
       expect(changed).toBeDefined();
       bridge.getHomeExternalEditor.mockResolvedValue({client: 'Local editor'});
       changed![1]();
       const stop = await vi.waitFor(() => {
         const button = app.shadowRoot!.querySelector<HTMLButtonElement>(
             '[data-test="project-menu"] [data-test="stop-external-editor"]');
         expect(button?.textContent).toContain('Local editor');
         return button!;
       });
       stop.click();
       expect(bridge.stopHomeExternalEditor).toHaveBeenCalledOnce();
       bridge.getHomeExternalEditor.mockResolvedValue(null);
       changed![1]();
       await vi.waitFor(() => expect(app.shadowRoot!.querySelector(
           '[data-test="stop-external-editor"]')).toBeNull());
       expect(app.snapshot_).toBe(snapshot);
       expect((app as unknown as {connectorHost_: unknown}).connectorHost_).toBe(host);
       expect(app.loading_).toBe(false);
       expect(bridge.getHomeSnapshot).toHaveBeenCalledOnce();
       expect(bridge.getHomeExternalSession).toHaveBeenCalledOnce();
       expect(bridge.cancelHomeSession).not.toHaveBeenCalled();
       expect(bridge.notifyHomeExternalSessionReady).not.toHaveBeenCalled();
     });

  it('does not expose external editor controls through generated runtime messages',
     async () => {
       bridge.getHomeExternalEditor.mockResolvedValue({client: 'Local editor'});
       bridge.getHomeSnapshot.mockResolvedValue({
         hasProject: true, revision: 'published', entry: 'index.html', connectors: [],
       });
       const app = await createApp();
       const frame = app.shadowRoot!.querySelector<HTMLIFrameElement>(
           '[data-test="project-frame"]')!;
       const reply = vi.fn();
       Object.defineProperty(frame, 'contentWindow', {
         value: {postMessage: reply},
       });
       for (const method of ['getHomeExternalEditor', 'stopHomeExternalEditor']) {
         window.dispatchEvent(new MessageEvent('message', {
           source: frame.contentWindow, origin: 'null',
           data: {daoHome: 1, requestId: method, revision: 'published', method, params: {}},
         }));
       }
       await vi.waitFor(() => expect(reply).toHaveBeenCalledTimes(2));
       expect(reply).toHaveBeenCalledWith(expect.objectContaining({
         error: 'Unsupported Dao Home runtime capability.',
       }), '*');
       expect(bridge.getHomeExternalEditor).toHaveBeenCalledOnce();
       expect(bridge.stopHomeExternalEditor).not.toHaveBeenCalled();
       expect(bridge.stopHomeExternalSession).not.toHaveBeenCalled();
     });

  it('renders an external draft instead of the published project and routes its sources',
     async () => {
       bridge.getHomeExternalSession.mockResolvedValue({
         client: 'External editor', generation: 7,
       });
       bridge.getHomeSnapshot.mockResolvedValue({
         hasProject: true, revision: 'published', entry: 'index.html', connectors: [],
       });
       const app = await createApp();
       expect(app.shadowRoot!.querySelector('[data-test="external-preview-status"]'))
           .not.toBeNull();
       expect(app.shadowRoot!.querySelector('[data-test="project-frame"]'))
           .toBeNull();
       const request = bridge.addListener.mock.calls.find(
           ([name]) => name === 'dao-home-agent-preview-request')!;
       const draft = '11111111-1111-4111-8111-111111111111';
       request[1]({requestId: 'external-preview', draftId: draft,
         entry: 'index.html', retained: true});
       const frame = await vi.waitFor(() => {
         const frame = app.shadowRoot!.querySelector<HTMLIFrameElement>(
             '[data-test="preview-frame"]');
         expect(frame).not.toBeNull();
         expect(frame!.classList.contains('retained')).toBe(true);
         return frame!;
       });
       const result = Promise.withResolvers<unknown[]>();
       const collectDraft = vi.fn().mockReturnValue(result.promise);
       const reply = vi.fn();
       Object.defineProperty(frame, 'contentWindow', {value: {postMessage: reply}});
       frame.dispatchEvent(new Event('load'));
       (app as unknown as {connectorHost_: unknown}).connectorHost_ = {
         handleMessage: vi.fn().mockResolvedValue(false), collectDraft,
         disconnect: vi.fn(),
       };
       window.dispatchEvent(new MessageEvent('message', {
         source: frame.contentWindow, origin: 'null',
         data: {daoHome: 1, requestId: 'collect', revision: draft,
           method: 'sources.collect', params: {connectorId: 'news', input: {}}},
       }));
       await vi.waitFor(() => expect(collectDraft).toHaveBeenCalledWith(
           draft, 'news', {}, false, expect.any(Function)));
       expect(bridge.notifyHomeAgentPreviewLoaded).toHaveBeenLastCalledWith('external-preview', false);
       collectDraft.mock.calls[0]![4](['old']);
       expect(reply).toHaveBeenCalledWith(expect.objectContaining({
         requestId: 'collect', result: ['old'], stale: true,
       }), '*');
       expect(bridge.notifyHomeAgentPreviewLoaded).toHaveBeenLastCalledWith('external-preview', false);
       result.resolve([]);
       await vi.waitFor(() => expect(bridge.notifyHomeAgentPreviewLoaded)
           .toHaveBeenLastCalledWith('external-preview'));
       expect(reply).toHaveBeenLastCalledWith(expect.objectContaining({
         requestId: 'collect', result: [],
       }), '*');
       window.dispatchEvent(new MessageEvent('message', {
         source: frame.contentWindow, origin: 'null',
         data: {daoHome: 1, requestId: 'late-error', revision: draft,
           method: 'runtime.report', params: {kind: 'error'}},
       }));
       await vi.waitFor(() => expect(bridge.recordHomeRuntimeError)
           .toHaveBeenCalledWith(draft, 'error'));
       app.shadowRoot!.querySelector<HTMLButtonElement>(
           '[data-test="stop-external-preview"]')!.click();
       expect(bridge.stopHomeExternalSession).toHaveBeenCalledOnce();
     });

  it('renews external readiness after visibility recovery and shows a published result',
     async () => {
       bridge.getHomeExternalSession.mockResolvedValue({
         client: 'External editor', generation: 7,
       });
       const app = await createApp();
       expect(bridge.notifyHomeExternalSessionReady).not.toHaveBeenCalled();
       app.shadowRoot!.querySelector('[data-test="connector-sandbox"]')!
           .dispatchEvent(new Event('load'));
       expect(bridge.notifyHomeExternalSessionReady).toHaveBeenCalledOnce();
       expect(bridge.notifyHomeExternalSessionReady).toHaveBeenLastCalledWith(7);
       Object.defineProperty(document, 'hidden', {configurable: true, value: true});
       bridge.getHomeSessionActive.mockResolvedValue(false);
       document.dispatchEvent(new Event('visibilitychange'));
       await vi.waitFor(() => expect(app.shadowRoot!.querySelector(
           '[data-test="connector-sandbox"]')).toBeNull());
       Object.defineProperty(document, 'hidden', {configurable: true, value: false});
       bridge.getHomeSessionActive.mockResolvedValue(true);
       document.dispatchEvent(new Event('visibilitychange'));
       await vi.waitFor(() => expect(app.shadowRoot!.querySelector(
           '[data-test="connector-sandbox"]')).not.toBeNull());
       app.shadowRoot!.querySelector('[data-test="connector-sandbox"]')!
           .dispatchEvent(new Event('load'));
       await vi.waitFor(() => expect(bridge.notifyHomeExternalSessionReady)
           .toHaveBeenCalledTimes(2));
       const oldSandbox = app.shadowRoot!.querySelector(
           '[data-test="connector-sandbox"]')!;
       bridge.getHomeExternalSession.mockResolvedValue({
         client: 'External editor', generation: 8, published: true,
       });
       bridge.getHomeSnapshot.mockResolvedValue({
         hasProject: true, revision: 'committed', entry: 'index.html', connectors: [],
       });
       const changed = bridge.addListener.mock.calls.find(
           ([name]) => name === 'dao-home-external-session-changed')!;
       changed[1]();
       await vi.waitFor(() => {
         const published = app.shadowRoot!.querySelector<HTMLIFrameElement>(
             '[data-test="project-frame"]');
         expect(published?.getAttribute('src')).toContain('/committed/index.html');
         expect(app.shadowRoot!.querySelector('[data-test="preview-frame"]'))
             .toBeNull();
       });
       oldSandbox.dispatchEvent(new Event('load'));
       expect(bridge.notifyHomeExternalSessionReady).toHaveBeenCalledTimes(2);
       app.shadowRoot!.querySelector('[data-test="connector-sandbox"]')!
           .dispatchEvent(new Event('load'));
       expect(bridge.notifyHomeExternalSessionReady).toHaveBeenLastCalledWith(8);
     });

  it('retains an occluded preview until the native owner becomes inactive',
     async () => {
       bridge.getHomeExternalSession.mockResolvedValue({
         client: 'External editor', generation: 7,
       });
       const app = await createApp();
       const request = bridge.addListener.mock.calls.find(
           ([name]) => name === 'dao-home-agent-preview-request')!;
       request[1]({requestId: 'external-preview',
         draftId: '11111111-1111-4111-8111-111111111111',
         entry: 'index.html', retained: true});
       const frame = await vi.waitFor(() => {
         const frame = app.shadowRoot!.querySelector('[data-test="preview-frame"]');
         expect(frame).not.toBeNull();
         return frame!;
       });
       const sandbox = app.shadowRoot!.querySelector('[data-test="connector-sandbox"]')!;
       sandbox.dispatchEvent(new Event('load'));
       bridge.cancelHomeSession.mockClear();
       bridge.getHomeSessionActive.mockClear();
       Object.defineProperty(document, 'hidden', {configurable: true, value: true});
       document.dispatchEvent(new Event('visibilitychange'));
       await vi.waitFor(() => expect(bridge.getHomeSessionActive).toHaveBeenCalled());
       await app.updateComplete;
       expect(app.shadowRoot!.querySelector('[data-test="preview-frame"]')).toBe(frame);
       expect(app.shadowRoot!.querySelector('[data-test="connector-sandbox"]')).toBe(sandbox);
       expect(bridge.cancelHomeSession).not.toHaveBeenCalled();
       expect(bridge.notifyHomeExternalSessionReady).toHaveBeenCalledOnce();

       // OCCLUDED -> HIDDEN does not change document.hidden again.
       bridge.getHomeSessionActive.mockResolvedValue(false);
       const changed = bridge.addListener.mock.calls.find(
           ([name]) => name === 'dao-home-session-active-changed')!;
       changed[1]();
       await vi.waitFor(() => expect(app.shadowRoot!.querySelectorAll('iframe'))
           .toHaveLength(0));
       expect(bridge.cancelHomeSession).toHaveBeenCalledOnce();
     });

  it('loads an initially occluded external session using native activity',
     async () => {
       Object.defineProperty(document, 'hidden', {configurable: true, value: true});
       bridge.getHomeExternalSession.mockResolvedValue({
         client: 'External editor', generation: 7,
       });
       const app = await createApp();
       const sandbox = app.shadowRoot!.querySelector('[data-test="connector-sandbox"]');
       expect(sandbox).not.toBeNull();
       sandbox!.dispatchEvent(new Event('load'));
       expect(bridge.notifyHomeExternalSessionReady).toHaveBeenCalledWith(7);
     });

  it('ignores an older native activity reply after the owner becomes inactive',
     async () => {
       bridge.getHomeExternalSession.mockResolvedValue({
         client: 'External editor', generation: 7,
       });
       const app = await createApp();
       let resolveOldActivity!: (active: boolean) => void;
       bridge.getHomeSessionActive.mockReturnValueOnce(new Promise(resolve => {
         resolveOldActivity = resolve;
       }));
       document.dispatchEvent(new Event('visibilitychange'));
       bridge.getHomeSessionActive.mockResolvedValue(false);
       const changed = bridge.addListener.mock.calls.find(
           ([name]) => name === 'dao-home-session-active-changed')!;
       changed[1]();
       await vi.waitFor(() => expect(app.shadowRoot!.querySelectorAll('iframe'))
           .toHaveLength(0));
       resolveOldActivity(true);
       await Promise.resolve();
       await app.updateComplete;
       expect(app.shadowRoot!.querySelectorAll('iframe')).toHaveLength(0);
       expect(bridge.notifyHomeExternalSessionReady).not.toHaveBeenCalled();
     });

  it('does not let generated runtime errors complete the preview', async () => {
    const app = await createApp();
    const registration = bridge.addListener.mock.calls.find(
        ([eventName]) => eventName === 'dao-home-agent-preview-request');

    registration![1]({
      requestId: 'preview-1',
      draftId: '11111111-1111-4111-8111-111111111111',
      entry: 'index.html',
    });
    const frame = await vi.waitFor(() => {
      const value = app.shadowRoot!.querySelector<HTMLIFrameElement>(
          '[data-test="preview-frame"]');
      expect(value).not.toBeNull();
      return value!;
    });
    window.dispatchEvent(new MessageEvent('message', {
      source: frame.contentWindow,
      origin: 'null',
      data: {
        daoHome: 1,
        requestId: 'runtime-1',
        revision: '11111111-1111-4111-8111-111111111111',
        method: 'runtime.report',
        params: {kind: 'error'},
      },
    }));

    await Promise.resolve();
    expect(bridge.notifyHomeAgentPreviewLoaded).not.toHaveBeenCalled();
    expect(app.shadowRoot!.querySelector('[data-test="preview-frame"]'))
        .toBe(frame);
  });

  it('shows a read-only line diff for an older source version', async () => {
    const {createSourceDiff} = await import('../dao_home_app.js');

    expect(createSourceDiff(
        'const color = "red";\nrender();',
        'const color = "blue";\nrender();')).toBe(
        '--- selected version\n+++ current version\n' +
        '- const color = "red";\n+ const color = "blue";\n  render();');
  });
});
