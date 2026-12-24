// Copyright 2026 Dao Browser Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

import {CrLitElement, html, css, nothing} from '//resources/lit/v3_0/lit.rollup.js';
import {loadTimeData} from '//resources/js/load_time_data.js';

import {
  SIDEBAR_POINTER_EXITED_EVENT,
  sendNative,
  sendNativeAsync,
  addListener,
  removeListener,
  loadFolders,
  saveFolders,
  parseTabDragData,
} from './sidebar_bridge.js';
import type {
  SidebarState, TabData, PinnedItemData, FolderAction, UpdateStateData
} from './sidebar_bridge.js';
import {FolderModel} from './dao_folder_model.js';
import {applyTabClassification, getClassificationTabs} from './dao_tab_classification.js';

import './dao_agent_spaces.js';
import './dao_update_button.js';
import './dao_favorites_view.js';
import './dao_new_tab_button.js';
import './dao_pinned_tabs_grid.js';
import './dao_sidebar_section.js';
import './dao_tab_list.js';
import './dao_download_button.js';
import './dao_media_control.js';

const TAB_SCROLLBAR_STALE_HOVER_MS = 600;
const DEFAULT_STALE_TAB_EXPIRATION_HOURS = 24;
const MIN_STALE_TAB_EXPIRATION_HOURS = 1;
const MAX_STALE_TAB_EXPIRATION_HOURS = 720;
const HOUR_MS = 60 * 60 * 1000;
const STALE_TABS_FOLDER_NAME = 'stale';
const STALE_TABS_ARCHIVED_TOAST_KEY = 'daoSidebarStaleTabsArchivedToast';
const NO_NEW_STALE_TABS_ARCHIVED_TOAST_KEY =
    'daoSidebarNoNewStaleTabsArchivedToast';
const TOAST_VISIBLE_MS = 3000;

interface PendingFolderDeletion {
  folderId: string;
  tabIds: Set<string>;
}

function getLocalizedString(id: string): string {
  return loadTimeData.getString(id);
}

export class DaoSidebarApp extends CrLitElement {
  static get is() {
    return 'dao-sidebar-app';
  }

  static override get styles() {
    return css`
      :host {
        display: flex;
        flex-direction: column;
        height: 100vh;
      }

      .sidebar-content {
        display: flex;
        flex-direction: column;
        flex: 1;
        min-height: 0;
        gap: 8px;
        padding: 4px 0;
      }

      .tab-section-shell {
        position: relative;
        flex: 1;
        min-height: 0;
      }

      .tab-section {
        height: 100%;
        overflow-y: auto;
        overflow-x: hidden;
        scrollbar-width: none;
      }

      .tab-section::-webkit-scrollbar {
        display: none;
        width: 0;
        height: 0;
      }

      .tab-scrollbar {
        position: absolute;
        top: 4px;
        right: 0;
        bottom: 4px;
        width: 4px;
        pointer-events: none;
        opacity: 0;
        transition: opacity 120ms ease;
      }

      .tab-scrollbar.visible.hovered {
        opacity: 1;
      }

      .tab-scrollbar-thumb {
        position: absolute;
        top: 0;
        right: 0;
        width: 4px;
        min-height: 18px;
        background: var(--scrollbar-thumb);
        border-radius: 2px;
      }

      .tab-scrollbar.visible.hovered .tab-scrollbar-thumb {
        background: var(--scrollbar-thumb-hover);
      }

      .dao-sidebar-toast {
        position: fixed;
        top: 12px;
        left: 50%;
        transform: translateX(-50%);
        max-width: calc(100vw - 24px);
        box-sizing: border-box;
        padding: 8px 12px;
        border-radius: 10px;
        background: var(--accent);
        color: white;
        box-shadow: 0 4px 16px rgba(70, 120, 190, 0.30);
        font-family: var(--font-family, system-ui);
        font-size: 12px;
        line-height: 16px;
        text-align: center;
        z-index: 1200;
        animation: daoSidebarToastIn 180ms ease-out;
      }

      @keyframes daoSidebarToastIn {
        from {
          opacity: 0;
          transform: translateX(-50%) translateY(-6px);
        }
        to {
          opacity: 1;
          transform: translateX(-50%) translateY(0);
        }
      }

      .plus-menu-container {
        position: relative;
      }

      .classification-status {
        display: flex;
        flex-shrink: 0;
        align-items: center;
        gap: 8px;
        padding: 8px 12px;
        color: var(--text-secondary);
        font-size: 12px;
      }

      .classification-spinner {
        width: 12px;
        height: 12px;
        flex-shrink: 0;
        border: 2px solid var(--separator);
        border-top-color: var(--accent);
        border-radius: 50%;
        animation: classificationSpin 800ms linear infinite;
      }

      @keyframes classificationSpin {
        to { transform: rotate(360deg); }
      }

      .toolbar-end-actions {
        display: flex;
        align-items: center;
        justify-content: flex-end;
        gap: 6px;
      }

      .toolbar-end-actions dao-update-button {
        margin-left: 6px;
      }

      .plus-btn {
        width: 26px;
        height: 26px;
        border: none;
        border-radius: 8px;
        background: transparent;
        color: var(--text-secondary);
        cursor: default;
        display: flex;
        align-items: center;
        justify-content: center;
        transition: background 0.15s ease;
      }

      .plus-btn:hover {
        background: rgba(0, 0, 0, 0.08);
      }

      .plus-menu {
        position: absolute;
        bottom: 32px;
        right: 0;
        background: rgba(255, 255, 255, 0.9);
        backdrop-filter: blur(20px);
        -webkit-backdrop-filter: blur(20px);
        border: 1px solid rgba(0, 0, 0, 0.1);
        border-radius: 8px;
        padding: 4px;
        min-width: 150px;
        z-index: 1000;
        box-shadow: 0 4px 16px rgba(0, 0, 0, 0.12);
      }

      .plus-menu-item {
        display: flex;
        align-items: center;
        gap: 8px;
        height: 30px;
        padding: 0 10px;
        border: none;
        border-radius: 6px;
        background: transparent;
        color: var(--text-primary);
        font-family: var(--font-family, system-ui);
        font-size: 12px;
        cursor: default;
        width: 100%;
        text-align: left;
      }

      .plus-menu-item:hover {
        background: rgba(0, 0, 0, 0.06);
      }

      .plus-menu-item svg {
        flex-shrink: 0;
      }

      @media (prefers-color-scheme: dark) {
        .plus-btn:hover {
          background: rgba(255, 255, 255, 0.08);
        }
        .plus-menu {
          background: rgba(70, 76, 82, 0.92);
          border-color: rgba(255, 255, 255, 0.14);
          box-shadow: 0 4px 16px rgba(0, 0, 0, 0.40);
        }
        .plus-menu-item:hover {
          background: rgba(255, 255, 255, 0.08);
        }
      }
    `;
  }

