// Copyright 2026 Dao Browser Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

import {CrLitElement, css, html, nothing} from '//resources/lit/v3_0/lit.rollup.js';
import {loadTimeData} from '//resources/js/load_time_data.js';

import {
  addListener,
  approveHomePermission,
  cancelHomePermission,
  completeHomeAgentConnector,
  exportHome,
  getHomeFiles,
  getHomePermission,
  getHomeSnapshot,
  getHomeVersions,
  importHome,
  notifyHomeAgentPreviewLoaded,
  openHomeAgent,
  readHomeFile,
  recordHomeRuntimeError,
  removeListener,
  resolveHomeBootstrapPermission,
  resolveHomeMedia,
  resetHome,
  revokeHomeConnector,
  rollbackHome,
} from './home_bridge.js';
import type {
  HomePermissionBatchItem,
  HomePermissionRequest,
  HomeResourceLimits,
  HomeSnapshot,
  HomeVersion,
  WebUiListener,
} from './home_bridge.js';
import {
  cancelHomeSession,
  getHomeExternalEditor,
  getHomeExternalSession,
  getHomeSessionActive,
  notifyHomeExternalSessionReady,
  openHomeNavigation,
  resolveHomeScreenshot,
  setHomeSelection,
  stopHomeExternalEditor,
  stopHomeExternalSession,
} from './home_bridge.js';
import {ConnectorHost} from './connector_host.js';

type ProjectAction =
    {kind: 'import'; revision: string; packageJson: string}|
    {kind: 'rollback'; revision: string; version: HomeVersion}|
    {kind: 'reset'|'export'; revision: string};

type ProjectFailure = ProjectAction['kind']|'disconnect';

interface PendingPreview {
  requestId: string;
  draftId: string;
  entry: string;
  loaded: boolean;
  pendingReads: number;
  retained: boolean;
  inspect: boolean;
  captureForReview: boolean;
  reviewImage?: string;
  sourceReads: {succeeded: number; failed: number};
}

export function createSourceDiff(before: string, after: string): string {
  const previous = before.split('\n');
  const current = after.split('\n');
  const lines = ['--- selected version', '+++ current version'];
  const count = Math.max(previous.length, current.length);
  for (let index = 0; index < count; ++index) {
    if (previous[index] === current[index]) {
      lines.push(`  ${previous[index] ?? ''}`);
      continue;
    }
    if (previous[index] !== undefined) lines.push(`- ${previous[index]}`);
    if (current[index] !== undefined) lines.push(`+ ${current[index]}`);
  }
  return lines.join('\n');
}

export class DaoHomeApp extends CrLitElement {
  static get is() {
    return 'dao-home-app';
  }

  static override get properties() {
    return {
      loading_: {type: Boolean},
      runtimeFailed_: {type: Boolean},
      snapshot_: {type: Object},
      versions_: {type: Array},
      permission_: {type: Object},
      selectedConnectorIds_: {type: Object},
      panel_: {type: String},
      files_: {type: Array},
      selectedFile_: {type: String},
      source_: {type: String},
      sourceRevision_: {type: String},
      sourceDiff_: {type: String},
      projectAction_: {type: Object},
      projectFailure_: {type: String},
      pendingPreview_: {type: Object},
      externalEditor_: {type: Object},
      externalSession_: {type: Object},
      sessionActive_: {type: Boolean},
    };
  }

