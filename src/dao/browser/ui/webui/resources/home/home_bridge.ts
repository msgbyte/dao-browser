// Copyright 2026 Dao Browser Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

export interface HomeConnectorSnapshot {
  id: string;
  origins: string[];
  granted: boolean;
}

export interface HomeSnapshot {
  hasProject: boolean;
  selectionDocumentId: string;
  revision: string;
  entry: string;
  connectors: HomeConnectorSnapshot[];
}

export interface HomeOperationError {
  error: string;
  code: string;
}

export interface HomeVersion {
  id: string;
  parent: string;
  restoredFrom: string;
  summary: string;
  kind: string;
  createdAtMs: number;
  changedFiles: string[];
}

export interface HomeSinglePermissionRequest {
  kind: 'single';
  id: string;
  draftId: string;
  baseRevision: string;
  connectorId: string;
  origins: string[];
  paths: string[];
  capabilities: string[];
  mode: 'read';
  previousLimits?: HomeResourceLimits;
  requestedLimits: HomeResourceLimits;
}

export interface HomeResourceLimits {
  maxResultBytes: number;
  maxItemsPerConnector: number;
}

export interface HomePermissionBatchItem {
  connectorId: string;
  label: string;
  origins: string[];
  paths: string[];
  capabilities: string[];
  mode: 'read';
  previousLimits?: HomeResourceLimits;
  requestedLimits: HomeResourceLimits;
  authenticationMayBeRequired: boolean;
}

export interface HomePermissionBatchRequest {
  kind: 'batch'|'external-batch';
  id: string;
  draftId: string;
  baseRevision: string;
  items: HomePermissionBatchItem[];
}

export type HomePermissionRequest =
    HomeSinglePermissionRequest|HomePermissionBatchRequest;

export interface WebUiListener {
  eventName: string;
  uid: number;
}

let callbackId = 0;
let listenerId = 0;
const listeners:
    Record<string, Record<number, (...args: unknown[]) => void>> = {};

function webUIListenerCallback(event: string, ...args: unknown[]): void {
  for (const listener of Object.values(listeners[event] ?? {})) {
    listener(...args);
  }
}

(window as unknown as {
  cr?: {webUIListenerCallback: typeof webUIListenerCallback};
}).cr = {webUIListenerCallback};

export function addListener(
    eventName: string,
    listener: (...args: unknown[]) => void): WebUiListener {
  listeners[eventName] ||= {};
  const uid = ++listenerId;
  listeners[eventName]![uid] = listener;
  return {eventName, uid};
}

export function removeListener(listener: WebUiListener): void {
  delete listeners[listener.eventName]?.[listener.uid];
}

function sendAsync<T>(method: string, ...args: unknown[]): Promise<T> {
  return new Promise(resolve => {
    const eventName = `${method}_${++callbackId}`;
    const listener = addListener(eventName, result => {
      removeListener(listener);
      resolve(result as T);
    });
    chrome.send(method, [eventName, ...args]);
  });
}

export function getHomeSnapshot(): Promise<HomeSnapshot> {
  return sendAsync<HomeSnapshot>('getHomeSnapshot');
}

export function getHomeExternalSession(): Promise<{
  client: string;
  generation: number;
  published?: boolean;
}|null> {
  return sendAsync('getHomeExternalSession');
}

export function getHomeSessionActive(): Promise<boolean> {
  return sendAsync('getHomeSessionActive');
}

export function getHomeExternalEditor(): Promise<{client: string}|null> {
  return sendAsync('getHomeExternalEditor');
}

export function stopHomeExternalEditor(): void {
  chrome.send('stopHomeExternalEditor');
}

export function notifyHomeExternalSessionReady(generation: number): void {
  chrome.send('homeExternalSessionReady', [generation]);
}

export function stopHomeExternalSession(): void {
  chrome.send('stopHomeExternalSession');
}

export function getHomeVersions(): Promise<HomeVersion[]> {
  return sendAsync<HomeVersion[]>('getHomeVersions');
}

export function getHomeFiles(revision: string): Promise<string[]> {
  return sendAsync<string[]>('getHomeFiles', revision);
}

export function readHomeFile(
    revision: string, path: string): Promise<string> {
  return sendAsync<string>('readHomeFile', revision, path);
}

export function getHomePermission(): Promise<HomePermissionRequest|null> {
  return sendAsync<HomePermissionRequest|null>('getHomePermission');
}