  static override get properties() {
    return {
      pinnedItems_: {type: Array},
      pinnedTabs_: {type: Array},
      unpinnedTabs_: {type: Array},
      sessionId_: {type: Number},
      folderModelVersion_: {type: Number},
      showPlusMenu_: {type: Boolean},
      newTabHighlighted_: {type: Boolean},
      updateState_: {type: Object},
      autoScrollTabId_: {type: String},
      autoScrollToken_: {type: Number},
      tabScrollbarVisible_: {type: Boolean},
      tabScrollbarHovered_: {type: Boolean},
      tabScrollbarThumbTop_: {type: Number},
      tabScrollbarThumbHeight_: {type: Number},
      toastText_: {type: String},
      toastVisible_: {type: Boolean},
      classificationInFlight_: {type: Boolean},
    };
  }

  // Use `declare` + constructor assignment so TypeScript's emitted class
  // fields do not shadow Lit's reactive accessors. With `target: ESNext` and
  // `useDefineForClassFields: true` (Chromium's default), a plain
  // `protected foo: T = ...` initializer would emit Object.defineProperty()
  // on `this`, overriding the reactive accessor Lit installs from
  // `static get properties()`. That makes property assignments silently
  // skip update scheduling.
  declare protected pinnedItems_: PinnedItemData[];
  declare protected pinnedTabs_: TabData[];
  declare protected unpinnedTabs_: TabData[];
  declare protected sessionId_: number;
  declare protected folderModelVersion_: number;
  declare protected showPlusMenu_: boolean;
  declare protected newTabHighlighted_: boolean;
  declare protected updateState_: UpdateStateData | null;
  declare protected autoScrollTabId_: string;
  declare protected autoScrollToken_: number;
  declare protected tabScrollbarVisible_: boolean;
  declare protected tabScrollbarHovered_: boolean;
  declare protected tabScrollbarThumbTop_: number;
  declare protected tabScrollbarThumbHeight_: number;
  declare protected toastText_: string;
  declare protected toastVisible_: boolean;
  declare protected classificationInFlight_: boolean;

  // Non-reactive internals — plain fields are fine here because Lit doesn't
  // install accessors for these.
  private folderModel_ = new FolderModel();
  private classificationGeneration_ = 0;
  private folderEditVersion_ = 0;
  private foldersLoaded_: boolean = false;
  private folderBaseJson_: string = '';
  private folderLoadGeneration_: number = 0;
  private initialStateReceived_: boolean = false;
  private activeTabId_: string = '';
  private pendingActiveFolderTabId_: string = '';
  private pendingFolderDeletion_: PendingFolderDeletion | null = null;
  private boundClosePlusMenu_: ((e: MouseEvent) => void) | null = null;
  private tabScrollbarHoverTimeout_: number | null = null;
  private listenerHandles_: Array<ReturnType<typeof addListener>> = [];
  private boundWindowMouseOut_ = (e: MouseEvent) => {
    if (!e.relatedTarget) {
      this.clearPointerState_();
    }
  };
  private boundWindowBlur_ = () => {
    this.clearPointerState_();
  };
  private boundVisibilityChange_ = () => {
    if (document.visibilityState !== 'visible') {
      this.clearPointerState_();
    }
  };
  private toastTimer_: number | null = null;

  constructor() {
    super();
    this.pinnedItems_ = [];
    this.pinnedTabs_ = [];
    this.unpinnedTabs_ = [];
    this.sessionId_ = 0;
    this.folderModelVersion_ = 0;
    this.showPlusMenu_ = false;
    this.newTabHighlighted_ = false;
    this.updateState_ = null;
    this.classificationInFlight_ = false;
    this.autoScrollTabId_ = '';
    this.autoScrollToken_ = 0;
    this.tabScrollbarVisible_ = false;
    this.tabScrollbarHovered_ = false;
    this.tabScrollbarThumbTop_ = 0;
    this.tabScrollbarThumbHeight_ = 0;
    this.toastText_ = '';
    this.toastVisible_ = false;
  }