  static override get styles() {
    return css`
      :host {
        --cloud: rgb(231, 238, 245);
        --ink: rgb(31, 44, 56);
        --accent: rgb(70, 120, 190);
        --mist: rgb(247, 250, 252);
        --hairline: rgb(200, 214, 227);
        --surface: rgba(255, 255, 255, .78);
        --secondary: rgba(31, 44, 56, .62);
        background: var(--cloud);
        color: var(--ink);
        display: block;
        height: 100vh;
      }
      * { box-sizing: border-box; }
      button { font: inherit; }
      button:focus-visible, summary:focus-visible {
        outline: 2px solid var(--accent);
        outline-offset: 3px;
      }
      .shell { height: 100%; position: relative; }
      .loading, .empty {
        align-items: center;
        display: flex;
        flex-direction: column;
        height: 100%;
        justify-content: safe center;
        overflow: auto;
        padding: 32px;
        text-align: center;
      }
      .mark {
        background: radial-gradient(circle at 35% 30%, #fff 0 8%,
                    #8fb2df 9% 28%, var(--accent) 29% 64%, #315c91 65%);
        border: 6px solid rgba(255, 255, 255, .64);
        border-radius: 24px;
        box-shadow: 0 18px 50px rgba(47, 83, 126, .22);
        height: 76px;
        margin-bottom: 24px;
        transform: rotate(-6deg);
        width: 76px;
      }
      h1 {
        font-size: clamp(28px, 4vw, 44px);
        letter-spacing: -.045em;
        line-height: 1.04;
        margin: 0;
      }
      .empty p {
        color: var(--secondary);
        line-height: 1.55;
        margin: 14px auto 28px;
        max-width: 480px;
      }
      .empty .history-scope { font-size: 13px; margin: 16px auto 10px; }
      .restore-backup {
        background: transparent;
        border: none;
        color: var(--ink);
        cursor: pointer;
        font-size: 13px;
        padding: 8px 12px;
        text-decoration: underline;
        text-underline-offset: 3px;
      }
      .actions { display: flex; flex-wrap: wrap; gap: 10px; justify-content: center; }
      .action {
        background: var(--surface);
        border: 1px solid var(--hairline);
        border-radius: 12px;
        color: var(--ink);
        cursor: pointer;
        min-height: 44px;
        padding: 0 18px;
        transition: transform 120ms ease, background 120ms ease;
      }
      .action.primary { background: var(--accent); border-color: var(--accent); color: white; }
      .action:hover { background: white; }
      .action.primary:hover { background: rgb(55, 103, 170); }
      .action:active { transform: scale(.98); }
      .external-editor { align-items: center; display: flex; gap: 12px; }
      .external-editor span:first-child {
        max-width: 240px;
        overflow: hidden;
        text-overflow: ellipsis;
        white-space: nowrap;
      }
      .external-editor span:last-child { flex-shrink: 0; }
      .canvas {
        background: var(--mist);
        inset: 0;
        overflow: hidden;
        position: absolute;
      }
      iframe { border: 0; height: 100%; width: 100%; }
      .connector-sandbox { display: none; }
      .preview-sandbox {
        height: 768px;
        left: -10000px;
        pointer-events: none;
        position: fixed;
        top: 0;
        width: 1024px;
      }
      /* Give visible-card observers the same viewport as the published page. */
      .preview-sandbox.inspected {
        height: 100%;
        inset: 0;
        opacity: 0;
        width: 100%;
      }
      .preview-sandbox.capture {
        background: var(--mist);
        opacity: 1;
        z-index: 7;
      }
      .capture-shield {
        cursor: progress;
        inset: 0;
        position: fixed;
        z-index: 8;
      }
      .screenshot-review { color: var(--ink); max-width: 720px; }
      .screenshot-review::backdrop { background: rgba(17, 28, 39, .65); }
      .screenshot-review img {
        border: 1px solid var(--hairline);
        border-radius: 10px;
        display: block;
        margin: 0 auto 16px;
        max-height: 48vh;
        max-width: 100%;
      }
      .preview-sandbox.retained {
        height: calc(100% - 44px);
        inset: 44px 0 0;
        pointer-events: auto;
        position: absolute;
        width: 100%;
      }
      .external-preview-status {
        align-items: center;
        box-sizing: border-box;
        display: flex;
        gap: 12px;
        height: 44px;
        padding: 8px 16px;
      }
      .external-preview-status span:first-child { flex-shrink: 0; font-weight: 600; }
      .external-preview-status span:nth-child(2) {
        min-width: 0;
        overflow: hidden;
        text-overflow: ellipsis;
        white-space: nowrap;
      }
      .external-preview-status button {
        align-items: center;
        border-radius: 999px;
        display: inline-flex;
        flex-shrink: 0;
        font-size: 13px;
        font-weight: 500;
        gap: 6px;
        margin-inline-start: auto;
        min-height: 28px;
        padding: 0 12px;
        white-space: nowrap;
      }
      .external-waiting { padding: 24px; }
      .toolbar {
        align-items: center;
        display: flex;
        gap: 8px;
        position: absolute;
        right: 26px;
        top: 26px;
        z-index: 3;
      }
      details { position: relative; }
      summary {
        background: rgba(247, 250, 252, .9);
        border: 1px solid var(--hairline);
        border-radius: 11px;
        color: var(--ink);
        cursor: pointer;
        font-size: 13px;
        list-style: none;
        padding: 9px 13px;
      }
      summary::-webkit-details-marker { display: none; }
      .menu {
        background: var(--mist);
        border: 1px solid var(--hairline);
        border-radius: 12px;
        box-shadow: 0 18px 48px rgba(31, 44, 56, .18);
        display: grid;
        gap: 4px;
        max-height: calc(100vh - 88px);
        min-width: min(220px, calc(100vw - 40px));
        overflow: auto;
        padding: 8px;
        position: absolute;
        right: 0;
        top: calc(100% + 8px);
      }
      .menu button {
        background: transparent;
        border: 0;
        border-radius: 8px;
        color: var(--ink);
        cursor: pointer;
        padding: 9px 10px;
        text-align: start;
      }
      .menu button:hover { background: rgba(70, 120, 190, .1); }
      .menu button.danger {
        border-top: 1px solid var(--hairline);
        border-radius: 0 0 8px 8px;
        color: rgb(166, 48, 48);
        margin-top: 4px;
        padding-top: 13px;
      }
      .versions { border-top: 1px solid var(--hairline); margin-top: 4px; padding-top: 5px; }
      .version { color: var(--secondary); font-size: 11px; padding: 5px 10px; }
      input[type=file] { display: none; }
      .runtime-error {
        align-items: center;
        backdrop-filter: blur(12px);
        background: rgba(247, 250, 252, .88);
        display: flex;
        flex-direction: column;
        inset: 0;
        justify-content: center;
        position: absolute;
        z-index: 2;
      }
      .project-error {
        align-items: center;
        background: var(--mist);
        border: 1px solid var(--hairline);
        border-radius: 12px;
        box-shadow: 0 12px 30px rgba(31, 44, 56, .16);
        display: flex;
        gap: 12px;
        left: 50%;
        max-width: min(420px, calc(100% - 32px));
        padding: 12px 16px;
        position: absolute;
        top: 64px;
        transform: translateX(-50%);
        z-index: 7;
      }
      .runtime-error h2 { margin: 0 0 8px; }
      .runtime-error p { color: var(--secondary); margin: 0 0 20px; }
      .scrim {
        align-items: center;
        background: rgba(17, 28, 39, .34);
        display: flex;
        inset: 0;
        justify-content: center;
        padding: 24px;
        position: absolute;
        z-index: 6;
      }
      .dialog, .panel {
        background: var(--mist);
        border: 1px solid var(--hairline);
        border-radius: 16px;
        box-shadow: 0 24px 72px rgba(17, 28, 39, .25);
        max-height: min(720px, calc(100vh - 48px));
        overflow: auto;
      }
      .dialog { max-width: 520px; padding: 24px; width: 100%; }
      .dialog h2, .panel h2 { font-size: 20px; margin: 0 0 8px; }
      .dialog p { color: var(--secondary); line-height: 1.5; margin: 0 0 18px; }
      .scope {
        background: var(--surface);
        border: 1px solid var(--hairline);
        border-radius: 12px;
        display: grid;
        gap: 12px;
        margin: 16px 0 20px;
        padding: 14px;
      }
      .scope-row { display: grid; gap: 3px; }
      .scope-label { color: var(--secondary); font-size: 11px; text-transform: uppercase; }
      .source-permission { min-width: 0; overflow-wrap: anywhere; }
      .source-permission.grouped { display: flex; flex-direction: column; }
      .batch-sources {
        display: grid;
        gap: 12px;
        margin: 0 0 20px;
        overflow-y: auto;
      }
      .batch-source {
        background: var(--surface);
        border: 1px solid var(--hairline);
        border-radius: 12px;
        display: grid;
        gap: 12px;
        padding: 14px;
      }
      .batch-source-choice {
        align-items: center;
        cursor: pointer;
        display: flex;
        font-weight: 600;
        gap: 10px;
      }
      .batch-source-choice input { accent-color: var(--accent); }
      .dialog-actions { display: flex; flex-wrap: wrap; gap: 8px; justify-content: flex-end; }
      .authorized-site {
        align-items: center;
        border-top: 1px solid var(--hairline);
        display: flex;
        flex-wrap: wrap;
        gap: 12px;
        justify-content: space-between;
        overflow-wrap: anywhere;
        padding: 12px 0;
      }
      .authorized-site .action { min-height: 36px; }
      .authorized-site small { color: var(--secondary); display: block; }
      .action.danger {
        background: rgb(166, 48, 48);
        border-color: rgb(166, 48, 48);
        color: white;
      }
      .action.danger:hover { background: rgb(142, 38, 38); }
      .panel {
        display: flex;
        flex-direction: column;
        height: min(720px, calc(100vh - 48px));
        max-width: 960px;
        padding: 18px;
        width: 100%;
      }
      .panel-header { align-items: center; display: flex; justify-content: space-between; }
      .icon-button {
        background: transparent;
        border: 0;
        color: var(--ink);
        cursor: pointer;
        font-size: 20px;
        padding: 6px 10px;
      }
      .source-layout {
        border: 1px solid var(--hairline);
        border-radius: 12px;
        display: grid;
        flex: 1;
        grid-template-columns: minmax(170px, 240px) 1fr;
        min-height: 0;
        overflow: hidden;
      }
      .source-controls {
        align-items: center;
        display: flex;
        gap: 8px;
        margin: 0 0 10px;
      }
      .source-controls select {
        background: var(--surface);
        border: 1px solid var(--hairline);
        border-radius: 8px;
        color: var(--ink);
        font: inherit;
        padding: 6px 9px;
      }
      .file-list { border-right: 1px solid var(--hairline); overflow: auto; padding: 8px; }
      .file-list button {
        background: transparent;
        border: 0;
        border-radius: 7px;
        color: var(--ink);
        cursor: pointer;
        display: block;
        font: 12px ui-monospace, monospace;
        overflow: hidden;
        padding: 7px 8px;
        text-align: start;
        text-overflow: ellipsis;
        width: 100%;
      }
      .file-list button:hover, .file-list button[selected] { background: rgba(70, 120, 190, .1); }
      pre {
        font: 12px/1.55 ui-monospace, SFMono-Regular, Menlo, monospace;
        margin: 0;
        overflow: auto;
        padding: 18px;
        tab-size: 2;
        white-space: pre-wrap;
      }
      .version-list { display: grid; gap: 8px; overflow: auto; padding-top: 10px; }
      .version-card {
        background: var(--surface);
        border: 1px solid var(--hairline);
        border-radius: 10px;
        color: var(--ink);
        cursor: pointer;
        padding: 12px;
        text-align: start;
      }
      .version-meta { color: var(--secondary); font-size: 11px; margin-top: 5px; }
      @media (prefers-color-scheme: dark) {
        :host {
          --cloud: rgb(54, 59, 64);
          --ink: rgba(255, 255, 255, .92);
          --mist: rgb(45, 50, 55);
          --hairline: rgba(255, 255, 255, .14);
          --surface: rgba(255, 255, 255, .08);
          --secondary: rgba(255, 255, 255, .62);
        }
        summary { background: rgba(45, 50, 55, .9); }
        .action:hover { background: rgba(255, 255, 255, .13); }
        .menu button.danger { color: rgb(255, 166, 166); }
        .action.danger, .action.danger:hover {
          background: rgb(176, 58, 58);
          color: white;
        }
        .runtime-error { background: rgba(45, 50, 55, .9); }
      }
      @media (prefers-reduced-motion: reduce) {
        .action { transition: none; }
      }
    `;
  }