export function approveHomePermission(
    requestId: string, selectedIds?: string[]): Promise<unknown> {
  return selectedIds ? sendAsync('approveHomePermission', requestId, selectedIds) :
                       sendAsync('approveHomePermission', requestId);
}

export function cancelHomePermission(requestId: string): Promise<boolean> {
  return sendAsync<boolean>('cancelHomePermission', requestId);
}

export function resolveHomeBootstrapPermission(
    requestId: string, selectedConnectorIds: string[]): Promise<unknown> {
  return sendAsync(
      'resolveHomeBootstrapPermission', requestId, selectedConnectorIds);
}

export function openHomeAgent(mode: 'edit', revision: string): void;
export function openHomeAgent(mode: 'create'|'history'|'repair'): void;
export function openHomeAgent(mode: string, revision?: string): void {
  chrome.send('openHomeAgent', revision === undefined ? [mode] : [mode, revision]);
}

export function rollbackHome(
    baseRevision: string, targetRevision: string):
    Promise<HomeSnapshot|HomeOperationError> {
  return sendAsync<HomeSnapshot|HomeOperationError>(
      'rollbackHome', baseRevision, targetRevision);
}

export function resetHome(
    baseRevision: string): Promise<HomeSnapshot|HomeOperationError> {
  return sendAsync<HomeSnapshot|HomeOperationError>('resetHome', baseRevision);
}

export function revokeHomeConnector(
    baseRevision: string, connectorId: string):
    Promise<HomeSnapshot|HomeOperationError> {
  return sendAsync<HomeSnapshot|HomeOperationError>(
      'revokeHomeConnector', baseRevision, connectorId);
}

export function exportHome(
    currentOnly: boolean): Promise<string|HomeOperationError> {
  return sendAsync<string|HomeOperationError>('exportHome', currentOnly);
}

export function importHome(
    baseRevision: string, packageJson: string):
    Promise<HomeSnapshot|HomeOperationError> {
  return sendAsync<HomeSnapshot|HomeOperationError>(
      'importHome', baseRevision, packageJson);
}

export function startHomeConnector(
    revision: string, connectorId: string, input: unknown, fresh: boolean|'cache-only' = false): Promise<unknown> {
  return sendAsync('startHomeConnector', revision, connectorId, input, fresh);
}

export function startHomeDraftConnector(
    draftId: string, connectorId: string, input: unknown, fresh: boolean|'cache-only' = false): Promise<unknown> {
  return sendAsync('startHomeDraftConnector', draftId, connectorId, input, fresh);
}

export function callHomeConnectorPage(
    executionId: string, operation: string, args: unknown[]): Promise<unknown> {
  return sendAsync('callHomeConnectorPage', executionId, operation, args);
}

export function cancelHomeConnector(executionId: string): void {
  chrome.send('cancelHomeConnector', [executionId]);
}

export function finishHomeConnector(
    executionId: string, result: unknown): Promise<unknown> {
  return sendAsync('finishHomeConnector', executionId, result);
}

export function resolveHomeMedia(handle: string, draftId = '', checkOnly = false): Promise<unknown> {
  return sendAsync('resolveHomeMedia', handle, draftId, checkOnly);
}

export function completeHomeAgentConnector(
    requestId: string, result: unknown): void {
  chrome.send('completeHomeAgentConnector', [requestId, result]);
}

export function notifyHomeAgentPreviewLoaded(
    requestId: string, ready = true,
    sourceReads?: {succeeded: number; failed: number}): void {
  chrome.send('notifyHomeAgentPreviewLoaded',
              sourceReads ? [requestId, ready, sourceReads] : [requestId, ready]);
}

export function recordHomeRuntimeError(
    revision: string, kind: 'error'|'unhandled_rejection'): void {
  chrome.send('recordHomeRuntimeError', [revision, kind]);
}

export function cancelHomeSession(): void {
  chrome.send('cancelHomeSession');
}

export function resolveHomeScreenshot(requestId: string, share: boolean): void {
  chrome.send('resolveHomeScreenshot', [requestId, share]);
}

export function setHomeSelection(revision: string, nodeId: string): void {
  chrome.send('setHomeSelection', [revision, nodeId]);
}

export function openHomeNavigation(url: string): void {
  chrome.send('openHomeNavigation', [url]);
}