  override connectedCallback() {
    super.connectedCallback();

    this.addSidebarListener_('sidebarStateChanged', (...args: unknown[]) => {
      const state = args[0] as SidebarState;
      const activeTab = [...state.pinnedTabs, ...state.unpinnedTabs].find(
          tab => tab.isActive);
      const activeTabId = activeTab?.tabId || '';
      const activeUnpinnedTabId =
          state.unpinnedTabs.find(tab => tab.isActive)?.tabId || '';
      const activeTabChanged =
          this.initialStateReceived_ &&
          activeTabId !== this.activeTabId_;
      this.activeTabId_ = activeTabId;
      if (activeTabChanged) {
        this.pendingActiveFolderTabId_ = activeUnpinnedTabId;
        if (activeTab?.isPinned) {
          // Pins live outside the list; replace any in-flight tab scroll.
          this.shadowRoot?.querySelector<HTMLElement>('.tab-section')?.scrollTo({
            top: 0,
            behavior: 'smooth',
          });
        }
      }

      this.pinnedItems_ = state.pinnedItems || [];
      this.pinnedTabs_ = state.pinnedTabs;
      this.unpinnedTabs_ = state.unpinnedTabs;
      this.sessionId_ = state.sessionId;
      if (state.scrollTargetTabId) {
        this.autoScrollTabId_ = state.scrollTargetTabId;
        this.autoScrollToken_++;
      } else {
        this.autoScrollTabId_ = '';
      }

      // On the very first state push, reconcile folder model with
      // actual tabs (session restore matching).
      if (!this.initialStateReceived_) {
        this.initialStateReceived_ = true;
        this.initFolders_();
      } else if (this.foldersLoaded_) {
        // Keep runtime tab identities in sync after duplicate/move/close so
        // folder operations target the exact rendered tab, not a URL match.
        this.folderModel_.reconcile(this.unpinnedTabs_);
        const expandedActiveFolder = this.expandPendingActiveTabFolder_();
        if (this.completePendingFolderDeletion_()) {
          this.saveFolders_();
        } else if (expandedActiveFolder) {
          this.saveFolders_(false);
        } else {
          this.folderModelVersion_++;
        }
      }
    });

    this.addSidebarListener_('tabUpdated', (...args: unknown[]) => {
      const updated = args[0] as TabData;
      // A restored tab can start loading before the previous tab's removal
      // arrives. Only sidebarStateChanged can switch selection atomically.
      const update = (tab: TabData) => tab.tabId === updated.tabId ?
          {...updated, isActive: tab.isActive} : tab;
      if (updated.isPinned) {
        this.pinnedTabs_ = this.pinnedTabs_.map(update);
      } else {
        this.unpinnedTabs_ = this.unpinnedTabs_.map(update);
      }
    });

    this.addSidebarListener_('newTabButtonHighlight', (...args: unknown[]) => {
      this.newTabHighlighted_ = args[0] as boolean;
    });

    this.addSidebarListener_(
        'sidebarPointerExited', () => this.clearPointerState_());

    this.addSidebarListener_('folderTabsClosed', (...args: unknown[]) => {
      const closedIds = args[0] as string[];
      // Remove the rows with their folder references. Otherwise the list
      // appends the unmatched active tab and scrolls to it before the refresh.
      this.unpinnedTabs_ = this.unpinnedTabs_.filter(
          tab => !closedIds.includes(tab.tabId));
      if (!this.foldersLoaded_) return;
      this.folderModel_.forgetTabs(closedIds);
      // Classification skips closed tabs and can still group the survivors.
      this.saveFolders_(false);
    });

    this.addSidebarListener_('classifyTabsRequested', (...args: unknown[]) => {
      if (args[0] === 'all') {
        void this.classifyTabs_();
      } else if (args[0] === 'below' && Array.isArray(args[1]) &&
          args[1].every(id => typeof id === 'string')) {
        void this.classifyTabs_(args[1]);
      }
    });

    this.addSidebarListener_('folderDataChanged', topFolderId => {
      void this.reloadFolders_(
          typeof topFolderId === 'string' ? topFolderId : undefined);
    });

    this.addSidebarListener_(
        'moveStaleTabsRequested', (...args: unknown[]) => {
          this.moveStaleTabsToFolder_(args[0]);
        });

    this.addSidebarListener_(
        'moveTabToTopRequested', (...args: unknown[]) => {
          this.moveTabToTop_(args[0] as string);
        });

    this.addSidebarListener_(
        'tabMovedToTop', (...args: unknown[]) => {
          const tabIds = Array.isArray(args[0]) &&
                  args[0].every(id => typeof id === 'string') ?
              args[0] as string[] : [];
          const primaryTabId = typeof args[1] === 'string' ? args[1] : '';
          this.applyTabMovedToTop_(tabIds, primaryTabId);
        });

    this.addSidebarListener_(
        'folderContextMenuCommand', (...args: unknown[]) => {
          this.handleFolderContextMenuCommand_(
              args[0] as string, args[1] as string);
        });

    this.addSidebarListener_('updateStateChanged', (...args: unknown[]) => {
      this.updateState_ = args[0] as UpdateStateData;
    });

    // Listen for folder actions from child components.
    this.addEventListener('folder-action', ((e: CustomEvent<FolderAction>) => {
      this.handleFolderAction_(e.detail);
    }) as EventListener);

    this.addEventListener('contextmenu', (e: MouseEvent) => {
      e.preventDefault();
      sendNative('showSidebarContextMenu', e.screenX, e.screenY);
    });

    sendNative('getInitialState');
    sendNative('requestUpdateState');

    window.addEventListener('mouseout', this.boundWindowMouseOut_);
    window.addEventListener('blur', this.boundWindowBlur_);
    document.addEventListener('visibilitychange', this.boundVisibilityChange_);
  }

  override disconnectedCallback() {
    ++this.classificationGeneration_;
    this.classificationInFlight_ = false;
    super.disconnectedCallback?.();
    this.clearTabScrollbarHoverTimeout_();
    this.clearToastTimer_();
    for (const handle of this.listenerHandles_) {
      removeListener(handle);
    }
    this.listenerHandles_ = [];
    window.removeEventListener('mouseout', this.boundWindowMouseOut_);
    window.removeEventListener('blur', this.boundWindowBlur_);
    document.removeEventListener(
        'visibilitychange', this.boundVisibilityChange_);
  }