  declare protected loading_: boolean;
  declare protected runtimeFailed_: boolean;
  declare protected snapshot_: HomeSnapshot|null;
  declare protected versions_: HomeVersion[];
  declare protected permission_: HomePermissionRequest|null;
  declare protected selectedConnectorIds_: Set<string>;
  declare protected panel_: 'source'|'versions'|'sites'|null;
  declare protected files_: string[];
  declare protected selectedFile_: string;
  declare protected source_: string;
  declare protected sourceRevision_: string;
  declare protected sourceDiff_: string;
  declare protected projectAction_: ProjectAction|null;
  declare protected projectFailure_: ProjectFailure|null;
  declare protected pendingPreview_: PendingPreview|null;
  declare protected externalEditor_: {client: string}|null;
  declare protected externalSession_: {
    client: string; generation: number; published?: boolean;
  }|null;
  declare protected sessionActive_: boolean;
  private connectorHost_: ConnectorHost|null = null;
  private readonly displayedSources_ = new WeakMap<HTMLIFrameElement, Set<string>>();
  private sourceInvalidatedListener_: WebUiListener|null = null;
  private projectChangedListener_: WebUiListener|null = null;
  private permissionChangedListener_: WebUiListener|null = null;
  private agentConnectorListener_: WebUiListener|null = null;
  private agentPreviewListener_: WebUiListener|null = null;
  private screenshotListener_: WebUiListener|null = null;
  private agentPreviewEndedListener_: WebUiListener|null = null;
  private externalSessionListener_: WebUiListener|null = null;
  private externalEditorListener_: WebUiListener|null = null;
  private sessionActiveListener_: WebUiListener|null = null;
  private activityGeneration_ = 0;
  private editorGeneration_ = 0;
  private refreshGeneration_ = 0;
  private loadedConnectorFrame_: EventTarget|null = null;
  private readonly onRuntimeMessage_ = (event: MessageEvent) => {
    void this.handleRuntimeMessage_(event);
  };
  private readonly onVisibilityChanged_ = () => {
    void this.refreshSessionActive_();
  };

  private async refreshSessionActive_(): Promise<void> {
    const generation = ++this.activityGeneration_;
    const active = await getHomeSessionActive();
    if (generation !== this.activityGeneration_ || !this.isConnected) return;
    if (active === this.sessionActive_) {
      return;
    }
    if (!active) {
      this.pendingPreview_ = null;
      this.connectorHost_?.disconnect();
      this.connectorHost_ = null;
      cancelHomeSession();
    }
    this.sessionActive_ = active;
    if (active && this.externalSession_) {
      void this.updateComplete.then(() => {
        if (this.sessionActive_ && this.externalSession_ &&
            this.isConnectorSandboxLoaded_())
          notifyHomeExternalSessionReady(this.externalSession_.generation);
      });
    }
  }

  constructor() {
    super();
    this.loading_ = true;
    this.runtimeFailed_ = false;
    this.snapshot_ = null;
    this.versions_ = [];
    this.permission_ = null;
    this.selectedConnectorIds_ = new Set();
    this.panel_ = null;
    this.files_ = [];
    this.selectedFile_ = '';
    this.source_ = '';
    this.sourceRevision_ = '';
    this.sourceDiff_ = '';
    this.projectAction_ = null;
    this.projectFailure_ = null;
    this.pendingPreview_ = null;
    this.externalEditor_ = null;
    this.externalSession_ = null;
    this.sessionActive_ = false;
  }

  override connectedCallback(): void {
    super.connectedCallback();
    window.addEventListener('message', this.onRuntimeMessage_);
    document.addEventListener(
        'visibilitychange', this.onVisibilityChanged_);
    this.projectChangedListener_ = addListener(
        'dao-home-project-changed', () => {
          this.pendingPreview_ = null;
          void this.refresh_();
        });
    this.sourceInvalidatedListener_ = addListener('dao-home-source-invalidated', (scope, id) => {
      if (typeof scope !== 'string' || typeof id !== 'string') return;
      const preview = scope === this.pendingPreview_?.draftId;
      if (!preview && scope !== this.snapshot_?.revision) return;
      const frame = this.shadowRoot?.querySelector<HTMLIFrameElement>(
          preview ? '[data-test="preview-frame"]' : '[data-test="project-frame"]');
      if (frame && this.displayedSources_.get(frame)?.has(id)) {
        this.displayedSources_.delete(frame);
        // Replace the generated document from its trusted parent.
        frame.src = frame.src;
      }
    });
    this.permissionChangedListener_ = addListener(
        'dao-home-permission-changed', request => {
          this.setPermission_(request as HomePermissionRequest|null);
        });
    this.agentConnectorListener_ = addListener(
        'dao-home-agent-connector-request', request => {
          void this.handleAgentConnectorRequest_(request);
        });
    this.agentPreviewListener_ = addListener(
        'dao-home-agent-preview-request', request => {
          this.handleAgentPreviewRequest_(request);
        });
    this.screenshotListener_ = addListener(
        'dao-home-screenshot-ready', (requestId, png) => {
          const preview = this.pendingPreview_;
          if (!this.sessionActive_ || !preview?.captureForReview ||
              preview.requestId !== requestId || preview.reviewImage ||
              typeof png !== 'string' || !png) return;
          preview.reviewImage = png;
          this.requestUpdate();
          void this.updateComplete.then(() => {
            if (preview !== this.pendingPreview_) return;
            this.shadowRoot?.querySelector<HTMLDialogElement>(
                '.screenshot-review')?.showModal();
          });
        });
    this.agentPreviewEndedListener_ = addListener(
        'dao-home-agent-preview-ended', requestId => {
          if (typeof requestId === 'string' &&
              requestId === this.pendingPreview_?.requestId) {
            this.pendingPreview_ = null;
          }
        });
    this.externalSessionListener_ = addListener(
        'dao-home-external-session-changed', () => void this.refresh_());
    this.externalEditorListener_ = addListener(
        'dao-home-external-editor-changed',
        () => void this.refreshExternalEditor_());
    this.sessionActiveListener_ = addListener(
        'dao-home-session-active-changed', this.onVisibilityChanged_);
    void this.refreshExternalEditor_();
    void this.refresh_();
  }

  override disconnectedCallback(): void {
    window.removeEventListener('message', this.onRuntimeMessage_);
    document.removeEventListener(
        'visibilitychange', this.onVisibilityChanged_);
    this.pendingPreview_ = null;
    this.connectorHost_?.disconnect();
    this.connectorHost_ = null;
    if (this.projectChangedListener_)
      removeListener(this.projectChangedListener_);
    if (this.sourceInvalidatedListener_)
      removeListener(this.sourceInvalidatedListener_);
    if (this.permissionChangedListener_)
      removeListener(this.permissionChangedListener_);
    if (this.agentConnectorListener_)
      removeListener(this.agentConnectorListener_);
    if (this.agentPreviewListener_)
      removeListener(this.agentPreviewListener_);
    if (this.screenshotListener_) removeListener(this.screenshotListener_);
    if (this.agentPreviewEndedListener_)
      removeListener(this.agentPreviewEndedListener_);
    if (this.externalSessionListener_)
      removeListener(this.externalSessionListener_);
    if (this.externalEditorListener_)
      removeListener(this.externalEditorListener_);
    if (this.sessionActiveListener_)
      removeListener(this.sessionActiveListener_);
    ++this.activityGeneration_;
    ++this.editorGeneration_;
    cancelHomeSession();
  }

  override updated(): void {
    if (!this.sessionActive_ || !this.snapshot_ || this.connectorHost_) {
      return;
    }
    const frame = this.shadowRoot!.querySelector<HTMLIFrameElement>(
        '[data-test="connector-sandbox"]');
    if (frame) {
      this.connectorHost_ = new ConnectorHost(frame, this.snapshot_.revision);
    }
  }

  private async refreshExternalEditor_(): Promise<void> {
    const generation = ++this.editorGeneration_;
    const editor = await getHomeExternalEditor();
    if (generation === this.editorGeneration_) this.externalEditor_ = editor;
  }

  private async refresh_(): Promise<void> {
    const generation = ++this.refreshGeneration_;
    this.projectAction_ = null;
    this.projectFailure_ = null;
    this.connectorHost_?.disconnect();
    this.connectorHost_ = null;
    this.pendingPreview_ = null;
    this.loading_ = true;
    this.runtimeFailed_ = false;
    try {
      const hadSnapshot = this.snapshot_ !== null;
      const previousRevision = this.snapshot_?.revision ?? '';
      const [snapshot, versions, permission, externalSession] = await Promise.all([
        getHomeSnapshot(), getHomeVersions(), getHomePermission(),
        getHomeExternalSession(),
        this.refreshSessionActive_(),
      ]);
      if (generation !== this.refreshGeneration_) return;
      this.snapshot_ = snapshot;
      this.externalSession_ = externalSession;
      this.versions_ = versions;
      this.setPermission_(permission);
      if (hadSnapshot && previousRevision !== this.snapshot_.revision) {
        this.panel_ = null;
        cancelHomeSession();
      }
    } finally {
      if (generation === this.refreshGeneration_) this.loading_ = false;
    }
    await this.updateComplete;
    if (generation === this.refreshGeneration_ && this.sessionActive_ &&
        this.externalSession_ &&
        this.isConnectorSandboxLoaded_())
      notifyHomeExternalSessionReady(this.externalSession_.generation);
  }

  private isConnectorSandboxLoaded_(): boolean {
    return this.loadedConnectorFrame_ !== null &&
        this.loadedConnectorFrame_ === this.shadowRoot?.querySelector(
            '[data-test="connector-sandbox"]');
  }

  private onConnectorSandboxLoaded_(event: Event): void {
    if (event.currentTarget !== this.shadowRoot?.querySelector(
            '[data-test="connector-sandbox"]')) return;
    this.loadedConnectorFrame_ = event.currentTarget;
    if (!this.loading_ && this.sessionActive_ && this.externalSession_)
      notifyHomeExternalSessionReady(this.externalSession_.generation);
  }

  private frameUrl_(): string {
    const snapshot = this.snapshot_!;
    const route = encodeURIComponent(location.pathname || '/');
    return `chrome-untrusted://dao-home-app/${snapshot.revision}/${snapshot.entry}?route=${route}`;
  }

  private async handleAgentConnectorRequest_(request: unknown): Promise<void> {
    const value = request as {
      requestId?: unknown;
      draftId?: unknown;
      connectorId?: unknown;
      input?: unknown;
    }|null;
    if (!value || typeof value.requestId !== 'string' ||
        typeof value.connectorId !== 'string') {
      return;
    }
    try {
      if (!this.connectorHost_) {
        throw new Error('The Home connector host is unavailable.');
      }
      const result = typeof value.draftId === 'string' && value.draftId ?
          await this.connectorHost_.collectDraft(
              value.draftId, value.connectorId, value.input ?? {}, true) :
          await this.connectorHost_.collect(
              value.connectorId, value.input ?? {}, true);
      completeHomeAgentConnector(value.requestId, {ok: true, result});
    } catch (error) {
      completeHomeAgentConnector(value.requestId, {
        ok: false,
        code: error instanceof Error &&
                typeof (error as Error&{code?: unknown}).code === 'string' ?
            (error as Error&{code: string}).code : 'temporarily_unavailable',
      });
    }
  }

  private handleAgentPreviewRequest_(request: unknown): void {
    const value = request as {
      requestId?: unknown;
      draftId?: unknown;
      entry?: unknown;
      retained?: unknown;
      inspect?: unknown;
      captureForReview?: unknown;
    }|null;
    if (!value || typeof value.requestId !== 'string' ||
        typeof value.draftId !== 'string' ||
        !/^[a-f0-9-]{36}$/.test(value.draftId) ||
        typeof value.entry !== 'string' || !value.entry ||
        value.entry.startsWith('/') || value.entry.includes('..')) {
      return;
    }
    this.pendingPreview_ = {
      requestId: value.requestId,
      draftId: value.draftId,
      entry: value.entry,
      loaded: false,
      pendingReads: 0,
      retained: value.retained === true && this.externalSession_ !== null,
      inspect: value.inspect === true && this.externalSession_ === null,
      captureForReview: value.captureForReview === true &&
          value.inspect === true && this.externalSession_ === null,
      sourceReads: {succeeded: 0, failed: 0},
    };
    if (this.pendingPreview_.retained && this.externalSession_)
      this.externalSession_ = {...this.externalSession_, published: false};
  }

  private finishAgentPreviewLoad_(): void {
    const preview = this.pendingPreview_;
    if (preview && !preview.loaded) {
      preview.loaded = true;
      if (!preview.pendingReads) this.notifyPreviewReady_(preview);
    }
  }

  private notifyPreviewReady_(preview: PendingPreview): void {
    if (preview.inspect) {
      notifyHomeAgentPreviewLoaded(preview.requestId, true, {...preview.sourceReads});
    } else {
      notifyHomeAgentPreviewLoaded(preview.requestId);
    }
  }