  override updated(changedProperties: Map<PropertyKey, unknown>) {
    this.updateTabScrollbar_();
    if (!this.foldersLoaded_ ||
        !changedProperties.has('folderModelVersion_')) {
      return;
    }

    const staleFolder =
        this.folderModel_.findFolderByName(STALE_TABS_FOLDER_NAME);
    const staleTabIds = staleFolder ?
        this.folderModel_.getMatchedTabs(staleFolder.id, this.unpinnedTabs_)
            .map(tab => tab.tabId) :
        [];
    sendNative('setStaleTabIds', staleTabIds);
  }

  /**
   * Load folder data from C++ and reconcile with current tabs.
   */
  private async initFolders_() {
    await this.reloadFolders_();
  }

  private async reloadFolders_(topFolderId?: string) {
    const generation = ++this.folderLoadGeneration_;
    try {
      const json = await loadFolders();
      if (generation !== this.folderLoadGeneration_) return false;
      const model = new FolderModel();
      if (json && !model.loadFromJson(json)) return false;
      this.folderBaseJson_ = json;
      this.folderModel_ = model;
      this.folderModel_.reconcile(this.unpinnedTabs_, topFolderId);
      this.expandPendingActiveTabFolder_();
      this.foldersLoaded_ = true;
      this.folderModelVersion_++;
      return true;
    } catch (e) {
      console.error('DaoSidebarApp: failed to load folders', e);
      return false;
    }
  }

  /** Save only explicit edits, never a window's initial/reloaded projection. */
  private saveFolders_(invalidateClassification = true) {
    if (invalidateClassification) ++this.folderEditVersion_;
    const json = this.folderModel_.toJson();
    ++this.folderLoadGeneration_;
    saveFolders(json, this.folderBaseJson_);
    this.folderBaseJson_ = json;
    this.folderModelVersion_++;
  }

  private async classifyTabs_(tabIds?: string[]) {
    if (this.classificationInFlight_ || !this.foldersLoaded_) return;
    this.classificationInFlight_ = true;
    const generation = ++this.classificationGeneration_;
    const live = () => this.isConnected && generation === this.classificationGeneration_;
    try {
      if (!await this.reloadFolders_()) throw new Error('Folders changed');
      if (!live()) return;
      const selected = tabIds === undefined ? null : new Set(tabIds);
      const tabs = getClassificationTabs(this.folderModel_, this.unpinnedTabs_)
          .filter(tab => selected === null || selected.has(tab.tabId))
          .map(tab => ({...tab}));
      if (!tabs.length) {
        sendNative('showClassificationToast', 'empty');
        return;
      }
      const order = getClassificationTabs(this.folderModel_, this.unpinnedTabs_)
          .map(tab => tab.tabId);
      const folders = this.folderModel_.getFolders().map(({id, name}) => ({id, name}));
      const editVersion = this.folderEditVersion_;
      const result = await sendNativeAsync<{ok: boolean; groups?: unknown}>(
          'classifyTabs', tabs.map(({tabId, url}) => ({tabId, url})), folders);
      if (!live()) return;
      if (!result?.ok) throw new Error('Classification failed');
      if (!await this.reloadFolders_()) throw new Error('Folders changed');
      if (!live()) return;
      if (editVersion !== this.folderEditVersion_) throw new Error('Folders changed');
      const currentOrder = getClassificationTabs(this.folderModel_, this.unpinnedTabs_)
          .map(tab => tab.tabId).filter(id => order.includes(id));
      const survivingOrder = order.filter(id => currentOrder.includes(id));
      if (JSON.stringify(currentOrder) !== JSON.stringify(survivingOrder)) {
        throw new Error('Tab order changed');
      }
      // Apply to a copy: failed validation or disk writes never change the UI.
      const model = new FolderModel();
      model.loadFromJson(this.folderModel_.toJson());
      const moved = applyTabClassification(
          model, this.unpinnedTabs_, tabs, folders, result.groups);
      if (!moved) {
        sendNative('showClassificationToast', 'changed');
        return;
      }
      const saved = await sendNativeAsync<boolean>(
          'saveClassifiedFolders', model.toJson(), this.folderBaseJson_,
          tabs.filter(tab => model.findTabFolder(tab) !==
              this.folderModel_.findTabFolder(tab)).map(tab => tab.tabId));
      if (!live()) return;
      if (!saved) throw new Error('Folders changed');
      await this.reloadFolders_();
      if (live()) sendNative('showClassificationToast', 'done');
    } catch (error) {
      if (live()) {
        sendNative('showClassificationToast',
            error instanceof Error && error.message.includes('changed') ?
                'changed' : 'failed');
      }
    } finally {
      if (generation === this.classificationGeneration_) this.classificationInFlight_ = false;
    }
  }

  private expandFolderForActiveTab_(activeTabId: string): boolean {
    const activeTab =
        this.unpinnedTabs_.find(tab => tab.tabId === activeTabId);
    if (!activeTab) {
      return false;
    }

    const folderId = this.folderModel_.findTabFolder(activeTab);
    const folder = this.folderModel_.getFolders().find(
        candidate => candidate.id === folderId);
    if (!folder?.collapsed) {
      return false;
    }

    this.folderModel_.toggleCollapse(folder.id);
    return true;
  }

  private expandPendingActiveTabFolder_(): boolean {
    const activeTabId = this.pendingActiveFolderTabId_;
    this.pendingActiveFolderTabId_ = '';
    if (!activeTabId || activeTabId !== this.activeTabId_ ||
        !this.expandFolderForActiveTab_(activeTabId)) {
      return false;
    }

    this.autoScrollTabId_ = activeTabId;
    this.autoScrollToken_++;
    return true;
  }