  private async handleRuntimeMessage_(
      event: MessageEvent&{userActivation?: UserActivation|null}): Promise<void> {
    if (await this.connectorHost_?.handleMessage(event)) {
      return;
    }
    const pending = this.pendingPreview_;
    const draftFrame = pending && (pending.retained || pending.inspect) ?
        this.shadowRoot?.querySelector<HTMLIFrameElement>('[data-test="preview-frame"]') :
        null;
    const preview = event.source && event.source === draftFrame?.contentWindow ?
        pending : null;
    const projectFrame = preview ? draftFrame :
        this.shadowRoot?.querySelector<HTMLIFrameElement>('[data-test="project-frame"]');
    const envelope = event.data as {
      daoHome?: number;
      requestId?: string;
      revision?: string;
      method?: string;
      params?: Record<string, unknown>;
    }|null;
    if (!projectFrame || !event.source || event.source !== projectFrame.contentWindow ||
        event.origin !== 'null' ||
        envelope?.daoHome !== 1 ||
        envelope.revision !== (preview?.draftId ?? this.snapshot_?.revision) ||
        typeof envelope.requestId !== 'string' ||
        typeof envelope.method !== 'string') {
      return;
    }
    const responseTarget = projectFrame.contentWindow;
    const reply = (value: {result?: unknown; error?: string; code?: string; stale?: boolean}) => {
      if (preview && preview !== this.pendingPreview_) return;
      responseTarget?.postMessage({
        daoHome: 1,
        requestId: envelope.requestId,
        revision: envelope.revision,
        ...value,
      }, '*');
    };
    const readingPreview = preview &&
        (envelope.method === 'sources.collect' || envelope.method === 'media.resolve');
    if (preview?.inspect && !readingPreview && envelope.method !== 'runtime.report') {
      return;
    }
    if (readingPreview && ++preview.pendingReads === 1 && preview.loaded)
      notifyHomeAgentPreviewLoaded(preview.requestId, false);
    try {
      if (envelope.method === 'sources.collect') {
        const connectorId = envelope.params?.['connectorId'];
        if (typeof connectorId !== 'string' || !this.connectorHost_) {
          throw new Error('Invalid Home connector request.');
        }
        const input = envelope.params?.['input'] ?? {};
        const fresh = envelope.params?.['fresh'] === true;
        let sources = this.displayedSources_.get(projectFrame);
        if (!sources) {
          sources = new Set();
          this.displayedSources_.set(projectFrame, sources);
        }
        const deliver = (result: unknown, stale = false) => {
          if (!projectFrame.isConnected || this.displayedSources_.get(projectFrame) !== sources) return;
          sources.add(connectorId);
          reply({result, stale});
        };
        const onStale = (result: unknown) => deliver(result, true);
        deliver(preview ?
          await this.connectorHost_.collectDraft(preview.draftId, connectorId, input, fresh, onStale) :
          await this.connectorHost_.collect(connectorId, input, fresh, onStale));
        if (preview?.inspect) ++preview.sourceReads.succeeded;
        return;
      }
      if (envelope.method === 'navigation.open') {
        const url = envelope.params?.['url'];
        let destination: URL|null = null;
        try {
          destination = typeof url === 'string' && url.length <= 2048 ?
              new URL(url) : null;
        } catch {
          destination = null;
        }
        if (!destination ||
            (destination.protocol !== 'http:' &&
             destination.protocol !== 'https:')) {
          throw new Error('Only HTTP(S) navigation is allowed.');
        }
        if (!event.userActivation?.isActive) {
          reply({
            error: 'Opening a Home link requires user interaction.',
            code: 'cancelled',
          });
          return;
        }
        openHomeNavigation(destination.href);
        reply({result: {opened: true}});
        return;
      }
      if (envelope.method === 'navigation.openAction') {
        const actionId = envelope.params?.['actionId'];
        const url = envelope.params?.['url'];
        let destination: URL|null = null;
        try {
          destination = typeof url === 'string' && url.length <= 2048 ?
              new URL(url) : null;
        } catch {
          destination = null;
        }
        if (typeof actionId !== 'string' ||
            !/^[a-zA-Z0-9._-]{1,128}$/.test(actionId) || !destination ||
            (destination.protocol !== 'http:' &&
             destination.protocol !== 'https:')) {
          throw new Error('Invalid Home launch action.');
        }
        openHomeNavigation(destination.href);
        reply({result: {opened: true}});
        return;
      }
      if (envelope.method === 'navigation.openFeedItem') {
        const sourceId = envelope.params?.['sourceId'];
        const url = envelope.params?.['url'];
        let destination: URL|null = null;
        try {
          destination = typeof url === 'string' && url.length <= 2048 ?
              new URL(url) : null;
        } catch {
          destination = null;
        }
        if (typeof sourceId !== 'string' ||
            !/^[a-zA-Z0-9._-]{1,128}$/.test(sourceId) || !destination ||
            (destination.protocol !== 'http:' &&
             destination.protocol !== 'https:')) {
          throw new Error('Invalid Home feed item.');
        }
        openHomeNavigation(destination.href);
        reply({result: {opened: true}});
        return;
      }
      if (envelope.method === 'media.resolve') {
        const handle = envelope.params?.['handle'];
        if (typeof handle !== 'string' ||
            !/^dao-media:[a-f0-9-]{36}$/.test(handle)) {
          throw new Error('Invalid Home media handle.');
        }
        const result = await resolveHomeMedia(
            handle, preview?.draftId ?? '', envelope.params?.['checkOnly'] === true) as {
          error?: string; code?: string;
        }|unknown;
        if (result && typeof result === 'object' &&
            typeof (result as {error?: unknown}).error === 'string') {
          const error = new Error(
              (result as {error: string}).error) as Error&{code?: string};
          error.code = (result as {code?: string}).code;
          throw error;
        }
        reply({result});
        return;
      }
      if (envelope.method === 'selection.set') {
        const nodeId = envelope.params?.['nodeId'];
        if (preview || typeof nodeId !== 'string' ||
            !/^[a-zA-Z0-9._-]{0,128}$/.test(nodeId)) {
          throw new Error('Invalid Home node selection.');
        }
        setHomeSelection(this.snapshot_!.revision, nodeId);
        reply({result: {selected: Boolean(nodeId)}});
        return;
      }
      if (envelope.method === 'runtime.report') {
        const kind = envelope.params?.['kind'];
        if (kind !== 'error' && kind !== 'unhandled_rejection') {
          throw new Error('Invalid Home runtime diagnostic.');
        }
        if (!preview) this.runtimeFailed_ = true;
        recordHomeRuntimeError(preview?.draftId ?? this.snapshot_!.revision, kind);
        reply({result: {recorded: true}});
        return;
      }
      throw new Error('Unsupported Dao Home runtime capability.');
    } catch (error) {
      if (preview?.inspect && envelope.method === 'sources.collect') {
        ++preview.sourceReads.failed;
      }
      reply({
        error: error instanceof Error ? error.message : String(error),
        code: error instanceof Error &&
                typeof (error as Error&{code?: unknown}).code === 'string' ?
            (error as Error&{code: string}).code : 'temporarily_unavailable',
      });
    } finally {
      if (readingPreview && --preview.pendingReads === 0 && preview.loaded &&
          this.pendingPreview_ === preview) {
        this.notifyPreviewReady_(preview);
      }
    }
  }

  private async export_(currentOnly = false): Promise<void> {
    const revision = this.snapshot_!.revision;
    const generation = this.refreshGeneration_;
    this.projectFailure_ = null;
    const contents = await exportHome(currentOnly);
    if (generation !== this.refreshGeneration_ || !this.isConnected) return;
    if (typeof contents !== 'string' || !contents.trim()) {
      if (!currentOnly && typeof contents !== 'string' &&
          contents.code === 'quota_exceeded') {
        this.projectAction_ = {kind: 'export', revision};
      } else {
        this.projectFailure_ = 'export';
      }
      return;
    }
    const link = document.createElement('a');
    link.href = URL.createObjectURL(new Blob([contents], {type: 'application/json'}));
    link.download = currentOnly ? 'dao-home-current.json' : 'dao-home.json';
    link.click();
    URL.revokeObjectURL(link.href);
  }

  private async import_(event: Event, revision: string): Promise<void> {
    const input = event.target as HTMLInputElement;
    const file = input.files?.[0];
    input.value = '';
    if (!file || revision !== this.snapshot_?.revision) return;
    const generation = this.refreshGeneration_;
    this.projectFailure_ = null;
    let packageJson = '';
    try {
      if (file.size <= 200 * 1024 * 1024) {
        packageJson = await file.text();
      }
    } catch {
      // Treat unreadable files like invalid packages.
    }
    if (generation !== this.refreshGeneration_ || !this.isConnected) return;
    if (!packageJson) {
      this.projectFailure_ = 'import';
      return;
    }
    this.projectAction_ = {kind: 'import', revision, packageJson};
  }

  private async confirmProjectAction_(action: ProjectAction): Promise<void> {
    if (action !== this.projectAction_ || action.revision !== this.snapshot_?.revision ||
        this.loading_) {
      return;
    }
    this.projectAction_ = null;
    this.projectFailure_ = null;
    if (action.kind === 'export') {
      await this.export_(true);
      return;
    }
    const result = action.kind === 'import' ?
        await importHome(action.revision, action.packageJson) :
        action.kind === 'rollback' ?
        await rollbackHome(action.revision, action.version.id) :
        await resetHome(action.revision);
    if (!('hasProject' in result)) {
      this.projectFailure_ = action.kind;
      return;
    }
    await this.refresh_();
  }

  private async disconnect_(revision: string, connectorId: string): Promise<void> {
    this.projectFailure_ = null;
    const result = await revokeHomeConnector(revision, connectorId);
    if (!('hasProject' in result)) {
      this.projectFailure_ = 'disconnect';
      return;
    }
    await this.refresh_();
  }

  private async openSource_(): Promise<void> {
    this.panel_ = 'source';
    this.sourceRevision_ = this.snapshot_!.revision;
    this.files_ = await getHomeFiles(this.sourceRevision_);
    this.selectedFile_ = '';
    this.source_ = '';
    this.sourceDiff_ = '';
  }

  private async selectSourceRevision_(revision: string): Promise<void> {
    this.sourceRevision_ = revision;
    this.files_ = await getHomeFiles(revision);
    this.selectedFile_ = '';
    this.source_ = '';
    this.sourceDiff_ = '';
  }

  private async readSource_(path: string): Promise<void> {
    this.selectedFile_ = path;
    const source = await readHomeFile(this.sourceRevision_, path);
    this.source_ = typeof source === 'string' ? source : '';
    this.sourceDiff_ = '';
    if (this.sourceRevision_ !== this.snapshot_!.revision) {
      const current = await readHomeFile(this.snapshot_!.revision, path);
      if (typeof current === 'string') {
        this.sourceDiff_ = createSourceDiff(this.source_, current);
      }
    }
  }

  private async approvePermission_(): Promise<void> {
    const request = this.permission_;
    if (!request || request.kind !== 'single') {
      return;
    }
    await approveHomePermission(request.id);
    this.permission_ = null;
    await this.refresh_();
  }