  /**
   * Handle folder actions dispatched from child components.
   */
  private handleFolderAction_(detail: FolderAction) {
    if (!this.foldersLoaded_) return;
    switch (detail.action) {
      case 'toggleCollapse':
        this.folderModel_.toggleCollapse(detail.folderId);
        this.saveFolders_();
        break;

      case 'rename':
        this.folderModel_.renameFolder(detail.folderId, detail.name);
        this.saveFolders_();
        break;

      case 'unfolder':
        if (this.folderModel_.unfolder(detail.folderId)) {
          this.saveFolders_();
        }
        break;

      case 'tabDrop':
        this.handleTabDropOnFolder_(detail.folderId, detail.dragData);
        break;

      case 'removeFromFolder': {
        const idx = detail.toModelIndex;
        const tab = this.findUnpinnedTabById_(detail.tabId);
        if (!tab) break;
        this.folderModel_.removeTabFromFolder(
            tab, detail.folderId,
            idx !== undefined && idx >= 0 ? idx : undefined);
        this.saveFolders_();
        break;
      }

      case 'childReorder':
        this.handleChildReorder_(
            detail.folderId, detail.dragData, detail.dropIndex);
        break;

      case 'reorderModel':
        this.handleModelReorder_(detail.tabId, detail.toModelIndex);
        break;

      case 'reorderFolder':
        this.handleFolderReorder_(detail.folderId, detail.toModelIndex);
        break;
    }
  }

  /**
   * Handle a tab being dropped onto a folder.
   * Parses the drag data, finds the tab, and moves it into the folder.
   */
  private handleTabDropOnFolder_(folderId: string, dragData: string) {
    const tab = this.resolveTabFromDrag_(dragData);
    if (!tab) return;

    const sourceFolderId = this.folderModel_.findTabFolder(tab);
    this.folderModel_.moveTabToFolder(tab, folderId, sourceFolderId || undefined);
    this.saveFolders_();
  }

  /**
   * Handle reordering a folder in the model's top-level items.
   */
  private handleFolderReorder_(folderId: string, toModelIndex: number) {
    const items = this.folderModel_.getOrderedItems();
    const fromIndex = items.findIndex(
        item => item.type === 'folder' && item.id === folderId);
    if (fromIndex === -1) return;
    if (fromIndex === toModelIndex) return;

    this.folderModel_.reorder(fromIndex, toModelIndex);
    this.saveFolders_();
  }

  /**
   * Handle reordering a loose tab in the model's top-level items.
   */
  private handleModelReorder_(tabId: string, toModelIndex: number) {
    const tab = this.findUnpinnedTabById_(tabId);
    if (!tab) return;
    const items = this.folderModel_.getOrderedItems();
    const fromIndex = items.findIndex(
        item => item.type === 'tab' &&
            ((item.tabId && item.tabId === tab.tabId) ||
             (!item.tabId && item.url === tab.url && item.title === tab.title)));
    if (fromIndex === -1) return;
    if (fromIndex === toModelIndex) return;

    this.folderModel_.reorder(fromIndex, toModelIndex);
    this.saveFolders_();
  }

  private moveTabToTop_(tabId: string) {
    if (!this.foldersLoaded_) return;
    const tab = this.findUnpinnedTabById_(tabId);
    if (!tab) return;

    const folderId = this.folderModel_.findTabFolder(tab);
    if (folderId) {
      const folder = this.folderModel_.getFolders().find(f => f.id === folderId)!;
      const fromIndex = folder.children.findIndex(child => child.tabId === tabId);
      if (fromIndex <= 0) return;
      this.folderModel_.reorderWithinFolder(folderId, fromIndex, 0);
      this.saveFolders_();
      return;
    }

    // Match the existing split-run ordering used by FolderModel and the list.
    let first = this.unpinnedTabs_.indexOf(tab);
    let end = first + 1;
    if (tab.isInSplit) {
      while (first > 0 && this.unpinnedTabs_[first - 1]!.isInSplit) first--;
      while (end < this.unpinnedTabs_.length &&
             this.unpinnedTabs_[end]!.isInSplit) end++;
    }
    const tabs = this.unpinnedTabs_.slice(first, end);
    const items = this.folderModel_.getOrderedItems();
    const refs = tabs.flatMap(member => items.filter(
        item => item.type === 'tab' && item.tabId === member.tabId));
    if (refs.every((ref, index) => items[index] === ref)) return;
    for (const ref of refs.reverse()) {
      this.folderModel_.reorder(items.indexOf(ref), 0);
    }
    this.saveFolders_();
    sendNative('moveTab', tabs[0]!.index, this.unpinnedTabs_[0]!.index);
  }

  /**
   * Synchronize the in-memory folder order after C++ moves an existing tab to
   * the top (e.g., Cmd+T switching to an open tab) without re-sending native
   * move/save commands.
   */
  private applyTabMovedToTop_(tabIds: string[], primaryTabId: string) {
    if (!this.foldersLoaded_ || !primaryTabId) return;
    const primary = this.findUnpinnedTabById_(primaryTabId);
    if (!primary) return;

    const folderId = this.folderModel_.findTabFolder(primary);
    let changed = false;
    if (folderId) {
      const folder =
          this.folderModel_.getFolders().find(f => f.id === folderId)!;
      if (folder.collapsed) {
        this.folderModel_.toggleCollapse(folderId);
        changed = true;
      }
      const fromIndex =
          folder.children.findIndex(child => child.tabId === primaryTabId);
      if (fromIndex > 0) {
        this.folderModel_.reorderWithinFolder(folderId, fromIndex, 0);
        changed = true;
      }
    } else {
      const orderedIds = tabIds.length ? tabIds : [primaryTabId];
      const items = this.folderModel_.getOrderedItems();
      const refs = orderedIds.flatMap(id => items.filter(
          item => item.type === 'tab' && item.tabId === id));
      if (refs.length > 0 &&
          !refs.every((ref, index) => items[index] === ref)) {
        for (const ref of [...refs].reverse()) {
          this.folderModel_.reorder(items.indexOf(ref), 0);
        }
        changed = true;
      }
    }

    if (changed) {
      ++this.folderEditVersion_;
      this.folderModelVersion_++;
    }
    this.autoScrollTabId_ = primaryTabId;
    this.autoScrollToken_++;
  }

  /**
   * Handle reordering a tab within a folder's children.
   */
  private handleChildReorder_(
      folderId: string, dragData: string, dropIndex: number) {
    const tab = this.resolveTabFromDrag_(dragData);
    if (!tab) return;

    const folder = this.folderModel_.getFolders().find(
        f => f.id === folderId);
    if (!folder || dropIndex < 0) return;

    // The drop indicator counts local children; storage includes other windows.
    const target = this.folderModel_.getMatchedTabs(
        folderId, this.unpinnedTabs_)[dropIndex];
    dropIndex = target ? folder.children.findIndex(
        c => (c.tabId && c.tabId === target.tabId) ||
            (!c.tabId && c.url === target.url && c.title === target.title)) :
        folder.children.length;
    if (dropIndex < 0) return;

    const sourceFolderId = this.folderModel_.findTabFolder(tab);

    if (sourceFolderId === folderId) {
      const fromChildIndex = folder.children.findIndex(
          c => (c.tabId && c.tabId === tab.tabId) ||
              (!c.tabId && c.url === tab.url && c.title === tab.title));
      if (fromChildIndex !== -1 && fromChildIndex !== dropIndex) {
        this.folderModel_.reorderWithinFolder(
            folderId, fromChildIndex, dropIndex);
        this.saveFolders_();
      }
    } else {
      this.folderModel_.moveTabToFolder(tab, folderId, sourceFolderId || undefined);
      const currentIdx = folder.children.length - 1;
      if (currentIdx !== dropIndex && dropIndex >= 0) {
        this.folderModel_.reorderWithinFolder(
            folderId, currentIdx, dropIndex);
      }
      this.saveFolders_();
    }
  }

  /**
   * Parse drag data and resolve to an unpinned tab.
   */
  private resolveTabFromDrag_(dragData: string): TabData | null {
    const parsed = parseTabDragData(dragData);
    if (!parsed || parsed.sessionId !== this.sessionId_) return null;
    return this.unpinnedTabs_.find(tab => parsed.tabId ?
        tab.tabId === parsed.tabId : tab.index === parsed.tabIndex) || null;
  }

  private findUnpinnedTabById_(tabId: string): TabData | null {
    return this.unpinnedTabs_.find(t => t.tabId === tabId) || null;
  }

  private getStaleTabs_(
      expirationHours: number, nowMs: number = Date.now()): TabData[] {
    const threshold = nowMs - expirationHours * HOUR_MS;
    return this.unpinnedTabs_.filter(tab =>
      !tab.isActive &&
      !tab.isPinned &&
      !tab.isAudible &&
      !tab.isMuted &&
      !tab.isAgentLocked &&
      typeof tab.lastActiveTimeMs === 'number' &&
      tab.lastActiveTimeMs < threshold);
  }

  private normalizeStaleTabExpirationHours_(value: unknown): number {
    return typeof value === 'number' && Number.isInteger(value) &&
            value >= MIN_STALE_TAB_EXPIRATION_HOURS &&
            value <= MAX_STALE_TAB_EXPIRATION_HOURS ?
        value :
        DEFAULT_STALE_TAB_EXPIRATION_HOURS;
  }

  private moveStaleTabsToFolder_(expirationHoursValue: unknown) {
    if (!this.foldersLoaded_) {
      return;
    }

    const expirationHours =
        this.normalizeStaleTabExpirationHours_(expirationHoursValue);
    const staleTabs = this.getStaleTabs_(expirationHours);
    if (staleTabs.length === 0) {
      this.showToast_(getLocalizedString(NO_NEW_STALE_TABS_ARCHIVED_TOAST_KEY));
      return;
    }

    this.folderModel_.reconcile(this.unpinnedTabs_);
    const existingFolder =
        this.folderModel_.findFolderByName(STALE_TABS_FOLDER_NAME);
    const tabsToMove = existingFolder ?
        staleTabs.filter(tab =>
          this.folderModel_.findTabFolder(tab) !== existingFolder.id) :
        staleTabs;
    if (tabsToMove.length === 0) {
      this.showToast_(getLocalizedString(NO_NEW_STALE_TABS_ARCHIVED_TOAST_KEY));
      return;
    }

    const folder = existingFolder ??
        this.folderModel_.findOrCreateFolderByName(STALE_TABS_FOLDER_NAME);
    this.folderModel_.moveTabsToFolder(tabsToMove, folder.id);
    this.saveFolders_();
    this.showToast_(getLocalizedString(STALE_TABS_ARCHIVED_TOAST_KEY));
  }

  private handleFolderContextMenuCommand_(folderId: string, command: string) {
    if (!folderId) {
      return;
    }

    if (command === 'rename') {
      const tabList = this.shadowRoot!.querySelector('dao-tab-list') as
          HTMLElement & {startFolderRename: (folderId: string) => void} | null;
      tabList?.startFolderRename(folderId);
      return;
    }

    if (command === 'unfolder') {
      this.handleFolderAction_({action: 'unfolder', folderId});
      return;
    }

    if (command === 'delete') {
      if (this.folderModel_.getFolders().some(folder => folder.id === folderId)) {
        sendNative('showDeleteFolderDialog', folderId);
      }
      return;
    }

    if (command === 'deleteConfirmed') {
      this.deleteFolder_(folderId);
    }
  }