  private async cancelPermission_(): Promise<void> {
    const request = this.permission_;
    if (!request || request.kind !== 'single') {
      return;
    }
    await cancelHomePermission(request.id);
    this.permission_ = null;
  }

  private setPermission_(request: HomePermissionRequest|null): void {
    if (request && this.permission_?.id === request.id) return;
    this.permission_ = request;
    this.selectedConnectorIds_ = request && request.kind !== 'single' ?
        new Set(request.items.map(item => item.connectorId)) : new Set();
  }

  private toggleConnector_(connectorId: string, selected: boolean):
      void {
    const next = new Set(this.selectedConnectorIds_);
    if (selected) {
      next.add(connectorId);
    } else {
      next.delete(connectorId);
    }
    this.selectedConnectorIds_ = next;
  }

  private async resolveBatchPermission_(connectSelected: boolean):
      Promise<void> {
    const request = this.permission_;
    if (!request || request.kind === 'single') {
      return;
    }
    const selectedConnectorIds = connectSelected ?
        request.items
            .map(item => item.connectorId)
            .filter(id => this.selectedConnectorIds_.has(id)) : [];
    this.permission_ = null;
    this.selectedConnectorIds_ = new Set();
    if (request.kind === 'batch') {
      await resolveHomeBootstrapPermission(request.id, selectedConnectorIds);
    } else if (selectedConnectorIds.length) {
      await approveHomePermission(request.id, selectedConnectorIds);
    } else {
      await cancelHomePermission(request.id);
    }
  }

  private capabilityLabel_(capability: string): string {
    const key = capability === 'scroll' ? 'daoHomeCapabilityScroll' :
        capability === 'read_style' ? 'daoHomeCapabilityReadStyle' :
                                      'daoHomeCapabilityReadContent';
    return loadTimeData.getString(key);
  }

  private renderExternalEditor_() {
    return this.externalEditor_ ? html`
      <button class="action external-editor" data-test="stop-external-editor"
          @click=${() => stopHomeExternalEditor()}>
        <span>${this.externalEditor_.client}</span>
        <span>${loadTimeData.getString('daoHomeExternalStop')}</span>
      </button>
    ` : nothing;
  }

  private renderImport_(empty: boolean) {
    const revision = this.snapshot_?.revision ?? '';
    return html`
      <button class=${empty ? 'restore-backup' : ''}
          @click=${() => this.shadowRoot!.querySelector<HTMLInputElement>(
              '#import-file')!.click()}>
        ${loadTimeData.getString(empty ? 'daoHomeRestoreBackup' : 'daoHomeImport')}
      </button>
      <input id="import-file" type="file" accept=".json,application/json"
          @change=${(event: Event) => this.import_(event, revision)}>
    `;
  }

  private renderMenu_() {
    const revision = this.snapshot_!.revision;
    return html`
      <details data-test="project-menu">
        <summary>${loadTimeData.getString('daoHomeMenu')}</summary>
        <div class="menu" @click=${(event: Event) => {
          if (event.target instanceof Element && event.target.closest('button')) {
            event.target.closest('details')!.open = false;
          }
        }}>
          ${this.renderExternalEditor_()}
          <button @click=${() => openHomeAgent('edit', revision)}>
            ${loadTimeData.getString('daoHomeEditWithDao')}
          </button>
          <button @click=${() => this.panel_ = 'versions'}>
            ${loadTimeData.getString('daoHomeVersionHistory')}
          </button>
          <button data-test="authorized-sites" @click=${() => this.panel_ = 'sites'}>
            ${loadTimeData.getString('daoHomeAuthorizedSites')}
          </button>
          <button data-test="export-home" @click=${() => this.export_()}>
            ${loadTimeData.getString('daoHomeExport')}
          </button>
          ${this.renderImport_(false)}
          <button data-test="view-source" @click=${() => this.openSource_()}>
            ${loadTimeData.getString('daoHomeViewSource')}
          </button>
          <button class="danger" data-test="reset-home"
              @click=${() => this.projectAction_ = {kind: 'reset', revision}}>
            ${loadTimeData.getString('daoHomeReset')}
          </button>
        </div>
      </details>
    `;
  }

  private renderAuthorizedSites_() {
    const {revision, connectors} = this.snapshot_!;
    const grants = connectors.filter(connector => connector.granted);
    return html`
      <div class="scrim">
        <section class="dialog" role="dialog" aria-modal="true"
            aria-labelledby="authorized-sites-title">
          <div class="panel-header">
            <h2 id="authorized-sites-title">${loadTimeData.getString(
                'daoHomeAuthorizedSites')}</h2>
            <button class="icon-button" aria-label=${loadTimeData.getString('daoHomeClose')}
                @click=${() => this.panel_ = null}>×</button>
          </div>
          <p>${loadTimeData.getString(grants.length ?
              'daoHomeAuthorizedSitesDescription' : 'daoHomeNoAuthorizedSites')}</p>
          ${grants.map(connector => html`
            <div class="authorized-site">
              <div>${connector.origins.join(', ')}<small>${connector.id}</small></div>
              <button class="action" @click=${() => this.disconnect_(revision, connector.id)}>
                ${loadTimeData.getString('daoHomeDisconnect')}
              </button>
            </div>
          `)}
        </section>
      </div>
    `;
  }

  private renderPanel_() {
    if (!this.panel_) {
      return nothing;
    }
    if (this.panel_ === 'sites') return this.renderAuthorizedSites_();
    const revision = this.snapshot_!.revision;
    return html`
      <div class="scrim" @click=${(event: Event) => {
        if (event.target === event.currentTarget) this.panel_ = null;
      }}>
        <section class="panel" role="dialog" aria-modal="true">
          <div class="panel-header">
            <h2>${loadTimeData.getString(
                this.panel_ === 'source' ? 'daoHomeViewSource' :
                                           'daoHomeVersionHistory')}</h2>
            <button class="icon-button" aria-label=${loadTimeData.getString('daoHomeClose')}
                @click=${() => this.panel_ = null}>×</button>
          </div>
          ${this.panel_ === 'source' ? html`
            <div class="source-controls">
              <label for="source-version">
                ${loadTimeData.getString('daoHomeCompareVersion')}
              </label>
              <select id="source-version" .value=${this.sourceRevision_}
                  @change=${(event: Event) => this.selectSourceRevision_(
                      (event.target as HTMLSelectElement).value)}>
                ${[...this.versions_].reverse().map(version => html`
                  <option value=${version.id}>${version.summary}</option>
                `)}
              </select>
              ${this.sourceDiff_ ? html`<span>${loadTimeData.getString(
                  'daoHomeDiffCurrent')}</span>` : nothing}
            </div>
            <div class="source-layout">
              <nav class="file-list" aria-label=${loadTimeData.getString('daoHomeFiles')}>
                ${this.files_.map(path => html`
                  <button data-source-path=${path}
                      ?selected=${path === this.selectedFile_}
                      @click=${() => this.readSource_(path)}>${path}</button>
                `)}
              </nav>
              <pre><code>${this.sourceDiff_ || this.source_ ||
                  loadTimeData.getString('daoHomeSelectFile')}</code></pre>
            </div>
          ` : html`
            <div class="version-list">
              ${[...this.versions_].reverse().map((version, index) => html`
                <button class="version-card" ?disabled=${index === 0}
                    @click=${() => this.projectAction_ = {
                      kind: 'rollback', revision, version,
                    }}>
                  <div>${version.summary}</div>
                  <div class="version-meta">${index === 0 ?
                    loadTimeData.getString('daoHomeCurrentVersion') :
                    loadTimeData.getString('daoHomeRestoreVersion')}</div>
                </button>
              `)}
            </div>
          `}
        </section>
      </div>
    `;
  }

  private renderPermission_() {
    if (!this.permission_) {
      return nothing;
    }
    const request = this.permission_;
    if (request.kind !== 'single') {
      return html`
        <div class="scrim">
          <section class="dialog source-permission grouped" role="dialog" aria-modal="true"
              aria-labelledby="source-permission-title"
              data-test="permission-dialog">
            <h2 id="source-permission-title">
              ${loadTimeData.getString('daoHomeConnectSourcesTitle')}
            </h2>
            <p>${loadTimeData.getString(
                request.kind === 'batch' ? 'daoHomeConnectSourcesDescription' :
                                           'daoHomeExternalSourcesDescription')}</p>
            <div class="batch-sources">
              ${request.items.map(item => this.renderBatchPermissionItem_(
                  item))}
            </div>
            <div class="dialog-actions">
              <button class="action" data-test="reject-bootstrap-permission"
                  @click=${() => this.resolveBatchPermission_(false)}>
                ${loadTimeData.getString(
                    request.kind === 'batch' ? 'daoHomeContinueWithoutSources' : 'daoHomeCancel')}
              </button>
              <button class="action primary"
                  data-test="confirm-bootstrap-permission"
                  @click=${() => this.resolveBatchPermission_(true)}>
                ${loadTimeData.getString('daoHomeConnectSelected')}
              </button>
            </div>
          </section>
        </div>
      `;
    }
    return html`
      <div class="scrim">
        <section class="dialog source-permission" role="dialog" aria-modal="true"
            aria-labelledby="source-permission-title" data-test="permission-dialog">
          <h2 id="source-permission-title">${loadTimeData.getStringF(
              'daoHomeConnectSource', request.connectorId)}</h2>
          <p>${loadTimeData.getString('daoHomePermissionDescription')}</p>
          <div class="scope">
            <div class="scope-row"><span class="scope-label">${loadTimeData.getString('daoHomeWebsite')}</span>
              <span>${request.origins.join(', ')}</span></div>
            <div class="scope-row"><span class="scope-label">${loadTimeData.getString('daoHomePageScope')}</span>
              ${request.paths.map(path => html`<span>${path}</span>`)}</div>
            <div class="scope-row"><span class="scope-label">${loadTimeData.getString('daoHomeCapabilities')}</span>
              <span>${request.capabilities.map(value => this.capabilityLabel_(value)).join(', ')}</span></div>
            <div class="scope-row"><span class="scope-label">${loadTimeData.getString('daoHomeRuns')}</span>
              <span>${loadTimeData.getString('daoHomeActiveOnly')}</span></div>
            <div class="scope-row"><span class="scope-label">${loadTimeData.getString('daoHomeWriteAccess')}</span>
              <span>${loadTimeData.getString('daoHomeNotAllowed')}</span></div>
            ${this.renderResourceLimits_(request)}
          </div>
          <div class="dialog-actions">
            <button class="action" data-test="cancel"
                @click=${() => this.cancelPermission_()}>${loadTimeData.getString('daoHomeCancel')}</button>
            <button class="action primary" data-test="approve"
                @click=${() => this.approvePermission_()}>${loadTimeData.getString('daoHomeConnect')}</button>
          </div>
        </section>
      </div>
    `;
  }

  private renderBatchPermissionItem_(item: HomePermissionBatchItem) {
    const detailsId = `source-scope-${item.connectorId}`;
    return html`
      <section class="batch-source" data-connector-id=${item.connectorId}>
        <label class="batch-source-choice">
          <input type="checkbox"
              aria-describedby=${detailsId}
              .checked=${this.selectedConnectorIds_.has(
                  item.connectorId)}
              @change=${(event: Event) => this.toggleConnector_(
                  item.connectorId,
                  (event.target as HTMLInputElement).checked)}>
          <span>${item.label}</span>
        </label>
        <div class="scope" id=${detailsId}>
          <div class="scope-row">
            <span class="scope-label">${loadTimeData.getString(
                'daoHomeWebsite')}</span>
            <span>${item.origins.join(', ')}</span>
          </div>
          <div class="scope-row">
            <span class="scope-label">${loadTimeData.getString(
                'daoHomePageScope')}</span>
            ${item.paths.map(path => html`<span>${path}</span>`)}
          </div>
          <div class="scope-row">
            <span class="scope-label">${loadTimeData.getString(
                'daoHomeCapabilities')}</span>
            <span>${item.capabilities.map(
                value => this.capabilityLabel_(value)).join(', ')}</span>
          </div>
          ${item.authenticationMayBeRequired ? html`
            <div class="scope-row">
              <span>${loadTimeData.getString(
                  'daoHomeAuthenticationMayBeRequired')}</span>
            </div>
          ` : nothing}
          <div class="scope-row">
            <span class="scope-label">${loadTimeData.getString(
                'daoHomeRuns')}</span>
            <span>${loadTimeData.getString('daoHomeActiveOnly')}</span>
          </div>
          <div class="scope-row">
            <span class="scope-label">${loadTimeData.getString(
                'daoHomeWriteAccess')}</span>
            <span>${loadTimeData.getString('daoHomeNotAllowed')}</span>
          </div>
          ${this.renderResourceLimits_(item)}
        </div>
      </section>
    `;
  }

  private renderResourceLimits_(request: {
    previousLimits?: HomeResourceLimits;
    requestedLimits: HomeResourceLimits;
  }) {
    const previous = request.previousLimits;
    const requested = request.requestedLimits;
    const formatter = new Intl.NumberFormat();
    const rows = [];
    if (!previous) {
      rows.push(loadTimeData.getStringF(
          'daoHomeResultBytesLimit',
          formatter.format(requested.maxResultBytes)));
      rows.push(loadTimeData.getStringF(
          'daoHomeItemLimit',
          formatter.format(requested.maxItemsPerConnector)));
    } else {
      if (requested.maxResultBytes > previous.maxResultBytes) {
        rows.push(loadTimeData.getStringF(
            'daoHomeResultBytesIncrease',
            formatter.format(previous.maxResultBytes),
            formatter.format(requested.maxResultBytes)));
      }
      if (requested.maxItemsPerConnector >
          previous.maxItemsPerConnector) {
        rows.push(loadTimeData.getStringF(
            'daoHomeItemLimitIncrease',
            formatter.format(previous.maxItemsPerConnector),
            formatter.format(requested.maxItemsPerConnector)));
      }
    }
    if (rows.length === 0) {
      return nothing;
    }
    return html`
      <div class="scope-row">
        <span class="scope-label">${loadTimeData.getString('daoHomeResourceLimits')}</span>
        <span>${rows.map(row => html`<div>${row}</div>`)}</span>
      </div>
    `;
  }

  private renderProjectError_() {
    const failure = this.projectFailure_;
    if (!failure) return nothing;
    const messages = {
      import: 'daoHomeImportFailed',
      export: 'daoHomeExportFailed',
      reset: 'daoHomeResetFailed',
      rollback: 'daoHomeRollbackFailed',
      disconnect: 'daoHomeDisconnectFailed',
    };
    return html`
      <section class="project-error" data-test=${failure + '-error'} role="alert">
        ${loadTimeData.getString(messages[failure])}
        <button class="icon-button" aria-label=${loadTimeData.getString('daoHomeClose')}
            @click=${() => this.projectFailure_ = null}>×</button>
      </section>
    `;
  }

  private renderConfirmation_() {
    const action = this.projectAction_;
    if (!action) return nothing;
    const resetting = action.kind === 'reset';
    const labels: Record<ProjectAction['kind'], [string, string, string]> = {
      import: action.revision ?
          ['daoHomeConfirmImportTitle', 'daoHomeConfirmImportDescription', 'daoHomeImport'] :
          ['daoHomeRestoreBackupTitle', 'daoHomeRestoreBackupDescription', 'daoHomeRestoreBackup'],
      reset: ['daoHomeConfirmResetTitle', 'daoHomeConfirmResetDescription', 'daoHomeReset'],
      rollback: ['daoHomeConfirmRestoreTitle', 'daoHomeConfirmRestoreDescription', 'daoHomeRollback'],
      export: ['daoHomeExportLimitTitle', 'daoHomeExportLimitDescription', 'daoHomeExportCurrent'],
    };
    const [title, description, confirm] = labels[action.kind];
    return html`
      <div class="scrim">
        <section class="dialog" role="dialog" aria-modal="true"
            aria-labelledby="project-action-title" data-test="project-confirmation">
          <h2 id="project-action-title">${loadTimeData.getString(title)}</h2>
          <p>${loadTimeData.getString(description)}</p>
          ${action.kind === 'rollback' ? html`<p>${action.version.summary}</p>` : nothing}
          <div class="dialog-actions">
            <button class="action" data-test="cancel-project-action"
                @click=${() => this.projectAction_ = null}>
              ${loadTimeData.getString('daoHomeCancel')}
            </button>
            <button class=${resetting ? 'action danger' : 'action primary'}
                data-test=${resetting ? 'confirm-reset' : 'confirm-project-action'}
                @click=${() => this.confirmProjectAction_(action)}>
              ${loadTimeData.getString(confirm)}
            </button>
          </div>
        </section>
      </div>
    `;
  }