  private deleteFolder_(folderId: string) {
    const folder = this.folderModel_.getFolders().find(
        item => item.id === folderId);
    if (!folder) {
      return;
    }

    const tabs = this.folderModel_.getMatchedTabs(folderId, this.unpinnedTabs_);
    if (tabs.length > 0) {
      this.pendingFolderDeletion_ = {
        folderId,
        tabIds: new Set(tabs.map(tab => tab.tabId)),
      };
      sendNative('closeTabsById', tabs.map(tab => tab.tabId));
      return;
    }

    if (folder.children.length > 0 ||
        !this.folderModel_.deleteFolder(folderId)) {
      return;
    }
    this.saveFolders_();
  }

  private completePendingFolderDeletion_(): boolean {
    const pending = this.pendingFolderDeletion_;
    if (!pending) {
      return false;
    }

    const openTabIds = new Set(this.unpinnedTabs_.map(tab => tab.tabId));
    if ([...pending.tabIds].some(tabId => openTabIds.has(tabId))) {
      const folderExists = this.folderModel_.getFolders().some(
          folder => folder.id === pending.folderId);
      if (!folderExists) {
        this.pendingFolderDeletion_ = null;
      }
      return false;
    }

    const folderExists = this.folderModel_.getFolders().some(
        folder => folder.id === pending.folderId);
    if (!folderExists) {
      // Another window may already have removed this folder.
      this.pendingFolderDeletion_ = null;
      return true;
    }

    // A tab added to the folder while a beforeunload dialog was open was not
    // part of the confirmed deletion. Keep the folder instead of deleting it
    // out from under that tab.
    if (this.folderModel_.getMatchedTabs(
            pending.folderId, this.unpinnedTabs_).length > 0) {
      this.pendingFolderDeletion_ = null;
      return false;
    }

    this.pendingFolderDeletion_ = null;
    this.folderModel_.forgetTabs([...pending.tabIds]);
    const folder = this.folderModel_.getFolders().find(
        item => item.id === pending.folderId);
    return folder?.children.length === 0 &&
        this.folderModel_.deleteFolder(pending.folderId);
  }

  private onTabSectionScroll_ = () => {
    this.showTabScrollbar_();
  };

  private onTabSectionPointerEnter_ = () => {
    this.showTabScrollbar_();
  };

  private onTabSectionPointerMove_ = () => {
    this.showTabScrollbar_();
  };

  private onTabSectionPointerLeave_ = () => {
    this.hideTabScrollbar_();
  };

  private showTabScrollbar_() {
    if (!this.tabScrollbarHovered_) {
      this.tabScrollbarHovered_ = true;
    }
    this.updateTabScrollbar_();
    this.armTabScrollbarHoverTimeout_();
  }

  private hideTabScrollbar_() {
    this.clearTabScrollbarHoverTimeout_();
    if (this.tabScrollbarHovered_) {
      this.tabScrollbarHovered_ = false;
    }
  }

  private addSidebarListener_(
      event: string, callback: (...args: unknown[]) => void) {
    this.listenerHandles_.push(addListener(event, callback));
  }

  private clearPointerState_() {
    this.hideTabScrollbar_();
    window.dispatchEvent(new CustomEvent(SIDEBAR_POINTER_EXITED_EVENT));
  }

  private armTabScrollbarHoverTimeout_() {
    this.clearTabScrollbarHoverTimeout_();
    this.tabScrollbarHoverTimeout_ = window.setTimeout(() => {
      this.tabScrollbarHoverTimeout_ = null;
      this.hideTabScrollbar_();
    }, TAB_SCROLLBAR_STALE_HOVER_MS);
  }

  private clearTabScrollbarHoverTimeout_() {
    if (this.tabScrollbarHoverTimeout_ === null) return;
    window.clearTimeout(this.tabScrollbarHoverTimeout_);
    this.tabScrollbarHoverTimeout_ = null;
  }

  private showToast_(text: string, duration = TOAST_VISIBLE_MS) {
    this.toastText_ = text;
    this.toastVisible_ = true;
    this.clearToastTimer_();
    this.toastTimer_ = window.setTimeout(() => {
      this.toastTimer_ = null;
      this.toastVisible_ = false;
    }, duration);
  }

  private clearToastTimer_() {
    if (this.toastTimer_ === null) return;
    window.clearTimeout(this.toastTimer_);
    this.toastTimer_ = null;
  }

  private getTabScrollbarThumbStyle_(): string {
    return `height: ${this.tabScrollbarThumbHeight_}px; ` +
        `transform: translateY(${this.tabScrollbarThumbTop_}px);`;
  }

  private updateTabScrollbar_() {
    const scroller = this.shadowRoot?.querySelector('.tab-section') as
        HTMLElement | null;
    if (!scroller) return;

    const clientHeight = scroller.clientHeight;
    const scrollHeight = scroller.scrollHeight;
    const scrollRange = scrollHeight - clientHeight;
    const visible = clientHeight > 0 && scrollRange > 1;

    let thumbTop = 0;
    let thumbHeight = 0;
    if (visible) {
      const trackHeight = Math.max(0, clientHeight - 8);
      thumbHeight = Math.min(
          trackHeight,
          Math.max(18, Math.round(trackHeight * clientHeight / scrollHeight)));
      const maxThumbTop = Math.max(0, trackHeight - thumbHeight);
      thumbTop = Math.round(scroller.scrollTop / scrollRange * maxThumbTop);
    }

    if (this.tabScrollbarVisible_ !== visible ||
        this.tabScrollbarThumbTop_ !== thumbTop ||
        this.tabScrollbarThumbHeight_ !== thumbHeight) {
      this.tabScrollbarVisible_ = visible;
      this.tabScrollbarThumbTop_ = thumbTop;
      this.tabScrollbarThumbHeight_ = thumbHeight;
    }
  }

  private focusNewTab_() {
    this.shadowRoot?.querySelector<HTMLElement>('dao-new-tab-button')
        ?.focus({preventScroll: true});
  }