  private renderScreenshotReview_(preview: PendingPreview) {
    const decline = () => resolveHomeScreenshot(preview.requestId, false);
    return html`
      <div class="capture-shield"></div>
      ${preview.reviewImage ? html`
        <dialog class="dialog screenshot-review" aria-labelledby="share-title"
            @cancel=${decline}>
          <h2 id="share-title">${loadTimeData.getString('daoHomeShareImageTitle')}</h2>
          <p>${loadTimeData.getString('daoHomeShareImageDescription')}</p>
          <img src=${'data:image/png;base64,' + preview.reviewImage}
              alt=${loadTimeData.getString('daoHomeShareImageAlt')}
              @error=${decline}
              @load=${(event: Event) => {
                const img = event.currentTarget as HTMLImageElement;
                const button = img.closest('dialog')?.querySelector<HTMLButtonElement>(
                    '[data-test="share-image"]');
                if (button && img.naturalWidth) button.disabled = false;
              }}>
          <div class="dialog-actions">
            <button class="action" data-test="decline-image" autofocus @click=${decline}>
              ${loadTimeData.getString('daoHomeCancel')}
            </button>
            <button class="action primary" data-test="share-image" disabled
                @click=${(event: Event) => {
                  if (event.isTrusted && preview === this.pendingPreview_) {
                    resolveHomeScreenshot(preview.requestId, true);
                  }
                }}>${loadTimeData.getString('daoHomeShareImage')}</button>
          </div>
        </dialog>
      ` : nothing}
    `;
  }

  private renderPreview_() {
    const preview = this.pendingPreview_;
    if (!preview) {
      return nothing;
    }
    const entry = preview.entry.split('/').map(encodeURIComponent).join('/');
    return html`
      <iframe class="${preview.retained ? 'preview-sandbox retained' :
                          preview.captureForReview ? 'preview-sandbox inspected capture' :
                          preview.inspect ? 'preview-sandbox inspected' : 'preview-sandbox'}"
          ?inert=${preview.captureForReview}
          tabindex=${preview.retained ? 0 : -1}
          data-test="preview-frame"
          src=${`chrome-untrusted://dao-home-app/preview/${preview.draftId}/${entry}`}
          sandbox="allow-scripts allow-forms"
          @load=${() => this.finishAgentPreviewLoad_()}></iframe>
      ${preview.captureForReview ? this.renderScreenshotReview_(preview) : nothing}
    `;
  }

  override render() {
    if (this.loading_) {
      return html`<div class="loading">${loadTimeData.getString('daoHomeLoading')}</div>`;
    }
    if (this.externalSession_) {
      return html`
        <main class="shell external-preview">
          <div class="external-preview-status" data-test="external-preview-status">
            <span>${loadTimeData.getString(this.externalSession_.published ?
                'daoHomeExternalPublished' : 'daoHomeExternalPreviewTitle')}</span>
            <span>${this.externalSession_.client}</span>
            <button class="action" data-test="stop-external-preview"
                @click=${() => stopHomeExternalSession()}>
              <svg aria-hidden="true" width="14" height="14" viewBox="0 0 24 24"
                  fill="none" stroke="currentColor" stroke-width="2"
                  stroke-linecap="round" stroke-linejoin="round">
                <circle cx="12" cy="12" r="10" />
                <rect x="9" y="9" width="6" height="6" rx="1" />
              </svg>
              ${loadTimeData.getString('daoHomeExternalStop')}
            </button>
          </div>
          ${this.sessionActive_ ? html`
            <iframe class="connector-sandbox" data-test="connector-sandbox"
                src="chrome-untrusted://dao-home-connector/"
                @load=${(event: Event) => this.onConnectorSandboxLoaded_(event)}
                sandbox="allow-scripts"></iframe>
          ` : nothing}
          ${this.renderPreview_()}
          ${!this.pendingPreview_ && this.externalSession_.published && this.snapshot_?.hasProject &&
                  this.sessionActive_ ? html`
            <iframe class="preview-sandbox retained" data-test="project-frame"
                src=${this.frameUrl_()} sandbox="allow-scripts allow-forms"
                @error=${() => this.runtimeFailed_ = true}></iframe>
          ` : nothing}
          ${!this.pendingPreview_ && !this.externalSession_.published ? html`
            <div class="external-waiting">${loadTimeData.getString('daoHomeExternalWaiting')}</div>
          ` : nothing}
          ${this.renderPermission_()}
        </main>
      `;
    }
    if (!this.snapshot_?.hasProject) {
      return html`
        ${this.sessionActive_ ? html`
          <iframe class="connector-sandbox" data-test="connector-sandbox"
              src="chrome-untrusted://dao-home-connector/"
              sandbox="allow-scripts"></iframe>
        ` : nothing}
        <main class="empty">
          <div class="mark" aria-hidden="true"></div>
          <h1>${loadTimeData.getString('daoHomeEmptyTitle')}</h1>
          <p>${loadTimeData.getString('daoHomeEmptyDescription')}</p>
          <div class="actions">
            <button class="action primary" data-empty-action="create"
                @click=${() => openHomeAgent('create')}>
              ${loadTimeData.getString('daoHomeCreate')}
            </button>
            <button class="action" data-empty-action="history"
                aria-describedby="history-scope"
                @click=${() => openHomeAgent('history')}>
              ${loadTimeData.getString('daoHomeCreateFromHistory')}
            </button>
            ${this.renderExternalEditor_()}
          </div>
          <p class="history-scope" id="history-scope">
            ${loadTimeData.getString('daoHomeHistoryScope')}
          </p>
          ${this.renderImport_(true)}
        </main>
        ${this.renderProjectError_()}
        ${this.renderConfirmation_()}
        ${this.renderPreview_()}
        ${this.renderPermission_()}
      `;
    }
    return html`
      <main class="shell">
        ${this.renderPreview_()}
        ${this.sessionActive_ ? html`
          <iframe class="connector-sandbox" data-test="connector-sandbox"
              src="chrome-untrusted://dao-home-connector/"
              sandbox="allow-scripts"></iframe>
          <div class="canvas">
            <iframe data-test="project-frame" src=${this.frameUrl_()}
                data-home-document=${this.snapshot_.selectionDocumentId}
                data-home-revision=${this.snapshot_.revision}
                sandbox="allow-scripts allow-forms"
                @error=${() => this.runtimeFailed_ = true}></iframe>
            ${this.runtimeFailed_ ? html`
              <section class="runtime-error" data-test="runtime-error">
                <h2>${loadTimeData.getString('daoHomeRuntimeErrorTitle')}</h2>
                <p>${loadTimeData.getString(
                    'daoHomeRuntimeErrorDescription')}</p>
                <div class="actions">
                <button class="action primary" data-test="retry"
                    @click=${() => this.refresh_()}>
                  ${loadTimeData.getString('daoHomeRetry')}
                </button>
                <button class="action" data-test="ask-dao-to-fix"
                    @click=${() => openHomeAgent('repair')}>
                  ${loadTimeData.getString('daoHomeAskDaoToFix')}
                </button>
                </div>
              </section>
            ` : nothing}
          </div>
        ` : nothing}
        ${this.renderProjectError_()}
        <div class="toolbar">${this.renderMenu_()}</div>
        ${this.renderPanel_()}
        ${this.renderConfirmation_()}
        ${this.renderPermission_()}
      </main>
    `;
  }
}

customElements.define(DaoHomeApp.is, DaoHomeApp);

declare global {
  interface HTMLElementTagNameMap {
    'dao-home-app': DaoHomeApp;
  }
}