  override render() {
    return html`
      <div class="sidebar-content">
        ${this.pinnedItems_.length > 0 ? html`
          <dao-pinned-tabs-grid
            .items=${this.pinnedItems_}
            .sessionId=${this.sessionId_}>
          </dao-pinned-tabs-grid>
        ` : this.pinnedTabs_.length > 0 ? html`
          <dao-favorites-view
            .tabs=${this.pinnedTabs_}>
          </dao-favorites-view>
        ` : ''}

        <dao-agent-spaces @focus-new-tab=${this.focusNewTab_}></dao-agent-spaces>

        <dao-new-tab-button ?highlighted=${this.newTabHighlighted_}></dao-new-tab-button>

        <div class="tab-section-shell"
             @pointerenter=${this.onTabSectionPointerEnter_}
             @pointermove=${this.onTabSectionPointerMove_}
             @pointerleave=${this.onTabSectionPointerLeave_}>
          <div class="tab-section" @scroll=${this.onTabSectionScroll_}
               @pointerenter=${this.onTabSectionPointerEnter_}>
            <dao-sidebar-section sectionTitle="Today">
              <dao-tab-list
                .tabs=${this.newTabHighlighted_ ? this.unpinnedTabs_.map(t => ({...t, isActive: false})) : this.unpinnedTabs_}
                .sessionId=${this.sessionId_}
                .folderModel=${this.foldersLoaded_ ? this.folderModel_ : null}
                .folderModelVersion=${this.folderModelVersion_}
                .autoScrollTabId=${this.autoScrollTabId_}
                .autoScrollToken=${this.autoScrollToken_}>
              </dao-tab-list>
            </dao-sidebar-section>
          </div>
          <div class="tab-scrollbar ${this.tabScrollbarVisible_ ? 'visible' : ''} ${this.tabScrollbarHovered_ ? 'hovered' : ''}">
            <div class="tab-scrollbar-thumb"
                 style="${this.getTabScrollbarThumbStyle_()}"></div>
          </div>
        </div>

        <dao-media-control></dao-media-control>

        ${this.classificationInFlight_ ? html`
          <div class="classification-status" role="status" aria-live="polite">
            <span class="classification-spinner" aria-hidden="true"></span>
            ${getLocalizedString('daoClassifyTabsStarted')}
          </div>
        ` : nothing}

        <dao-download-button>
          <div class="toolbar-end-actions" slot="toolbar-end">
            <dao-update-button .updateState=${this.updateState_}></dao-update-button>
            <div class="plus-menu-container">
              ${this.showPlusMenu_ ? html`
                <div class="plus-menu">
                  <button class="plus-menu-item" @click=${this.onNewTab_}>
                    <svg width="14" height="14" viewBox="0 0 24 24" fill="none"
                         stroke="currentColor" stroke-width="2"
                         stroke-linecap="round" stroke-linejoin="round">
                      <line x1="12" y1="5" x2="12" y2="19"></line>
                      <line x1="5" y1="12" x2="19" y2="12"></line>
                    </svg>
                    New Tab
                  </button>
                  <button class="plus-menu-item" @click=${this.onNewFolder_}>
                    <svg width="14" height="14" viewBox="0 0 24 24" fill="none"
                         stroke="currentColor" stroke-width="2"
                         stroke-linecap="round" stroke-linejoin="round">
                      <path d="M22 19a2 2 0 0 1-2 2H4a2 2 0 0 1-2-2V5a2 2 0 0 1 2-2h5l2 3h9a2 2 0 0 1 2 2z"></path>
                    </svg>
                    New Folder
                  </button>
                </div>
              ` : nothing}
              <button class="plus-btn" @click=${this.onPlusClick_}>
                <svg width="14" height="14" viewBox="0 0 24 24" fill="none"
                     stroke="currentColor" stroke-width="2"
                     stroke-linecap="round" stroke-linejoin="round">
                  <line x1="12" y1="5" x2="12" y2="19"></line>
                  <line x1="5" y1="12" x2="19" y2="12"></line>
                </svg>
              </button>
            </div>
          </div>
        </dao-download-button>
        ${this.toastVisible_ ? html`
          <div class="dao-sidebar-toast" role="status" aria-live="polite">
            ${this.toastText_}
          </div>
        ` : nothing}
      </div>
    `;
  }

  private onPlusClick_(e: Event) {
    e.stopPropagation();
    if (this.showPlusMenu_) {
      this.closePlusMenu_();
    } else {
      this.showPlusMenu_ = true;
      this.boundClosePlusMenu_ = (me: MouseEvent) => {
        // Close if click is outside the menu container.
        const container = this.shadowRoot!.querySelector('.plus-menu-container');
        if (container && !container.contains(me.target as Node)) {
          this.closePlusMenu_();
        }
      };
      setTimeout(() => {
        document.addEventListener('click', this.boundClosePlusMenu_!);
      }, 0);
    }
  }

  private closePlusMenu_() {
    this.showPlusMenu_ = false;
    if (this.boundClosePlusMenu_) {
      document.removeEventListener('click', this.boundClosePlusMenu_);
      this.boundClosePlusMenu_ = null;
    }
  }

  private onNewTab_(e: Event) {
    e.stopPropagation();
    this.closePlusMenu_();
    sendNative('showCommandBarForNewTab');
  }

  private async onNewFolder_(e: Event) {
    e.stopPropagation();
    this.closePlusMenu_();
    if (!this.foldersLoaded_) return;
    const folder = this.folderModel_.addFolder('Untitled');
    this.saveFolders_();

    await this.updateComplete;
    const tabList = this.shadowRoot!.querySelector('dao-tab-list') as
        HTMLElement & {startFolderRename: (id: string) => void} | null;
    if (tabList) {
      tabList.startFolderRename(folder.id);
    }
  }
}

customElements.define('dao-sidebar-app', DaoSidebarApp);
