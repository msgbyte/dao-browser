// Copyright 2026 Dao Browser Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "dao/browser/automation/dao_page_tools.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

#include "base/base64.h"
#include "base/cancelable_callback.h"
#include "base/files/file.h"
#include "base/files/file_util.h"
#include "base/functional/callback_helpers.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/memory/raw_ref.h"
#include "base/memory/ref_counted.h"
#include "base/strings/strcat.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_split.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "base/uuid.h"
#include "build/build_config.h"
#include "chrome/common/chrome_isolated_world_ids.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/navigation_entry.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_contents_observer.h"
#include "dao/browser/ui/views/dao_tab_identity.h"
#include "net/base/mime_util.h"
#include "ui/events/event_constants.h"
#include "ui/events/keycodes/dom/dom_code.h"
#include "ui/events/keycodes/dom/keycode_converter.h"
#include "ui/events/keycodes/keyboard_code_conversion.h"

#if BUILDFLAG(IS_POSIX)
#include <sys/stat.h>
#endif

namespace dao {
namespace {

constexpr size_t kMaxPageTextBytes = 512 * 1024;
constexpr size_t kMaxUploadFiles = 20;
constexpr size_t kMaxInlineUploadBytes = 4 * 1024 * 1024;
constexpr int kMaxHighlightCleanupAttempts = 2;
constexpr base::TimeDelta kHighlightCleanupTimeout = base::Seconds(2);
constexpr base::TimeDelta kHighlightCleanupRetryDelay = base::Milliseconds(50);

constexpr char kCursorGeometryScript[] = R"js(
  function cursorClipParent(el) {
    const position = getComputedStyle(el).position;
    // Positioned descendants escape overflow ancestors before their containing
    // block. offsetParent also accounts for transforms and paint containment.
    if (position === 'fixed' || position === 'absolute') return el.offsetParent;
    return el.assignedSlot || el.parentElement || el.getRootNode().host;
  }
  function visibleCursorBounds(el) {
    if (!el) return null;
    const style = getComputedStyle(el);
    if (style.display === 'none' || style.visibility === 'hidden' ||
        style.visibility === 'collapse') return null;
    const rect = el === document.body || el === document.documentElement ?
        {left: 0, top: 0, right: innerWidth, bottom: innerHeight} :
        el.getBoundingClientRect();
    let left = Math.max(0, rect.left), top = Math.max(0, rect.top);
    let right = Math.min(innerWidth, rect.right);
    let bottom = Math.min(innerHeight, rect.bottom);
    for (let parent = cursorClipParent(el); parent;
         parent = cursorClipParent(parent)) {
      if (parent === document.documentElement) continue;
      const css = getComputedStyle(parent);
      const paint = /(?:^| )(paint|strict|content)(?: |$)/.test(css.contain);
      const clipX = paint || /^(auto|scroll|hidden|clip)$/.test(css.overflowX);
      const clipY = paint || /^(auto|scroll|hidden|clip)$/.test(css.overflowY);
      if (!clipX && !clipY) continue;
      const bounds = parent.getBoundingClientRect();
      const sx = parent.offsetWidth ? bounds.width / parent.offsetWidth : 1;
      const sy = parent.offsetHeight ? bounds.height / parent.offsetHeight : 1;
      const x = bounds.left + parent.clientLeft * sx;
      const y = bounds.top + parent.clientTop * sy;
      if (clipX) {
        left = Math.max(left, x);
        right = Math.min(right, x + parent.clientWidth * sx);
      }
      if (clipY) {
        top = Math.max(top, y);
        bottom = Math.min(bottom, y + parent.clientHeight * sy);
      }
    }
    return right > left && bottom > top ?
        {left, top, width: right - left, height: bottom - top} : null;
  }
)js";

std::string WithCursorGeometry(std::string_view script) {
  return "(function(){" + std::string(kCursorGeometryScript) + "return (" +
         std::string(script) + ")})()";
}

constexpr char kActionCursorScript[] = R"js(
(function(el) {
  const bounds = visibleCursorBounds(el);
  return bounds ? JSON.stringify({x: bounds.left + bounds.width / 2,
                                 y: bounds.top + bounds.height / 2}) : '';
})
)js";

// Observe synthetic actions in an isolated world so the supplied script runs
// unmodified. Capture geometry before page handlers can remove the element.
constexpr char kObserveScriptActions[] = R"js(
(function(id) {
  const key = Symbol.for('dao.scriptCursor');
  if (globalThis[key]) {
    // Concurrent scripts cannot reliably attribute events to either call.
    globalThis[key].cancel();
    return;
  }
  const controller = new AbortController();
  const options = {capture: true, passive: true, signal: controller.signal};
  let last = null;
  function record(event) {
    if (event.isTrusted) return;
    const target = event.composedPath()[0];
    if (!(target instanceof Element)) return;
    const bounds = visibleCursorBounds(target);
    if (bounds) {
      last = {x: bounds.left + bounds.width / 2,
              y: bounds.top + bounds.height / 2,
              click: event.type === 'click'};
    }
  }
  function cancel() {
    controller.abort();
    delete globalThis[key];
  }
  globalThis[key] = {cancel, take(token) {
    if (id !== token) return null;
    cancel();
    return last;
  }};
  window.addEventListener('pagehide', cancel, options);
  for (const type of ['click', 'input', 'change']) {
    window.addEventListener(type, record, options);
  }
})
)js";

constexpr char kFocusedCursorScript[] = R"js(
(function() {
  let el = document.activeElement;
  while (el && el.shadowRoot && el.shadowRoot.activeElement) {
    el = el.shadowRoot.activeElement;
  }
  const bounds = visibleCursorBounds(el);
  if (!bounds) return null;
  const rect = el.getBoundingClientRect();
  const style = getComputedStyle(el);
  const sx = el.offsetWidth ? rect.width / el.offsetWidth : 1;
  const sy = el.offsetHeight ? rect.height / el.offsetHeight : 1;
  return {...bounds,
          frame_x: rect.left + (el.clientLeft + (parseFloat(style.paddingLeft) || 0)) * sx,
          frame_y: rect.top + (el.clientTop + (parseFloat(style.paddingTop) || 0)) * sy,
          scale_x: sx, scale_y: sy};
})()
)js";

constexpr char kHighlightInjectScript[] = R"js(
(function() {
  if (window.__dao_agent__) return;
  const host = document.createElement('div');
  host.id = 'dao-agent-overlay-host';
  host.style.cssText = 'position:fixed;top:0;left:0;width:0;height:0;z-index:2147483647;pointer-events:none;';
  document.documentElement.appendChild(host);
  const shadow = host.attachShadow({mode:'closed'});
  const highlight = document.createElement('div');
  highlight.style.cssText = 'position:fixed;border:2px solid rgba(70,120,190,0.6);background:rgba(70,120,190,0.08);border-radius:0;pointer-events:none;opacity:0;transition:opacity 150ms ease;display:none;';
  shadow.appendChild(highlight);
  let rafId = 0;
  let currentEl = null;
  let currentGeneration = '';
  function updatePos() {
    if (!currentEl || !currentEl.isConnected) {
      highlight.style.display = 'none';
      return;
    }
    const r = currentEl.getBoundingClientRect();
    highlight.style.left = r.left + 'px';
    highlight.style.top = r.top + 'px';
    highlight.style.width = r.width + 'px';
    highlight.style.height = r.height + 'px';
    highlight.style.borderRadius = getComputedStyle(currentEl).borderRadius || '0';
    rafId = requestAnimationFrame(updatePos);
  }
  window.__dao_agent__ = {
    showHighlight(selector, generation) {
      const el = document.querySelector(selector);
      if (!el) return false;
      currentGeneration = generation || '';
      currentEl = el;
      highlight.style.display = 'block';
      highlight.style.opacity = '1';
      cancelAnimationFrame(rafId);
      updatePos();
      return true;
    },
    clearHighlight(generation) {
      if (generation && generation !== currentGeneration) return false;
      highlight.style.opacity = '0';
      currentEl = null;
      currentGeneration = '';
      cancelAnimationFrame(rafId);
      setTimeout(() => {
        if (!currentEl) highlight.style.display = 'none';
      }, 150);
      return true;
    },
    hasHighlight() {
      return currentEl !== null;
    }
  };
})()
)js";

// Shared by the snapshot and ref-action scripts so an observed element's
// name, value, and sensitivity are judged identically by guarded actions.
constexpr char kSnapshotHelpersScript[] = R"js(
  function isFileInput(el) {
    return el.tagName === 'INPUT' && el.type === 'file';
  }
  function isEnabled(el) {
    return !el.disabled && el.getAttribute('aria-disabled') !== 'true' &&
        !(isFileInput(el) && el.matches(':disabled'));
  }
  function isEditingHost(el) {
    return !!el.isContentEditable && !el.parentElement?.isContentEditable;
  }
  function isTextField(el) {
    return el.tagName === 'TEXTAREA' || isEditingHost(el) ||
      (el.tagName === 'INPUT' && ['text','search','tel','url','password','email'].includes(el.type));
  }
  function isWritableField(el) {
    return isTextField(el) && !el.matches(':disabled') && !el.readOnly &&
      el.getAttribute('aria-disabled') !== 'true' && el.getAttribute('aria-readonly') !== 'true';
  }
  function normalizeEditorText(text) {
    return text.replace(/\r\n?/g, '\n').replace(/\u00a0/g, ' ');
  }
  function fieldValue(el) {
    if (!isEditingHost(el)) return el.value;
    // innerText adds paragraph spacing. Serialize logical lines instead,
    // ignoring the final BR that Chromium and rich editors use as a caret stop.
    function read(node, atLineEnd) {
      if (node.nodeType === Node.TEXT_NODE) {
        var text = node.textContent.replace(/\r\n?/g, '\n');
        var whiteSpace = getComputedStyle(node.parentElement).whiteSpace;
        // Protect preserved spaces until the final normalization, just like
        // the NBSPs Chromium inserts when typing consecutive spaces.
        if (['pre','pre-wrap','break-spaces'].includes(whiteSpace)) {
          return text.replace(/ /g, '\u00a0');
        }
        return text.replace(whiteSpace === 'pre-line' ? /[ \t\f]+/g : /[ \t\n\f]+/g, ' ');
      }
      var children = Array.from(node.childNodes).filter(function(child) {
        return child.nodeType === Node.TEXT_NODE ||
          (child.nodeType === Node.ELEMENT_NODE &&
           !['SCRIPT','STYLE'].includes(child.tagName) &&
           getComputedStyle(child).display !== 'none');
      });
      var lastContent = children.length - 1;
      while (lastContent >= 0 && children[lastContent].nodeType === Node.TEXT_NODE &&
             /^ *$/.test(read(children[lastContent], true))) --lastContent;
      var result = '', previousBlock = false, hasContent = false;
      children.forEach(function(child, index) {
        var block = child.nodeType === Node.ELEMENT_NODE &&
          /^(block|flow-root|list-item|table|flex|grid)/.test(getComputedStyle(child).display);
        var last = index === lastContent;
        var value = child.nodeName === 'BR' ? (atLineEnd && last ? '' : '\n') :
          read(child, block || (atLineEnd && last));
        // Source indentation between blocks does not create editable lines.
        if (!block && /^ *$/.test(value)) {
          if (!previousBlock) result += value;
          return;
        }
        if (hasContent && (block || previousBlock)) {
          result = result.replace(/ +$/, '') + '\n';
        }
        result += value;
        previousBlock = block;
        hasContent = true;
      });
      return result;
    }
    return normalizeEditorText(read(el, true).replace(/ +/g, ' ')
        .replace(/ *\n */g, '\n').replace(/^ +| +$/g, ''));
  }
  function elementText(el) {
    if (sensitiveField(el)) return '';
    return (isTextField(el) ? fieldValue(el) : el.textContent || '')
        .replace(/[\n\r\t]+/g, ' ').trim();
  }
  function compactName(el, full) {
    var labelled = (el.getAttribute('aria-labelledby') || '').split(/\s+/)
        .map(function(id) { return document.getElementById(id); })
        .filter(Boolean).map(function(node) { return node.textContent || ''; }).join(' ');
    return (el.getAttribute('aria-label') || labelled ||
      (el.labels && Array.from(el.labels).map(function(l) { return l.textContent; }).join(' ')) ||
      el.getAttribute('alt') || el.getAttribute('title') || el.getAttribute('placeholder') ||
      (el.tagName === 'INPUT' && ['submit','button','reset'].includes(el.type) ? el.value : '') ||
      ((el.tagName === 'A' || el.tagName === 'BUTTON' || el.getAttribute('role') === 'button') ? el.textContent : '') || '')
        .replace(/[\n\r\t]+/g, ' ').trim().slice(0, full ? undefined : 80);
  }
  // Editable fields can carry secrets; a "Forgot password" link does not.
  // Keep the name pattern in sync with DaoJevTask::Start().
  function sensitiveField(el) {
    if (el.tagName !== 'INPUT' && el.tagName !== 'TEXTAREA' &&
        el.tagName !== 'SELECT' && !isEditingHost(el)) return false;
    return el.type === 'password' ||
      /password|one-time-code|cc-/.test(el.autocomplete || '') ||
      /password|passcode|\bone[ -]?time|verification|credit[ -]?card|\b(otp|pin|cvv|cvc)\b|密码|验证码|银行卡/i
        .test([compactName(el, true), el.name, el.id].join(' '));
  }
)js";

std::string WithSnapshotHelpers(std::string_view script) {
  // Parenthesized: the script literal starts with a newline, which would
  // otherwise end the return statement.
  return "(function(){" + std::string(kSnapshotHelpersScript) +
         std::string(kCursorGeometryScript) + "return (" +
         std::string(script) + ")})()";
}

// This intentionally mirrors the Agent accessibility representation. It
// assigns stable-for-the-current-snapshot data-dao-ref attributes and returns a
// compact textual tree rather than the very large raw CDP AX payload.
constexpr char kAccessibilityTreeScript[] = R"js(
(function(filterMode, query, snapshotId, waiting) {
  var MAX_DEPTH = 15;
  var MAX_CHARS = 50000;
  var refCounter = 0;
  var output = '';
  var charCount = 0;
  var truncated = false;

  if (query && query.scope && query.scope.ref_id &&
      document.documentElement.getAttribute('data-dao-snapshot') !==
          query.scope.snapshot_id) {
    return JSON.stringify({error: 'The scope ref snapshot is stale.'});
  }

  // Preserve refs while a query is invalid or a wait is pending.
  var oldRefs = document.querySelectorAll('[data-dao-ref]');
  var oldRefMap = new Map();
  for (var i = 0; i < oldRefs.length; i++) {
    oldRefMap.set(oldRefs[i].getAttribute('data-dao-ref'), oldRefs[i]);
  }
  function resetRefs() {
    oldRefs.forEach(function(el) { el.removeAttribute('data-dao-ref'); });
    document.documentElement.setAttribute('data-dao-snapshot', snapshotId);
  }

  var SKIP_TAGS = {
    SCRIPT:1, STYLE:1, NOSCRIPT:1, TEMPLATE:1, IFRAME:1,
    SVG:1, PATH:1, CIRCLE:1, RECT:1, LINE:1, POLYGON:1, POLYLINE:1,
    ELLIPSE:1, DEFS:1, CLIPPATH:1, G:1, USE:1, SYMBOL:1, MASK:1
  };

  function isVisible(el) {
    if (el.offsetWidth === 0 && el.offsetHeight === 0) return false;
    var style = getComputedStyle(el);
    if (style.display === 'none' || style.visibility === 'hidden') return false;
    return true;
  }

  function isInViewport(el) {
    var r = el.getBoundingClientRect();
    return r.bottom > 0 && r.top < window.innerHeight &&
           r.right > 0 && r.left < window.innerWidth;
  }

  function isInteractive(el) {
    var tag = el.tagName;
    if (tag === 'A' || tag === 'BUTTON' || tag === 'INPUT' ||
        tag === 'SELECT' || tag === 'TEXTAREA') return true;
    var role = el.getAttribute('role');
    if (role === 'button' || role === 'link' || role === 'tab' ||
        role === 'menuitem' || role === 'checkbox' || role === 'radio' ||
        role === 'switch' || role === 'option' || role === 'combobox' ||
        role === 'textbox' || role === 'searchbox' || role === 'slider') return true;
    if (el.hasAttribute('onclick') || el.hasAttribute('tabindex')) return true;
    if (isEditingHost(el)) return true;
    return false;
  }

  function getRole(el) {
    if (isFileInput(el)) return 'file';
    var role = el.getAttribute('role');
    if (role) return role;
    if (isEditingHost(el)) return 'textbox';
    var tag = el.tagName.toLowerCase();
    var map = {
      a:'link', button:'button', input:'textbox', select:'combobox',
      textarea:'textbox', img:'image', nav:'navigation', main:'main',
      header:'banner', footer:'contentinfo', aside:'complementary',
      form:'form', table:'table', tr:'row', td:'cell', th:'columnheader',
      ul:'list', ol:'list', li:'listitem', h1:'heading', h2:'heading',
      h3:'heading', h4:'heading', h5:'heading', h6:'heading',
      details:'group', summary:'button', dialog:'dialog',
      section:'region', article:'article'
    };
    if (tag === 'input') {
      var t = (el.type || 'text').toLowerCase();
      if (t === 'checkbox') return 'checkbox';
      if (t === 'radio') return 'radio';
      if (t === 'submit' || t === 'button' || t === 'reset') return 'button';
      if (t === 'range') return 'slider';
      return 'textbox';
    }
    return map[tag] || 'generic';
  }

  function getName(el) {
    var name = compactName(el);
    if (!name && (el.tagName === 'A' || el.tagName === 'BUTTON' ||
                  el.tagName === 'LABEL')) {
      name = (el.textContent || '').trim();
    }
    if (!name && el.tagName === 'IMG') {
      name = el.getAttribute('src') || '';
      if (name.length > 40) name = '...' + name.slice(-37);
    }
    if (name.length > 80) name = name.substring(0, 77) + '...';
    name = name.replace(/[\n\r\t]+/g, ' ').trim();
    return name;
  }

  if (filterMode === 'compact' && !query) {
    resetRefs();
    var elements = [];
    var remainingValueChars = 12000;
    var walker = document.createTreeWalker(document.body || document.documentElement,
        NodeFilter.SHOW_ELEMENT | NodeFilter.SHOW_TEXT);
    var text = '';
    var visited = 0;
    while (walker.nextNode() && visited++ < 20000) {
      var node = walker.currentNode;
      var el = node.nodeType === Node.TEXT_NODE ? node.parentElement : node;
      if (!el || SKIP_TAGS[el.tagName] || !isVisible(el) || !isInViewport(el) ||
          el.closest('script,style,noscript,template,[contenteditable=""],' +
            '[contenteditable="true" i],[contenteditable="plaintext-only" i]') ||
          (node.nodeType === Node.TEXT_NODE && el.tagName === 'TEXTAREA')) continue;
      if (node.nodeType === Node.TEXT_NODE) {
        if (text.length < 12000) text += ' ' + (node.textContent || '').trim();
        continue;
      }
      if (!isInteractive(el) || elements.length >= 150 || sensitiveField(el)) continue;
      var editable = !el.readOnly && (el.tagName === 'TEXTAREA' ||
        (el.tagName === 'INPUT' && ['text','search','tel','url','email'].includes(el.type)));
      // ponytail: bound total field data; omit oversized fields so action
      // preconditions still compare exact values instead of truncated prefixes.
      if (editable && el.value.length > remainingValueChars) continue;
      var ref = String(++refCounter);
      el.setAttribute('data-dao-ref', ref);
      var item = {ref_id: ref, role: getRole(el), name: compactName(el),
        text: '', enabled: isEnabled(el), editable: editable};
      if (editable) {
        item.value = el.value;
        remainingValueChars -= el.value.length;
      }
      if (el.tagName === 'A') item.href = el.href;
      if (el.type === 'checkbox' || el.type === 'radio') item.checked = el.checked;
      if (el.hasAttribute('aria-expanded')) item.expanded = el.getAttribute('aria-expanded') === 'true';
      elements.push(item);
    }
    return JSON.stringify({url: location.href, title: document.title,
      text: text.trim().slice(0, 12000), elements: elements,
      scrollY: window.scrollY, viewportHeight: window.innerHeight,
      scrollHeight: document.documentElement.scrollHeight});
  }

  if (query) {
    var scope = query.scope || {};
    var scopeCandidates = [];
    try {
      if (scope.selector) {
        scopeCandidates = Array.from(document.querySelectorAll(scope.selector));
      } else if (scope.ref_id) {
        var scopeByRef = oldRefMap.get(scope.ref_id);
        scopeCandidates = scopeByRef ? [scopeByRef] : [];
      } else if (scope.role || scope.name) {
        scopeCandidates = Array.from(document.querySelectorAll('*')).filter(function(el) {
          return (!scope.role || getRole(el) === scope.role) &&
                 (!scope.name || getName(el) === scope.name);
        });
      } else {
        scopeCandidates = [document.body || document.documentElement];
      }
    } catch (error) {
      return JSON.stringify({error: 'Invalid scope selector.'});
    }

    var scopeIndex = scope.index;
    if (scope.nth === 'last') scopeIndex = scopeCandidates.length - 1;
    if (scope.nth === 'first') scopeIndex = 0;
    if (scopeIndex === undefined && scopeCandidates.length > 1) {
      return JSON.stringify({error: 'Scope matched multiple elements; use nth or index.'});
    }
    var root = scopeCandidates[scopeIndex === undefined ? 0 : scopeIndex];
    if (!root) {
      return JSON.stringify(waiting && !scope.ref_id ? {pending: true} :
          {error: 'Scope element was not found.'});
    }

    var candidates = [root].concat(Array.from(root.querySelectorAll('*')));
    var textMode = query.text_match || 'exact';
    var matches = candidates.filter(function(el) {
      if (query.role && getRole(el) !== query.role) return false;
      if (query.name && getName(el) !== query.name) return false;
      if (query.editable !== undefined && isWritableField(el) !== query.editable) return false;
      var text = query.text !== undefined ? elementText(el) : '';
      if (query.text !== undefined &&
          (textMode === 'contains' ? !text.includes(query.text) : text !== query.text)) {
        return false;
      }
      if (query.visible !== undefined && isVisible(el) !== query.visible) return false;
      if (query.enabled !== undefined && isEnabled(el) !== query.enabled) return false;
      return true;
    });
    if (waiting && (query.require_count === undefined ? matches.length === 0 :
        matches.length !== query.require_count)) {
      return JSON.stringify({pending: true});
    }
    if (query.require_count !== undefined && matches.length !== query.require_count) {
      return JSON.stringify({
        error: 'Expected ' + query.require_count + ' matches but found ' + matches.length + '.'
      });
    }

    resetRefs();
    var scopeRefId = 'ref_' + (++refCounter);
    root.setAttribute('data-dao-ref', scopeRefId);
    var maxResults = query.max_results === undefined ? 20 : query.max_results;
    var result = matches.slice(0, maxResults).map(function(el) {
      var refId = el.getAttribute('data-dao-ref') || 'ref_' + (++refCounter);
      el.setAttribute('data-dao-ref', refId);
      var item = {
        ref_id: refId,
        role: getRole(el),
        name: getName(el),
        text: elementText(el).substring(0, 500),
        visible: isVisible(el),
        enabled: isEnabled(el),
        editable: isWritableField(el)
      };
      if (isFileInput(el)) {
        item.accept = el.accept.slice(0, 500);
        item.multiple = el.multiple;
        item.directory = el.webkitdirectory;
      }
      if (isTextField(el) && !sensitiveField(el)) {
        var value = fieldValue(el);
        item.value = value.slice(0, 2000);
        if (value.length > 2000) item.value_truncated = true;
      }
      return item;
    });
    return JSON.stringify({
      matches: result,
      count: matches.length,
      scope_ref_id: scopeRefId
    });
  }

  resetRefs();

  function getExtras(el) {
    var parts = [];
    var tag = el.tagName;
    if (tag === 'INPUT') {
      parts.push('type="' + (el.type || 'text') + '"');
      if (el.placeholder) parts.push('placeholder="' + el.placeholder + '"');
      if (el.value && !isFileInput(el)) parts.push('value="' + el.value.substring(0,40) + '"');
      if (el.checked) parts.push('checked');
      if (el.disabled) parts.push('disabled');
    }
    if (tag === 'A' && el.href) {
      var h = el.getAttribute('href') || '';
      if (h.length > 60) h = h.substring(0, 57) + '...';
      parts.push('href="' + h + '"');
    }
    if (tag === 'SELECT') {
      var sel = el.options && el.options[el.selectedIndex];
      if (sel) parts.push('selected="' + sel.text + '"');
    }
    if (/^H[1-6]$/.test(tag)) {
      parts.push('level=' + tag[1]);
    }
    if (el.disabled) parts.push('disabled');
    if (el.getAttribute('aria-expanded')) {
      parts.push('expanded=' + el.getAttribute('aria-expanded'));
    }
    return parts.join(' ');
  }

  function appendLine(depth, text) {
    if (truncated) return;
    var line = '  '.repeat(depth) + text + '\n';
    if (charCount + line.length > MAX_CHARS) {
      output += '  '.repeat(depth) + '... (truncated)\n';
      truncated = true;
      return;
    }
    output += line;
    charCount += line.length;
  }

  var elementCount = 0;
  var interactiveCount = 0;

  function walk(el, depth) {
    if (truncated || depth > MAX_DEPTH) return;
    if (SKIP_TAGS[el.tagName]) return;
    if (!isVisible(el)) return;
    if (filterMode === 'visible' && !isInViewport(el)) {
      // Still walk children - a container might be partially visible.
    }

    elementCount++;
    var interactive = isInteractive(el);
    var role = getRole(el);
    var name = getName(el);

    if (filterMode === 'interactive' && !interactive &&
        role === 'generic' && !name) {
      // Skip non-meaningful generic elements, but still walk children.
      for (var c = el.firstElementChild; c; c = c.nextElementSibling) {
        walk(c, depth);
      }
      return;
    }

    var refStr = '';
    if (interactive) {
      interactiveCount++;
      var refId = 'ref_' + (++refCounter);
      el.setAttribute('data-dao-ref', refId);
      refStr = ' [' + refId + ']';
    }

    var nameStr = name ? ' "' + name + '"' : '';
    var extras = getExtras(el);
    var extraStr = extras ? ' ' + extras : '';
    appendLine(depth, role + nameStr + refStr + extraStr);

    // For leaf text nodes in non-interactive elements, show text.
    if (!interactive && el.childElementCount === 0) {
      var text = (el.textContent || '').trim();
      if (text && text.length > 0 && role !== 'generic') {
        // Already shown via name for some roles.
      } else if (text && text.length > 0 && !name) {
        if (text.length > 120) text = text.substring(0, 117) + '...';
        text = text.replace(/[\n\r\t]+/g, ' ');
        if (text) appendLine(depth + 1, '"' + text + '"');
      }
    }

    for (var c = el.firstElementChild; c; c = c.nextElementSibling) {
      walk(c, depth + 1);
    }
  }

  var header = '[viewport: ' + window.innerWidth + 'x' + window.innerHeight +
               ', scroll: ' + Math.round(window.scrollY) + '/' +
               document.documentElement.scrollHeight + ']\n';
  output = header;
  charCount = header.length;

  walk(document.body || document.documentElement, 0);

  return JSON.stringify({
    tree: output,
    viewport: { width: window.innerWidth, height: window.innerHeight },
    scrollY: Math.round(window.scrollY),
    scrollHeight: document.documentElement.scrollHeight,
    elementCount: elementCount,
    interactiveCount: interactiveCount
  });
})
)js";

std::string QuoteForJavaScript(std::string_view value) {
  std::string json;
  base::JSONWriter::Write(base::Value(std::string(value)), &json);
  return json;
}

std::string ClearHighlightScript(std::string_view generation) {
  return "window.__dao_agent__ && window.__dao_agent__.clearHighlight(" +
         QuoteForJavaScript(generation) + ")";
}

std::string NewHighlightGeneration() {
  return "dao-highlight-" + base::Uuid::GenerateRandomV4().AsLowercaseString();
}

bool HighlightCleanupSucceeded(const DaoDevToolsClient::CommandResult& result) {
  if (!result.has_value() || !result->is_dict()) {
    return false;
  }
  return !result->GetDict().Find("exceptionDetails");
}

DaoDevToolsClient::CommandResult DecodeRuntimeEvaluate(
    DaoDevToolsClient::CommandResult result) {
  if (!result.has_value()) {
    return result;
  }
  if (!result->is_dict()) {
    return base::unexpected(
        MakeDaoToolError(DaoToolErrorCode::kInternalError,
                         "Runtime evaluation returned an invalid response."));
  }
  const base::DictValue* exception_details =
      result->GetDict().FindDict("exceptionDetails");
  if (!exception_details) {
    return result;
  }
  std::string message = "Runtime evaluation failed.";
  if (const std::string* description =
          exception_details->FindStringByDottedPath("exception.description")) {
    message = *description;
  } else if (const std::string* text = exception_details->FindString("text")) {
    message = *text;
  }
  return base::unexpected(
      MakeDaoToolError(DaoToolErrorCode::kInternalError, std::move(message)));
}

const base::Value* RemoteValue(const base::Value& response) {
  return response.is_dict()
             ? response.GetDict().FindByDottedPath("result.value")
             : nullptr;
}

std::optional<std::string> RemoteString(
    const DaoDevToolsClient::CommandResult& response) {
  if (!response.has_value()) {
    return std::nullopt;
  }
  const base::Value* value = RemoteValue(response.value());
  if (!value || !value->is_string()) {
    return std::nullopt;
  }
  return value->GetString();
}

DaoBrowserToolResult ErrorResult(DaoToolError error) {
  DaoBrowserToolResult result;
  result.error = std::move(error);
  return result;
}

DaoToolError InternalError(std::string message) {
  return MakeDaoToolError(DaoToolErrorCode::kInternalError, std::move(message));
}

DaoToolError InvalidArgument(std::string message) {
  return MakeDaoToolError(DaoToolErrorCode::kInvalidArgument,
                          std::move(message));
}

// Keep paths out of page JavaScript. Pin the exact DOM object before the
// prompt and check it again with Runtime.callFunctionOn before sharing.
constexpr char kUploadInput[] = R"js(
function(ref, snapshot, count, original) {
  if (document.documentElement.getAttribute('data-dao-snapshot') !== snapshot)
    return 'The page snapshot is stale.';
  const matches = Array.from(document.querySelectorAll('[data-dao-ref]'))
      .filter(el => el.getAttribute('data-dao-ref') === ref);
  const el = matches[0];
  if (matches.length !== 1 || (original && el !== original) ||
      !(el instanceof HTMLInputElement) || el.type !== 'file' ||
      !el.isConnected || el.ownerDocument !== document)
    return 'The referenced file input is missing, ambiguous, or changed.';
  if (el.matches(':disabled') || el.getAttribute('aria-disabled') === 'true')
    return 'The file input is disabled.';
  if (el.webkitdirectory) return 'Folder uploads are not supported.';
  if (count > 1 && !el.multiple) return 'The file input accepts one file.';
  return original ? true : el;
}
)js";

constexpr char kSelectInlineFiles[] = R"js(
(function(input, files) {
  if (typeof input === 'string') return input;
  const transfer = new DataTransfer();
  for (const file of files) {
    const bytes = Uint8Array.fromBase64(file.data);
    transfer.items.add(new File([bytes], file.name, {type: file.type}));
  }
  input.files = transfer.files;
  if (input.files.length !== files.length)
    return 'The file input did not accept the selection.';
  input.dispatchEvent(new Event('input', {bubbles: true, composed: true}));
  input.dispatchEvent(new Event('change', {bubbles: true}));
  return true;
})
)js";

bool IsUploadName(std::string_view text) {
  if (text.empty() || !base::IsStringUTF8(text)) {
    return false;
  }
  // A path must be unambiguous in the native approval dialog.
  for (char16_t c : base::UTF8ToUTF16(text)) {
    if (c < 0x20 || (c >= 0x7f && c <= 0x9f) || (c >= 0x2028 && c <= 0x202e) ||
        (c >= 0x2066 && c <= 0x2069)) {
      return false;
    }
  }
  return true;
}

bool IsUploadPath(const base::Value& value) {
  const auto* text = value.GetIfString();
  if (!text || text->size() > 4096 || !IsUploadName(*text)) {
    return false;
  }
  const auto path = base::FilePath::FromUTF8Unsafe(*text);
#if BUILDFLAG(IS_WIN)
  if (text->find(':', 2) != std::string::npos) {
    return false;
  }
#endif
  return path.IsAbsolute() && !path.IsNetwork() && !path.ReferencesParent() &&
         !path.EndsWithSeparator();
}

// Serialize client-provided bytes only. Neither names nor data in this mode
// are ever resolved against the local filesystem.
std::optional<std::string> InlineUploadFiles(const base::ListValue& files) {
  size_t remaining = kMaxInlineUploadBytes;
  base::ListValue items;
  for (const auto& value : files) {
    const auto* file = value.GetIfDict();
    const auto* name = file ? file->FindString("name") : nullptr;
    if (!name || name->size() > 255 || !IsUploadName(*name) || *name == "." ||
        *name == ".." || name->find_first_of("/\\:") != std::string::npos) {
      return std::nullopt;
    }
    const auto* text = file->FindString("text");
    const auto* encoded = file->FindString("base64");
    if (!!text == !!encoded) {
      return std::nullopt;
    }
    std::string data;
    if (text) {
      if (text->size() > remaining) {
        return std::nullopt;
      }
      remaining -= text->size();
      data = base::Base64Encode(*text);
    } else {
      std::string bytes;
      if (encoded->size() > 4 * ((remaining + 2) / 3) ||
          !base::Base64Decode(*encoded, &bytes) || bytes.size() > remaining) {
        return std::nullopt;
      }
      remaining -= bytes.size();
      data = *encoded;
    }
    std::string type;
    if (const auto* mime = file->FindString("mime_type")) {
      if (mime->size() > 255 || !base::IsStringASCII(*mime) ||
          !IsUploadName(*mime)) {
        return std::nullopt;
      }
      type = *mime;
    } else if (!net::GetWellKnownMimeTypeFromFile(
                   base::FilePath::FromUTF8Unsafe(*name), &type)) {
      type = text ? "text/plain" : "application/octet-stream";
    }
    items.Append(base::DictValue()
                     .Set("name", *name)
                     .Set("type", type)
                     .Set("data", std::move(data)));
  }
  return base::WriteJson(items);
}

// Only inspect the filesystem after approval. Do not follow a link to a
// different file than the one shown to the user.
bool CheckUploadFiles(const base::ListValue& paths) {
  for (const auto& value : paths) {
    auto path = base::FilePath::FromUTF8Unsafe(value.GetString())
                    .NormalizePathSeparators();
#if BUILDFLAG(IS_MAC)
    // System aliases commonly used for temporary files on macOS.
    if (path.value().starts_with("/tmp/") ||
        path.value().starts_with("/var/")) {
      path = base::FilePath("/private" + path.value());
    }
#endif
    base::FilePath canonical;
    if (!base::NormalizeFilePath(path, &canonical) || path != canonical) {
      return false;
    }
#if BUILDFLAG(IS_POSIX)
    base::stat_wrapper_t info;
    if (base::File::Lstat(path, &info) != 0 || !S_ISREG(info.st_mode)) {
      return false;
    }
#else
    base::File::Info info;
    if (!base::GetFileInfo(path, &info) || info.is_directory) {
      return false;
    }
#endif
    if (!base::PathIsReadable(path)) {
      return false;
    }
  }
  return true;
}

bool TruncatePageText(std::string* text) {
  if (text->size() <= kMaxPageTextBytes) {
    return false;
  }
  text->resize(kMaxPageTextBytes);
  return true;
}

}  // namespace

class DaoHighlightCleanupQueue
    : public base::RefCounted<DaoHighlightCleanupQueue> {
 public:
  DaoHighlightCleanupQueue();

  void Queue(base::WeakPtr<content::WebContents> target,
             std::string generation) {
    if (!target || generation.empty()) {
      return;
    }
    const auto already_queued = std::find_if(
        pending_.begin(), pending_.end(),
        [target, &generation](const Entry& entry) {
          return entry.target && entry.target.get() == target.get() &&
                 entry.generation == generation;
        });
    if (already_queued == pending_.end() &&
        (!active_ || active_->target.get() != target.get() ||
         active_->generation != generation)) {
      pending_.emplace_back(std::move(target), std::move(generation), 0);
    }
    Continue();
  }

 private:
  friend class base::RefCounted<DaoHighlightCleanupQueue>;

  struct Entry {
    Entry(base::WeakPtr<content::WebContents> target,
          std::string generation,
          int attempts);
    ~Entry();
    Entry(Entry&& other) noexcept;
    Entry& operator=(Entry&& other) noexcept;

    Entry(const Entry&) = delete;
    Entry& operator=(const Entry&) = delete;

    base::WeakPtr<content::WebContents> target;
    std::string generation;
    int attempts;
  };

  ~DaoHighlightCleanupQueue();

  void Continue() {
    if (active_ || retry_or_deadline_timer_.IsRunning()) {
      return;
    }
    while (!pending_.empty()) {
      Entry entry = std::move(pending_.front());
      pending_.erase(pending_.begin());
      if (!entry.target) {
        continue;
      }
      if (!devtools_client_.AttachTo(entry.target.get())) {
        RetryOrContinue(std::move(entry));
        return;
      }

      active_ = std::move(entry);
      const uint64_t cleanup_id = next_cleanup_id_++;
      active_cleanup_id_ = cleanup_id;
      base::DictValue params;
      params.Set("expression", ClearHighlightScript(active_->generation));
      params.Set("returnByValue", true);
      const int command_id = devtools_client_.SendCommand(
          "Runtime.evaluate", std::move(params),
          base::BindOnce(&DaoHighlightCleanupQueue::OnCommandComplete,
                         base::WrapRefCounted(this), cleanup_id));
      if (command_id > 0 && active_cleanup_id_ == cleanup_id) {
        retry_or_deadline_timer_.Start(
            FROM_HERE, kHighlightCleanupTimeout,
            base::BindOnce(&DaoHighlightCleanupQueue::OnDeadline,
                           base::WrapRefCounted(this), cleanup_id));
      }
      return;
    }
    devtools_client_.Detach();
  }

  void OnCommandComplete(uint64_t cleanup_id,
                         DaoDevToolsClient::CommandResult result) {
    if (cleanup_id != active_cleanup_id_ || !active_) {
      return;
    }
    retry_or_deadline_timer_.Stop();
    Entry completed = std::move(*active_);
    active_.reset();
    active_cleanup_id_ = 0;
    devtools_client_.Detach();
    if (HighlightCleanupSucceeded(result)) {
      Continue();
      return;
    }
    RetryOrContinue(std::move(completed));
  }

  void OnDeadline(uint64_t cleanup_id) {
    if (cleanup_id != active_cleanup_id_ || !active_) {
      return;
    }
    Entry timed_out = std::move(*active_);
    active_.reset();
    active_cleanup_id_ = 0;
    devtools_client_.Detach();
    RetryOrContinue(std::move(timed_out));
  }

  void RetryOrContinue(Entry entry) {
    if (++entry.attempts < kMaxHighlightCleanupAttempts && entry.target) {
      pending_.push_back(std::move(entry));
      retry_or_deadline_timer_.Start(
          FROM_HERE, kHighlightCleanupRetryDelay,
          base::BindOnce(&DaoHighlightCleanupQueue::Continue,
                         base::WrapRefCounted(this)));
      return;
    }
    Continue();
  }

  DaoDevToolsClient devtools_client_;
  std::vector<Entry> pending_;
  std::optional<Entry> active_;
  base::OneShotTimer retry_or_deadline_timer_;
  uint64_t next_cleanup_id_ = 1;
  uint64_t active_cleanup_id_ = 0;
};

DaoHighlightCleanupQueue::DaoHighlightCleanupQueue() = default;

DaoHighlightCleanupQueue::~DaoHighlightCleanupQueue() {
  retry_or_deadline_timer_.Stop();
  devtools_client_.Detach();
}

DaoHighlightCleanupQueue::Entry::Entry(
    base::WeakPtr<content::WebContents> target,
    std::string generation,
    int attempts)
    : target(std::move(target)),
      generation(std::move(generation)),
      attempts(attempts) {}

DaoHighlightCleanupQueue::Entry::~Entry() = default;

DaoHighlightCleanupQueue::Entry::Entry(Entry&& other) noexcept = default;

DaoHighlightCleanupQueue::Entry& DaoHighlightCleanupQueue::Entry::operator=(
    Entry&& other) noexcept = default;

struct DaoPageTools::Operation : public content::WebContentsObserver {
  Operation(std::string request_id,
            std::string name,
            content::WebContents* target,
            url::Origin committed_origin,
            int64_t document_sequence_number,
            TargetResolver target_resolver,
            base::DictValue arguments,
            ResultCallback callback,
            base::WeakPtr<DaoPageTools> owner);
  ~Operation() override;

  void StopScriptObservation() {
    auto* frame = script_document.AsRenderFrameHostIfValid();
    if (!script_cursor_id.empty() && frame && frame->IsActive()) {
      const std::string script =
          "globalThis[Symbol.for('dao.scriptCursor')]?.take(" +
          QuoteForJavaScript(script_cursor_id) + ")";
      script_cursor_id.clear();
      frame->ExecuteJavaScriptInIsolatedWorld(
          base::UTF8ToUTF16(script), script_callback.callback(),
          ISOLATED_WORLD_ID_CHROME_INTERNAL);
    } else if (!script_callback.IsCancelled()) {
      script_callback.callback().Run(base::Value());
    }
  }

  void PrimaryPageChanged(content::Page& page) override {
    Observe(nullptr);
    // Navigation after an action completes must not invalidate its feedback.
    if (pending_result) {
      if (!script_callback.IsCancelled()) {
        script_callback.callback().Run(base::Value());
      }
      return;
    }
    base::WeakPtr<DaoPageTools> owner_copy = owner;
    const std::string request_id_copy = request_id;
    if (owner_copy && owner_copy->FindOperation(request_id_copy)) {
      owner_copy->FinishError(
          request_id_copy,
          MakeDaoToolError(DaoToolErrorCode::kTargetForbidden,
                           "The authorized page document changed during the "
                           "operation."));
    }
  }

  std::string request_id;
  std::string name;
  base::WeakPtr<content::WebContents> target;
  url::Origin committed_origin;
  int64_t document_sequence_number = -1;
  TargetResolver target_resolver;
  base::DictValue arguments;
  ResultCallback callback;
  std::set<int> command_ids;
  std::string document_id;
  std::string snapshot_id;
  base::OneShotTimer wait_deadline;
  base::OneShotTimer wait_poll;
  int pending_background_click_commands = 0;
  bool ref_cursor_moved = false;
  bool cursor_started = false;
  bool waiting_for_cursor = false;
  std::optional<DaoBrowserToolResult> pending_result;
  content::WeakDocumentPtr script_document;
  std::string script_cursor_id;
  // Isolated world callbacks are independent of CDP command cancellation.
  // Scope them to this operation even when the client reuses its request ID.
  base::CancelableOnceCallback<void(base::Value)> script_callback;
  bool owns_lock = false;
  bool temporary_highlight = false;
  bool persistent_highlight_committed = false;
  std::string highlight_generation;
  base::WeakPtr<DaoPageTools> owner;
  std::unique_ptr<Upload> upload;
};

// Owned by a single operation. Cancelling it invalidates both the user's
// pending decision and the worker reply, even if a request id is reused.
struct DaoPageTools::Upload {
  Upload(Operation& operation, DaoBrowserToolCall::UploadPrompt prompt)
      : op(operation), prompt(std::move(prompt)) {}

  ~Upload() {
    weak_factory.InvalidateWeakPtrs();
    if (!group.empty() && op->owner &&
        op->owner->devtools_client_->agent_host() == host) {
      op->owner->devtools_client_->SendCommand(
          "Runtime.releaseObjectGroup",
          base::DictValue().Set("objectGroup", group), base::DoNothing());
    }
  }

  void Start() {
    const auto* paths = op->arguments.FindList("paths");
    const auto* files = op->arguments.FindList("files");
    if (!!files == !!paths) {
      op->owner->FinishError(op->request_id,
                             InvalidArgument("Provide either files or paths."));
      return;
    }
    count = files ? files->size() : paths->size();
    if (!count || count > kMaxUploadFiles ||
        (paths && !std::ranges::all_of(*paths, IsUploadPath))) {
      op->owner->FinishError(
          op->request_id,
          InvalidArgument("Provide 1 to 20 files. Local paths must be absolute "
                          "without parent traversal."));
      return;
    }
    if ((paths && !prompt) ||
        !op->target->GetLastCommittedURL().SchemeIsHTTPOrHTTPS() ||
        op->committed_origin.opaque()) {
      Deny();
      return;
    }
    host = op->owner->devtools_client_->agent_host();
    if (files) {
      SelectInline(*files);
      return;
    }
    // Read native properties even if the page overrides them. The object id
    // keeps the post-approval check in the same isolated world.
    auto* frame = op->target->GetPrimaryMainFrame();
    op->owner->SendCommand(
        std::string(op->request_id), "Page.createIsolatedWorld",
        base::DictValue()
            .Set("frameId", frame->GetDevToolsFrameToken().ToString())
            .Set("worldName", "dao-file-upload"),
        base::BindOnce(&Upload::OnWorldCreated, weak_factory.GetWeakPtr()));
  }

  void OnWorldCreated(DaoDevToolsClient::CommandResult result) {
    if (!result.has_value()) {
      op->owner->FinishError(op->request_id, std::move(result).error());
      return;
    }
    const auto* world = result->GetIfDict();
    const auto context =
        world ? world->FindInt("executionContextId") : std::nullopt;
    if (!context) {
      op->owner->FinishError(
          op->request_id, InternalError("Could not inspect the file input."));
      return;
    }
    group = "dao-upload-" + base::Uuid::GenerateRandomV4().AsLowercaseString();
    op->owner->SendCommand(
        std::string(op->request_id), "Runtime.evaluate",
        base::DictValue()
            .Set("contextId", *context)
            .Set("expression", InputExpression(false))
            .Set("objectGroup", group),
        base::BindOnce(&Upload::OnInput, weak_factory.GetWeakPtr()));
  }

  std::string InputExpression(bool revalidate) const {
    return base::StrCat(
        {"(", kUploadInput, ")(",
         QuoteForJavaScript(*op->arguments.FindString("ref_id")), ",",
         QuoteForJavaScript(*op->arguments.FindString("snapshot_id")), ",",
         base::NumberToString(count), revalidate ? ",this)" : ")"});
  }

  void SelectInline(const base::ListValue& files) {
    const auto items = InlineUploadFiles(files);
    if (!items) {
      op->owner->FinishError(
          op->request_id,
          InvalidArgument(
              "Each file needs a plain name and either text or valid base64. "
              "The total size limit is 4 MiB."));
      return;
    }
    const std::string id = op->request_id;
    if (!op->owner->ValidateOperationTarget(id)) {
      return;
    }
    // Use native DOM prototypes in an isolated world. Validate and assign
    // in a single task, without a temporary file or a chooser.
    const std::string script = base::StrCat(
        {kSelectInlineFiles, "(", InputExpression(false), ",", *items, ")"});
    op->target->GetPrimaryMainFrame()->ExecuteJavaScriptInIsolatedWorld(
        base::UTF8ToUTF16(script),
        base::BindOnce(&Upload::OnInlineSelected, weak_factory.GetWeakPtr()),
        ISOLATED_WORLD_ID_CHROME_INTERNAL);
  }

  void OnInlineSelected(base::Value result) {
    const std::string id = op->request_id;
    if (!op->owner->ValidateOperationTarget(id)) {
      return;
    }
    if (result.is_string()) {
      op->owner->FinishError(id, InvalidArgument(result.GetString()));
    } else if (!result.is_bool() || !result.GetBool()) {
      op->owner->FinishError(id, InternalError("File selection failed."));
    } else {
      FinishSelection();
    }
  }

  void Deny() {
    op->owner->FinishError(
        op->request_id,
        MakeDaoToolError(
            DaoToolErrorCode::kAuthorizationDenied,
            "Sharing these files with this site was not approved."));
  }

  void OnInput(DaoDevToolsClient::CommandResult result) {
    if (!result.has_value()) {
      op->owner->FinishError(op->request_id, std::move(result).error());
      return;
    }
    const auto* id =
        result->is_dict()
            ? result->GetDict().FindStringByDottedPath("result.objectId")
            : nullptr;
    if (!id || id->empty()) {
      op->owner->FinishError(op->request_id,
                             InvalidArgument(RemoteString(result).value_or(
                                 "Expected a file input.")));
      return;
    }
    object_id = *id;
    auto weak = weak_factory.GetWeakPtr();
    auto cancel = std::move(prompt).Run(
        op->committed_origin.Serialize(), *op->arguments.FindList("paths"),
        base::BindOnce(&Upload::OnDecision, weak));
    // A missing approval window can deny the request synchronously.
    if (weak) {
      weak->cancel_prompt = std::move(cancel);
    }
  }

  void OnDecision(bool approved) {
    cancel_prompt.ReplaceClosure({});
    if (!approved) {
      Deny();
      return;
    }
    base::ThreadPool::PostTaskAndReplyWithResult(
        FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
        base::BindOnce(&CheckUploadFiles,
                       op->arguments.FindList("paths")->Clone()),
        base::BindOnce(&Upload::OnFilesChecked, weak_factory.GetWeakPtr()));
  }

  void OnFilesChecked(bool valid) {
    if (!valid) {
      op->owner->FinishError(
          op->request_id, InvalidArgument("Use readable regular files at their "
                                          "actual paths, without links."));
      return;
    }
    op->owner->SendCommand(
        std::string(op->request_id), "Runtime.callFunctionOn",
        base::DictValue()
            .Set("objectId", object_id)
            .Set("functionDeclaration",
                 "function(){return " + InputExpression(true) + "}")
            .Set("returnByValue", true),
        base::BindOnce(&Upload::OnRevalidated, weak_factory.GetWeakPtr()));
  }

  void OnRevalidated(DaoDevToolsClient::CommandResult result) {
    if (!result.has_value()) {
      op->owner->FinishError(op->request_id, std::move(result).error());
      return;
    }
    const auto* verified = RemoteValue(*result);
    if (!verified || !verified->is_bool() || !verified->GetBool()) {
      op->owner->FinishError(op->request_id,
                             InvalidArgument(RemoteString(result).value_or(
                                 "The file input changed.")));
      return;
    }
    op->owner->SendCommand(
        std::string(op->request_id), "DOM.setFileInputFiles",
        base::DictValue()
            .Set("objectId", object_id)
            .Set("files", op->arguments.FindList("paths")->Clone()),
        base::BindOnce(&Upload::OnSelected, weak_factory.GetWeakPtr()));
  }

  void OnSelected(DaoDevToolsClient::CommandResult result) {
    if (!result.has_value()) {
      op->owner->FinishError(op->request_id, std::move(result).error());
      return;
    }
    FinishSelection();
  }

  void FinishSelection() {
    op->owner->FinishSuccess(
        op->request_id,
        base::Value(base::DictValue()
                        .Set("selected", true)
                        .Set("count", static_cast<int>(count))));
  }

  const raw_ref<Operation> op;
  DaoBrowserToolCall::UploadPrompt prompt;
  base::ScopedClosureRunner cancel_prompt;
  scoped_refptr<content::DevToolsAgentHost> host;
  std::string group;
  std::string object_id;
  size_t count = 0;
  base::WeakPtrFactory<Upload> weak_factory{this};
};

DaoPageTools::Operation::Operation(std::string request_id,
                                   std::string name,
                                   content::WebContents* target,
                                   url::Origin committed_origin,
                                   int64_t document_sequence_number,
                                   TargetResolver target_resolver,
                                   base::DictValue arguments,
                                   ResultCallback callback,
                                   base::WeakPtr<DaoPageTools> owner)
    : content::WebContentsObserver(target),
      request_id(std::move(request_id)),
      name(std::move(name)),
      target(target ? target->GetWeakPtr() : nullptr),
      committed_origin(std::move(committed_origin)),
      document_sequence_number(document_sequence_number),
      target_resolver(std::move(target_resolver)),
      arguments(std::move(arguments)),
      callback(std::move(callback)),
      owner(std::move(owner)) {}

DaoPageTools::Operation::~Operation() = default;

struct DaoPageTools::LockEntry {
  base::WeakPtr<content::WebContents> target;
  int owners = 0;
};

DaoPageTools::HighlightEntry::HighlightEntry(
    base::WeakPtr<content::WebContents> target,
    std::string generation)
    : target(std::move(target)), generation(std::move(generation)) {}

DaoPageTools::HighlightEntry::~HighlightEntry() = default;

DaoPageTools::HighlightEntry::HighlightEntry(HighlightEntry&& other) noexcept =
    default;

DaoPageTools::HighlightEntry& DaoPageTools::HighlightEntry::operator=(
    HighlightEntry&& other) noexcept = default;

bool DaoPageTools::UiDelegate::GrantsUserActivation() {
  return false;
}

DaoPageTools::DaoPageTools(DaoDevToolsClient* devtools_client,
                           UiDelegate* ui_delegate)
    : devtools_client_(devtools_client),
      ui_delegate_(ui_delegate),
      highlight_cleanup_queue_(
          base::MakeRefCounted<DaoHighlightCleanupQueue>()) {}

DaoPageTools::~DaoPageTools() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  is_shutting_down_ = true;
  // A callback may destroy this object from an outer cancellation drain. The
  // destructor owns the remaining drain and must not inherit that gate.
  is_cancelling_ = false;
  CancelAll(MakeDaoToolError(DaoToolErrorCode::kToolCancelled,
                             "Page tool dispatcher was destroyed."));
  ClearAllHighlights();
  ClearCursors();
  weak_factory_.InvalidateWeakPtrs();
}

size_t DaoPageTools::operation_count_for_testing() const {
  return operations_.size();
}

size_t DaoPageTools::lock_count_for_testing() const {
  return lock_entries_.size();
}

size_t DaoPageTools::highlight_count_for_testing() const {
  return highlighted_targets_.size();
}

size_t DaoPageTools::cursor_count_for_testing() const {
  return cursor_targets_.size();
}

void DaoPageTools::TrackCursorForTesting(content::WebContents* target) {
  TrackCursor(target);
}

bool DaoPageTools::Handles(std::string_view name) {
  constexpr std::array<std::string_view, 19> kNames = {
      "get_page_info",     "get_page_html",      "get_accessibility_tree",
      "query_elements",    "capture_screenshot", "click_element",
      "agent_click",       "click_by_ref",       "move_cursor",
      "highlight_element", "scroll_down",        "scroll_up",
      "scroll_to_element", "press_key_chord",    "type_text",
      "execute_script",    "fill_by_ref",        "wait_for_element",
      "upload_files",
  };
  return std::ranges::find(kNames, name) != kNames.end();
}

void DaoPageTools::Execute(std::string request_id,
                           std::string name,
                           content::WebContents* target,
                           url::Origin committed_origin,
                           int64_t document_sequence_number,
                           TargetResolver target_resolver,
                           base::DictValue arguments,
                           ResultCallback callback,
                           DaoBrowserToolCall::UploadPrompt upload_prompt) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (is_shutting_down_ || is_cancelling_) {
    std::move(callback).Run(ErrorResult(MakeDaoToolError(
        DaoToolErrorCode::kToolCancelled,
        "Page tool dispatcher is cancelling pending operations.")));
    return;
  }
  if (!target || !Handles(name) || operations_.contains(request_id)) {
    std::move(callback).Run(
        ErrorResult(InternalError("Page tool dispatch is unavailable.")));
    return;
  }

  base::WeakPtr<DaoPageTools> weak_this = weak_factory_.GetWeakPtr();
  base::WeakPtr<content::WebContents> weak_target = target->GetWeakPtr();
  auto resolved_target = target_resolver.Run();
  if (!weak_this) {
    std::move(callback).Run(ErrorResult(MakeDaoToolError(
        DaoToolErrorCode::kToolCancelled,
        "Page tool dispatcher was destroyed during target resolution.")));
    return;
  }
  if (!weak_target) {
    std::move(callback).Run(ErrorResult(MakeDaoToolError(
        DaoToolErrorCode::kTargetGone,
        "The page target was destroyed during target resolution.")));
    return;
  }
  target = weak_target.get();
  content::RenderFrameHost* primary_frame = target->GetPrimaryMainFrame();
  content::NavigationEntry* committed_entry =
      target->GetController().GetLastCommittedEntry();
  if (!resolved_target.has_value() || resolved_target.value() != target ||
      !primary_frame || !committed_entry) {
    DaoToolError error =
        resolved_target.has_value()
            ? MakeDaoToolError(
                  DaoToolErrorCode::kTargetGone,
                  "The page document is unavailable for this operation.")
            : std::move(resolved_target).error();
    std::move(callback).Run(ErrorResult(std::move(error)));
    return;
  }

  // Each operation authorizes the currently committed eligible document.
  // A completed navigation between operations is therefore a valid new
  // snapshot, while navigation after this point is rejected by the common
  // pre-dispatch and completion-side validation.
  committed_origin = primary_frame->GetLastCommittedOrigin();
  document_sequence_number =
      committed_entry->GetMainFrameDocumentSequenceNumber();

  auto operation = std::make_unique<Operation>(
      request_id, name, target, std::move(committed_origin),
      document_sequence_number, std::move(target_resolver),
      std::move(arguments), std::move(callback), weak_factory_.GetWeakPtr());
  if (name == "upload_files") {
    operation->upload =
        std::make_unique<Upload>(*operation, std::move(upload_prompt));
  }
  operations_.emplace(request_id, std::move(operation));

  if (name != "move_cursor") {
    weak_this = weak_factory_.GetWeakPtr();
    const bool attached = devtools_client_->AttachTo(target);
    if (!weak_this) {
      return;
    }
    if (!attached) {
      FinishError(request_id,
                  MakeDaoToolError(DaoToolErrorCode::kDevToolsAttachFailed,
                                   "Could not attach to the page target."));
      return;
    }
  }
  if (!FindOperation(request_id)) {
    return;
  }

  Operation* op = FindOperation(request_id);
  std::string cursor_element;
  if (name == "type_text" || name == "press_key_chord") {
    std::vector<content::WeakDocumentPtr> frames;
    content::RenderFrameHost* focused = op->target->GetFocusedFrame();
    for (auto* frame = focused ? focused : op->target->GetPrimaryMainFrame();
         frame; frame = frame->GetParent()) {
      frames.push_back(frame->GetWeakDocumentPtr());
    }
    std::ranges::reverse(frames);
    CollectFocusedCursorBounds(
        request_id, std::move(frames), base::ListValue(),
        base::BindOnce(&DaoPageTools::ExecuteAction, weak_factory_.GetWeakPtr(),
                       request_id));
    return;
  } else if (name == "scroll_down" || name == "scroll_up") {
    cursor_element = "document.documentElement";
  } else if (name == "click_element" || name == "highlight_element") {
    if (const std::string* selector = op->arguments.FindString("selector")) {
      cursor_element = "document.querySelector(" +
                       QuoteForJavaScript(*selector) + ")";
    }
  }
  if (ui_delegate_ && !cursor_element.empty()) {
    ShowActionCursor(
        request_id, std::move(cursor_element),
        base::BindOnce(&DaoPageTools::ExecuteAction, weak_factory_.GetWeakPtr(),
                       request_id));
    return;
  }
  ExecuteAction(request_id);
}

void DaoPageTools::ExecuteAction(std::string_view request_id) {
  Operation* operation = FindOperation(request_id);
  if (!operation) {
    return;
  }
  const std::string name = operation->name;
  if (name == "get_page_info") {
    ExecuteGetPageInfo(request_id);
  } else if (name == "get_page_html") {
    ExecuteGetPageHtml(request_id);
  } else if (name == "get_accessibility_tree") {
    ExecuteAccessibilityTree(request_id);
  } else if (name == "query_elements") {
    ExecuteQueryElements(request_id);
  } else if (name == "wait_for_element") {
    ExecuteWaitForElement(request_id);
  } else if (name == "capture_screenshot") {
    ExecuteCaptureScreenshot(request_id);
  } else if (name == "click_element") {
    ExecuteClickElement(request_id);
  } else if (name == "agent_click") {
    Operation* op = FindOperation(request_id);
    const std::string* selector = op->arguments.FindString("selector");
    if (!selector || selector->empty()) {
      FinishError(request_id, InvalidArgument("Selector must not be empty."));
      return;
    }
    ExecuteAnimatedClick(request_id, *selector);
  } else if (name == "click_by_ref" || name == "fill_by_ref" ||
             name == "upload_files") {
    ExecuteRefAction(request_id);
  } else if (name == "move_cursor") {
    ExecuteMoveCursor(request_id);
  } else if (name == "highlight_element") {
    ExecuteHighlightElement(request_id);
  } else if (name == "scroll_down" || name == "scroll_up") {
    ExecuteScroll(request_id, name == "scroll_up");
  } else if (name == "scroll_to_element") {
    ExecuteScrollToElement(request_id);
  } else if (name == "press_key_chord") {
    ExecutePressKeyChord(request_id);
  } else if (name == "type_text") {
    ExecuteTypeText(request_id);
  } else {
    ExecuteScript(request_id);
  }
}

void DaoPageTools::CollectFocusedCursorBounds(
    std::string_view request_id,
    std::vector<content::WeakDocumentPtr> frames,
    base::ListValue bounds,
    base::OnceClosure continuation) {
  if (!ValidateOperationTarget(request_id)) {
    return;
  }
  Operation* operation = FindOperation(request_id);
  content::RenderFrameHost* focused = operation->target->GetFocusedFrame();
  if (!focused) {
    focused = operation->target->GetPrimaryMainFrame();
  }
  if (!ui_delegate_ || frames.empty() ||
      frames.back().AsRenderFrameHostIfValid() != focused ||
      std::ranges::any_of(frames, [](const content::WeakDocumentPtr& frame) {
        return !frame.AsRenderFrameHostIfValid();
      })) {
    std::move(continuation).Run();
    return;
  }
  if (bounds.size() == frames.size()) {
    gfx::RectF visible;
    float x = 0, y = 0, sx = 1, sy = 1;
    for (size_t i = 0; i < bounds.size(); ++i) {
      const auto& rect = bounds[i].GetDict();
      gfx::RectF current(rect.FindDouble("left").value_or(0),
                         rect.FindDouble("top").value_or(0),
                         rect.FindDouble("width").value_or(0),
                         rect.FindDouble("height").value_or(0));
      current.Scale(sx, sy);
      current.Offset(x, y);
      if (i == 0) {
        visible = current;
      } else {
        visible.Intersect(current);
      }
      x += rect.FindDouble("frame_x").value_or(0) * sx;
      y += rect.FindDouble("frame_y").value_or(0) * sy;
      sx *= rect.FindDouble("scale_x").value_or(1);
      sy *= rect.FindDouble("scale_y").value_or(1);
    }
    const gfx::PointF point = visible.CenterPoint();
    base::WeakPtr<DaoPageTools> weak_this = weak_factory_.GetWeakPtr();
    if (!visible.IsEmpty() && std::isfinite(point.x()) &&
        std::isfinite(point.y())) {
      MoveActionCursor(request_id, point.x(), point.y());
    }
    if (weak_this && weak_this->ValidateOperationTarget(request_id)) {
      std::move(continuation).Run();
    }
    return;
  }

  // Read each focused document directly, including cross-origin child frames.
  content::RenderFrameHost* frame =
      frames[bounds.size()].AsRenderFrameHostIfValid();
  frame->ExecuteJavaScriptInIsolatedWorld(
      base::UTF8ToUTF16(WithCursorGeometry(kFocusedCursorScript)),
      base::BindOnce(
          [](base::WeakPtr<DaoPageTools> self, std::string request_id,
             std::vector<content::WeakDocumentPtr> frames,
             base::ListValue bounds, base::OnceClosure continuation,
             base::Value result) {
            if (!self || !self->ValidateOperationTarget(request_id)) {
              return;
            }
            if (!result.is_dict()) {
              std::move(continuation).Run();
              return;
            }
            bounds.Append(std::move(result));
            self->CollectFocusedCursorBounds(
                request_id, std::move(frames), std::move(bounds),
                std::move(continuation));
          },
          weak_factory_.GetWeakPtr(), std::string(request_id),
          std::move(frames), std::move(bounds), std::move(continuation)),
      ISOLATED_WORLD_ID_CHROME_INTERNAL);
}

void DaoPageTools::MoveActionCursor(std::string_view request_id,
                                   double x,
                                   double y,
                                   bool click) {
  Operation* operation = FindOperation(request_id);
  if (!operation || !ui_delegate_) {
    return;
  }
  operation->cursor_started = true;
  operation->waiting_for_cursor = true;
  // Feedback must not delay keyboard input and redirect focus.
  ui_delegate_->MoveCursor(
      operation->target.get(), x, y, std::nullopt,
      base::BindOnce(
          [](base::WeakPtr<DaoPageTools> self, std::string request_id,
             bool click, bool moved) {
            if (!self) {
              return;
            }
            Operation* operation =
                self->FindOperation(request_id);
            if (!operation) {
              return;
            }
            operation->cursor_started = moved;
            operation->waiting_for_cursor = false;
            if (moved) {
              self->TrackCursor(operation->target.get());
              if (click) {
                self->ui_delegate_->PlayClickRipple(operation->target.get());
              }
            }
            if (operation->pending_result) {
              self->Finish(
                  request_id,
                  std::move(*operation->pending_result));
            }
          },
          weak_factory_.GetWeakPtr(), std::string(request_id), click));
}

void DaoPageTools::ShowActionCursor(std::string_view request_id,
                                    std::string element_expression,
                                    base::OnceClosure continuation) {
  if (!ui_delegate_) {
    std::move(continuation).Run();
    return;
  }
  base::DictValue params;
  params.Set("expression", WithCursorGeometry(kActionCursorScript) + "(" +
                               element_expression + ")");
  params.Set("returnByValue", true);
  SendCommand(
      request_id, "Runtime.evaluate", std::move(params),
      base::BindOnce(
          [](base::WeakPtr<DaoPageTools> self, std::string request_id,
             base::OnceClosure continuation,
             DaoDevToolsClient::CommandResult result) {
            if (!self) {
              return;
            }
            Operation* operation = self->FindOperation(request_id);
            if (!operation) {
              return;
            }
            std::optional<std::string> json = RemoteString(result);
            std::optional<base::Value> parsed =
                json ? base::JSONReader::Read(*json, base::JSON_PARSE_RFC)
                     : std::nullopt;
            if (parsed && parsed->is_dict()) {
              const auto x = parsed->GetDict().FindDouble("x");
              const auto y = parsed->GetDict().FindDouble("y");
              if (x && y && std::isfinite(*x) && std::isfinite(*y)) {
                self->MoveActionCursor(request_id, *x, *y);
              }
            }
            if (self && self->ValidateOperationTarget(request_id)) {
              std::move(continuation).Run();
            }
          },
          weak_factory_.GetWeakPtr(), std::string(request_id),
          std::move(continuation)));
}

bool DaoPageTools::Cancel(std::string_view request_id, DaoToolError error) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (is_shutting_down_ || is_cancelling_) {
    return false;
  }
  return CancelInternal(request_id, std::move(error));
}

bool DaoPageTools::CancelInternal(std::string_view request_id,
                                  DaoToolError error) {
  auto it = operations_.find(request_id);
  if (it == operations_.end()) {
    return false;
  }
  std::unique_ptr<Operation> operation = std::move(it->second);
  operations_.erase(it);
  CancelCursorState(operation.get());
  CleanupOperation(operation.get());
  DaoBrowserToolResult result;
  result.error = std::move(error);
  std::move(operation->callback).Run(std::move(result));
  return true;
}

void DaoPageTools::CancelAll(DaoToolError error) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (is_cancelling_) {
    return;
  }
  is_cancelling_ = true;
  base::WeakPtr<DaoPageTools> weak_this = weak_factory_.GetWeakPtr();
  std::vector<std::string> request_ids;
  request_ids.reserve(operations_.size());
  for (const auto& [request_id, _] : operations_) {
    request_ids.push_back(request_id);
  }
  for (const std::string& request_id : request_ids) {
    CancelInternal(request_id, error);
    if (!weak_this) {
      return;
    }
  }
  if (weak_this) {
    weak_this->is_cancelling_ = false;
  }
}

void DaoPageTools::ClearHighlights(content::WebContents* target) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (!target) {
    return;
  }
  std::vector<HighlightEntry> retained;
  retained.reserve(highlighted_targets_.size());
  for (HighlightEntry& entry : highlighted_targets_) {
    if (!entry.target) {
      continue;
    }
    if (entry.target.get() == target) {
      QueueHighlightCleanup(entry.target, std::move(entry.generation));
    } else {
      retained.push_back(std::move(entry));
    }
  }
  highlighted_targets_ = std::move(retained);
}

void DaoPageTools::ClearAllHighlights() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  std::vector<HighlightEntry> targets = std::move(highlighted_targets_);
  highlighted_targets_.clear();
  for (HighlightEntry& entry : targets) {
    if (entry.target) {
      QueueHighlightCleanup(entry.target, std::move(entry.generation));
    }
  }
}

void DaoPageTools::QueueHighlightCleanup(
    base::WeakPtr<content::WebContents> target,
    std::string generation) {
  highlight_cleanup_queue_->Queue(std::move(target), std::move(generation));
}

void DaoPageTools::ClearCursors() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  std::vector<base::WeakPtr<content::WebContents>> targets =
      std::move(cursor_targets_);
  cursor_targets_.clear();
  if (!ui_delegate_) {
    return;
  }
  for (const base::WeakPtr<content::WebContents>& target : targets) {
    if (target) {
      ui_delegate_->CancelCursor(target.get());
    }
  }
}

DaoPageTools::Operation* DaoPageTools::FindOperation(
    std::string_view request_id) {
  auto it = operations_.find(request_id);
  return it == operations_.end() ? nullptr : it->second.get();
}

int DaoPageTools::SendCommand(std::string_view request_id,
                              std::string method,
                              base::DictValue params,
                              DaoDevToolsClient::ResponseCallback callback) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (is_shutting_down_ || is_cancelling_) {
    return 0;
  }
  if (!FindOperation(request_id)) {
    return 0;
  }
  base::WeakPtr<DaoPageTools> weak_this = weak_factory_.GetWeakPtr();
  if (!ValidateOperationTarget(request_id)) {
    return 0;
  }
  if (!weak_this) {
    return 0;
  }
  Operation* operation = FindOperation(request_id);
  if (!operation) {
    return 0;
  }
  const bool is_runtime_evaluate = method == "Runtime.evaluate";
  DaoDevToolsClient::ResponseCallback guarded_callback = base::BindOnce(
      [](base::WeakPtr<DaoPageTools> self, std::string request_id,
         bool is_runtime_evaluate, DaoDevToolsClient::ResponseCallback callback,
         DaoDevToolsClient::CommandResult result) {
        if (!self || !self->ValidateOperationTarget(request_id)) {
          return;
        }
        if (is_runtime_evaluate) {
          result = DecodeRuntimeEvaluate(std::move(result));
        }
        std::move(callback).Run(std::move(result));
      },
      weak_factory_.GetWeakPtr(), std::string(request_id), is_runtime_evaluate,
      std::move(callback));
  weak_this = weak_factory_.GetWeakPtr();
  DaoDevToolsClient* devtools_client = devtools_client_;
  int command_id = devtools_client_->SendCommand(
      std::move(method), std::move(params), std::move(guarded_callback));
  if (!weak_this) {
    if (command_id > 0) {
      devtools_client->CancelCommand(
          command_id,
          MakeDaoToolError(
              DaoToolErrorCode::kToolCancelled,
              "Page tool dispatcher was destroyed while sending a command."));
    }
    return command_id;
  }
  operation = FindOperation(request_id);
  if (operation && command_id > 0) {
    operation->command_ids.insert(command_id);
  }
  return command_id;
}

void DaoPageTools::Finish(std::string_view request_id,
                          DaoBrowserToolResult result) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  auto it = operations_.find(request_id);
  if (it == operations_.end()) {
    return;
  }
  // Keep sequential tools from overtaking feedback, without delaying input.
  if (!result.error && it->second->waiting_for_cursor) {
    it->second->pending_result = std::move(result);
    return;
  }
  std::unique_ptr<Operation> operation = std::move(it->second);
  operations_.erase(it);
  if (result.error) {
    CancelCursorState(operation.get());
  }
  CleanupOperation(operation.get());
  result.ok = !result.error.has_value();
  std::move(operation->callback).Run(std::move(result));
}

void DaoPageTools::FinishSuccess(std::string_view request_id,
                                 base::Value data) {
  DaoBrowserToolResult result;
  result.ok = true;
  result.data = std::move(data);
  Finish(request_id, std::move(result));
}

void DaoPageTools::FinishError(std::string_view request_id,
                               DaoToolError error) {
  Finish(request_id, ErrorResult(std::move(error)));
}

void DaoPageTools::CleanupOperation(Operation* operation) {
  operation->script_callback.Cancel();
  operation->StopScriptObservation();
  ReleaseLock(operation);
  ClearTemporaryHighlight(operation);
  if (operation && operation->name == "highlight_element" &&
      !operation->persistent_highlight_committed &&
      !operation->highlight_generation.empty()) {
    std::erase_if(
        highlighted_targets_, [operation](const HighlightEntry& entry) {
          return !entry.target ||
                 (entry.target.get() == operation->target.get() &&
                  entry.generation == operation->highlight_generation);
        });
    QueueHighlightCleanup(operation->target, operation->highlight_generation);
  }
  const std::set<int> command_ids = std::move(operation->command_ids);
  for (int command_id : command_ids) {
    devtools_client_->CancelCommand(
        command_id, MakeDaoToolError(DaoToolErrorCode::kToolCancelled,
                                     "Page tool command is no longer active."));
  }
  operation->upload.reset();
}

void DaoPageTools::CancelCursorState(Operation* operation) {
  if (!operation || !operation->target || !ui_delegate_ ||
      (!operation->cursor_started && operation->name != "move_cursor" &&
       operation->name != "agent_click" &&
       operation->name != "click_by_ref")) {
    return;
  }
  ui_delegate_->CancelCursor(operation->target.get());
  std::erase_if(cursor_targets_,
                [target = operation->target](
                    const base::WeakPtr<content::WebContents>& entry) {
                  return !entry || entry.get() == target.get();
                });
}

void DaoPageTools::TrackCursor(content::WebContents* target) {
  if (!target) {
    return;
  }
  const auto tracked =
      std::find_if(cursor_targets_.begin(), cursor_targets_.end(),
                   [target](const base::WeakPtr<content::WebContents>& entry) {
                     return entry && entry.get() == target;
                   });
  if (tracked == cursor_targets_.end()) {
    cursor_targets_.push_back(target->GetWeakPtr());
  }
}

bool DaoPageTools::ValidateOperationTarget(std::string_view request_id) {
  Operation* operation = FindOperation(request_id);
  if (!operation) {
    return false;
  }
  if (!operation->target) {
    FinishError(request_id,
                MakeDaoToolError(DaoToolErrorCode::kTargetGone,
                                 "Page target is no longer available."));
    return false;
  }
  if (operation->target_resolver) {
    TargetResolver target_resolver = operation->target_resolver;
    base::WeakPtr<content::WebContents> expected_target = operation->target;
    base::WeakPtr<DaoPageTools> weak_this = weak_factory_.GetWeakPtr();
    operation = nullptr;
    auto eligible_target = target_resolver.Run();
    if (!weak_this) {
      return false;
    }
    operation = FindOperation(request_id);
    if (!operation) {
      return false;
    }
    if (!eligible_target.has_value()) {
      FinishError(request_id, std::move(eligible_target).error());
      return false;
    }
    if (!expected_target || operation->target.get() != expected_target.get() ||
        eligible_target.value() != operation->target.get()) {
      FinishError(
          request_id,
          MakeDaoToolError(DaoToolErrorCode::kTargetGone,
                           "The authorized browser target changed during the "
                           "operation."));
      return false;
    }
  }
  content::RenderFrameHost* primary_main_frame =
      operation->target->GetPrimaryMainFrame();
  const content::NavigationEntry* entry =
      operation->target->GetController().GetLastCommittedEntry();
  if (!primary_main_frame || !entry) {
    FinishError(
        request_id,
        MakeDaoToolError(DaoToolErrorCode::kTargetGone,
                         "The authorized page document is unavailable."));
    return false;
  }
  if (primary_main_frame->GetLastCommittedOrigin() !=
      operation->committed_origin) {
    FinishError(request_id,
                MakeDaoToolError(DaoToolErrorCode::kTargetForbidden,
                                 "The authorized page origin changed during "
                                 "the operation."));
    return false;
  }
  if (entry->GetMainFrameDocumentSequenceNumber() !=
      operation->document_sequence_number) {
    FinishError(request_id,
                MakeDaoToolError(DaoToolErrorCode::kTargetForbidden,
                                 "The authorized page document changed during "
                                 "the operation."));
    return false;
  }
  if (operation->upload &&
      (!operation->upload->host ||
       devtools_client_->agent_host() != operation->upload->host ||
       operation->upload->host->GetWebContents() != operation->target.get())) {
    FinishError(request_id, MakeDaoToolError(DaoToolErrorCode::kTargetGone,
                                             "The upload target changed."));
    return false;
  }
  return true;
}

bool DaoPageTools::AcquireLock(Operation* operation) {
  if (!operation || !operation->target || !ui_delegate_) {
    return false;
  }
  for (auto it = lock_entries_.begin(); it != lock_entries_.end();) {
    if (!it->target) {
      it = lock_entries_.erase(it);
      continue;
    }
    if (it->target.get() == operation->target.get()) {
      ++it->owners;
      operation->owns_lock = true;
      return true;
    }
    ++it;
  }
  if (ui_delegate_->IsTargetLocked(operation->target.get())) {
    return false;
  }
  ui_delegate_->LockTarget(operation->target.get());
  lock_entries_.push_back({operation->target, 1});
  operation->owns_lock = true;
  return true;
}

void DaoPageTools::ReleaseLock(Operation* operation) {
  if (!operation || !operation->owns_lock) {
    return;
  }
  operation->owns_lock = false;
  for (auto it = lock_entries_.begin(); it != lock_entries_.end(); ++it) {
    if (it->target.get() != operation->target.get()) {
      continue;
    }
    if (--it->owners == 0) {
      if (it->target) {
        ui_delegate_->UnlockTarget(it->target.get());
      }
      lock_entries_.erase(it);
    }
    return;
  }
}

void DaoPageTools::ClearTemporaryHighlight(Operation* operation) {
  if (!operation || !operation->temporary_highlight) {
    return;
  }
  operation->temporary_highlight = false;
  if (operation->target && !operation->highlight_generation.empty()) {
    QueueHighlightCleanup(operation->target,
                          std::move(operation->highlight_generation));
  }
}

void DaoPageTools::ExecuteGetPageInfo(std::string_view request_id) {
  base::DictValue params;
  params.Set("expression",
             "(() => document.querySelector('meta[name=\"description\" i]')"
             "?.getAttribute('content') || '')()");
  params.Set("returnByValue", true);
  SendCommand(
      request_id, "Runtime.evaluate", std::move(params),
      base::BindOnce(
          [](base::WeakPtr<DaoPageTools> self, std::string request_id,
             DaoDevToolsClient::CommandResult result) {
            if (!self) {
              return;
            }
            Operation* operation = self->FindOperation(request_id);
            if (!operation || !operation->target) {
              self->FinishError(
                  request_id,
                  MakeDaoToolError(DaoToolErrorCode::kTargetGone,
                                   "Page target is no longer available."));
              return;
            }
            if (!result.has_value()) {
              self->FinishError(request_id, std::move(result).error());
              return;
            }
            base::DictValue data;
            data.Set("url", operation->target->GetURL().spec());
            data.Set("title", base::UTF16ToUTF8(operation->target->GetTitle()));
            data.Set("description",
                     RemoteString(result).value_or(std::string()));
            data.Set("tab_id",
                     GetOrCreateSidebarTabId(operation->target.get()));
            self->FinishSuccess(request_id, base::Value(std::move(data)));
          },
          weak_factory_.GetWeakPtr(), std::string(request_id)));
}

void DaoPageTools::ExecuteGetPageHtml(std::string_view request_id) {
  Operation* operation = FindOperation(request_id);
  if (!operation || !operation->target) {
    return;
  }
  const std::string url = operation->target->GetURL().spec();
  const std::string title = base::UTF16ToUTF8(operation->target->GetTitle());
  base::DictValue params;
  params.Set("expression", "document.documentElement.outerHTML");
  params.Set("returnByValue", true);
  SendCommand(
      request_id, "Runtime.evaluate", std::move(params),
      base::BindOnce(
          [](base::WeakPtr<DaoPageTools> self, std::string request_id,
             std::string url, std::string title,
             DaoDevToolsClient::CommandResult result) {
            if (!self) {
              return;
            }
            if (!result.has_value()) {
              self->FinishError(request_id, std::move(result).error());
              return;
            }
            std::optional<std::string> html = RemoteString(result);
            if (!html) {
              self->FinishError(request_id,
                                InternalError("Failed to read page HTML."));
              return;
            }
            const bool truncated = TruncatePageText(&*html);
            base::DictValue data;
            data.Set("url", url);
            data.Set("title", title);
            data.Set("html", std::move(*html));
            if (truncated) {
              data.Set("truncated", true);
            }
            self->FinishSuccess(request_id, base::Value(std::move(data)));
          },
          weak_factory_.GetWeakPtr(), std::string(request_id), url, title));
}

void DaoPageTools::ExecuteAccessibilityTree(std::string_view request_id) {
  ExecuteAccessibilitySnapshot(request_id, false);
}

void DaoPageTools::ExecuteQueryElements(std::string_view request_id) {
  ExecuteAccessibilitySnapshot(request_id, true);
}

void DaoPageTools::ExecuteWaitForElement(std::string_view request_id) {
  Operation* operation = FindOperation(request_id);
  const int timeout_ms =
      operation->arguments.FindInt("timeout_ms").value_or(10000);
  if (timeout_ms < 1 || timeout_ms > 30000) {
    FinishError(request_id, InvalidArgument("Invalid element wait timeout."));
    return;
  }
  operation->wait_deadline.Start(
      FROM_HERE, base::Milliseconds(timeout_ms),
      base::BindOnce(&DaoPageTools::FinishError, weak_factory_.GetWeakPtr(),
                     std::string(request_id),
                     MakeDaoToolError(DaoToolErrorCode::kToolTimeout,
                                      "Element wait timed out.")));
  ExecuteAccessibilitySnapshot(request_id, true);
}

void DaoPageTools::ExecuteAccessibilitySnapshot(std::string_view request_id,
                                                bool query) {
  Operation* operation = FindOperation(request_id);
  if (!operation) {
    return;
  }
  const std::string filter = operation->arguments.FindString("filter")
                                 ? *operation->arguments.FindString("filter")
                                 : "interactive";
  if (query) {
    const std::optional<int> max_results =
        operation->arguments.FindInt("max_results");
    const std::optional<int> require_count =
        operation->arguments.FindInt("require_count");
    if ((max_results && (*max_results < 1 || *max_results > 100)) ||
        (require_count && *require_count < 0)) {
      FinishError(request_id,
                  InvalidArgument("Invalid query result count constraint."));
      return;
    }
    if (const base::DictValue* scope = operation->arguments.FindDict("scope")) {
      if (const std::string* ref_id = scope->FindString("ref_id")) {
        const std::string* document_id = scope->FindString("document_id");
        const std::string* snapshot_id = scope->FindString("snapshot_id");
        const std::string expected_document_id =
            "document-" +
            base::NumberToString(operation->document_sequence_number);
        if (ref_id->empty() || !document_id ||
            *document_id != expected_document_id || !snapshot_id ||
            snapshot_id->empty()) {
          FinishError(request_id,
                      InvalidArgument(
                          "A current ref_id, document_id, and snapshot_id are "
                          "required for ref scope."));
          return;
        }
      }
    }
  }
  operation->snapshot_id =
      "snapshot-" + base::Uuid::GenerateRandomV4().AsLowercaseString();
  operation->document_id =
      "document-" + base::NumberToString(operation->document_sequence_number);
  std::string query_json = "null";
  if (query) {
    base::JSONWriter::Write(base::Value(operation->arguments.Clone()),
                            &query_json);
  }
  base::DictValue params;
  params.Set("expression",
             WithSnapshotHelpers(kAccessibilityTreeScript) + "(" +
                 QuoteForJavaScript(filter) + "," + query_json + "," +
                 QuoteForJavaScript(operation->snapshot_id) + "," +
                 (operation->name == "wait_for_element" ? "true" : "false") +
                 ")");
  params.Set("returnByValue", true);
  SendCommand(
      request_id, "Runtime.evaluate", std::move(params),
      base::BindOnce(
          [](base::WeakPtr<DaoPageTools> self, std::string request_id,
             DaoDevToolsClient::CommandResult result) {
            if (!self) {
              return;
            }
            if (!result.has_value()) {
              self->FinishError(request_id, std::move(result).error());
              return;
            }
            std::optional<std::string> value = RemoteString(result);
            if (!value) {
              self->FinishError(
                  request_id,
                  InternalError("Accessibility tree evaluation failed."));
              return;
            }
            std::optional<base::Value> parsed =
                base::JSONReader::Read(*value, base::JSON_PARSE_RFC);
            if (parsed && parsed->is_dict()) {
              if (const std::string* error =
                      parsed->GetDict().FindString("error")) {
                self->FinishError(request_id, InvalidArgument(*error));
                return;
              }
              Operation* operation = self->FindOperation(request_id);
              if (!operation) {
                return;
              }
              if (operation->name == "wait_for_element" &&
                  parsed->GetDict().FindBool("pending").value_or(false)) {
                // ponytail: bounded 100 ms polling; use DOM events if profiling
                // shows repeated semantic scans dominate wait cost.
                operation->wait_poll.Start(
                    FROM_HERE, base::Milliseconds(100),
                    base::BindOnce(&DaoPageTools::ExecuteAccessibilitySnapshot,
                                   self, request_id, true));
                return;
              }
              parsed->GetDict().Set("document_id", operation->document_id);
              parsed->GetDict().Set("snapshot_id", operation->snapshot_id);
              self->FinishSuccess(request_id, std::move(*parsed));
              return;
            }
            self->FinishSuccess(request_id, base::Value(base::DictValue().Set(
                                                "tree", std::move(*value))));
          },
          weak_factory_.GetWeakPtr(), std::string(request_id)));
}

void DaoPageTools::ExecuteRefAction(std::string_view request_id,
                                   bool animate_cursor) {
  Operation* operation = FindOperation(request_id);
  if (!operation) {
    return;
  }
  const std::string* ref_id = operation->arguments.FindString("ref_id");
  const std::string* document_id =
      operation->arguments.FindString("document_id");
  const std::string* snapshot_id =
      operation->arguments.FindString("snapshot_id");
  const std::string expected_document_id =
      "document-" + base::NumberToString(operation->document_sequence_number);
  if (!ref_id || ref_id->empty() || !document_id ||
      *document_id != expected_document_id || !snapshot_id ||
      snapshot_id->empty()) {
    FinishError(
        request_id,
        InvalidArgument(
            "A current ref_id, document_id, and snapshot_id are required."));
    return;
  }
  if (operation->upload) {
    operation->upload->Start();
    return;
  }
  const bool fill = operation->name == "fill_by_ref";
  const bool animate = animate_cursor && ui_delegate_;
  const std::string* text = operation->arguments.FindString("text");
  if (fill && !text) {
    FinishError(request_id, InvalidArgument("Fill text is required."));
    return;
  }
  std::string preconditions_json = "{}";
  if (const base::DictValue* preconditions =
          operation->arguments.FindDict("preconditions")) {
    base::JSONWriter::Write(base::Value(preconditions->Clone()),
                            &preconditions_json);
  }
  const std::string script = WithSnapshotHelpers(R"js(
(function(refId, snapshotId, preconditions, fill, text, animate) {
  function fail(message) { return JSON.stringify({error: message}); }
  function visible(el) {
    if (el.offsetWidth === 0 && el.offsetHeight === 0) return false;
    var style = getComputedStyle(el);
    return style.display !== 'none' && style.visibility !== 'hidden';
  }
  function role(el) {
    if (isFileInput(el)) return 'file';
    var role = el.getAttribute('role');
    if (role) return role;
    if (isEditingHost(el)) return 'textbox';
    var tag = el.tagName.toLowerCase();
    var map = {
      a:'link', button:'button', input:'textbox', select:'combobox',
      textarea:'textbox', img:'image', nav:'navigation', main:'main',
      header:'banner', footer:'contentinfo', aside:'complementary',
      form:'form', table:'table', tr:'row', td:'cell', th:'columnheader',
      ul:'list', ol:'list', li:'listitem', h1:'heading', h2:'heading',
      h3:'heading', h4:'heading', h5:'heading', h6:'heading',
      details:'group', summary:'button', dialog:'dialog',
      section:'region', article:'article'
    };
    if (tag === 'input') {
      var t = (el.type || 'text').toLowerCase();
      if (t === 'checkbox') return 'checkbox';
      if (t === 'radio') return 'radio';
      if (t === 'submit' || t === 'button' || t === 'reset') return 'button';
      if (t === 'range') return 'slider';
      return 'textbox';
    }
    return map[tag] || 'generic';
  }
  if (document.documentElement.getAttribute('data-dao-snapshot') !== snapshotId) {
    return fail('The page snapshot is stale.');
  }
  var matches = Array.from(document.querySelectorAll('[data-dao-ref]')).filter(function(candidate) {
    return candidate.getAttribute('data-dao-ref') === refId;
  });
  if (matches.length !== 1) return fail('The referenced element is missing or ambiguous.');
  var el = matches[0];
  function checkPreconditions() {
    if (preconditions.in_viewport) {
      var bounds = el.getBoundingClientRect();
      if (bounds.bottom <= 0 || bounds.top >= innerHeight ||
          bounds.right <= 0 || bounds.left >= innerWidth) {
        return fail('The viewport precondition failed.');
      }
    }
    if (preconditions.sensitive === false && sensitiveField(el)) {
      return fail('The sensitive field precondition failed.');
    }
    if (preconditions.name !== undefined && compactName(el) !== preconditions.name) {
      return fail('The name precondition failed.');
    }
    if (preconditions.value !== undefined && fieldValue(el) !== preconditions.value) {
      return fail('The value precondition failed.');
    }
    if (preconditions.href !== undefined && el.href !== preconditions.href) {
      return fail('The link precondition failed.');
    }
    if (preconditions.checked !== undefined && el.checked !== preconditions.checked) {
      return fail('The checked precondition failed.');
    }
    if (preconditions.url !== undefined && location.href !== preconditions.url) {
      return fail('The URL precondition failed.');
    }
    if (preconditions.visible !== undefined && visible(el) !== preconditions.visible) {
      return fail('The visibility precondition failed.');
    }
    if (preconditions.enabled !== undefined && isEnabled(el) !== preconditions.enabled) {
      return fail('The enabled precondition failed.');
    }
    if (preconditions.text !== undefined &&
        elementText(el) !== preconditions.text) {
      return fail('The text precondition failed.');
    }
    if (preconditions.role !== undefined && role(el) !== preconditions.role) {
      return fail('The role precondition failed.');
    }
    if (preconditions.ancestor_ref !== undefined) {
      var ancestor = el.parentElement;
      while (ancestor && ancestor.getAttribute('data-dao-ref') !== preconditions.ancestor_ref) {
        ancestor = ancestor.parentElement;
      }
      if (!ancestor) return fail('The ancestor precondition failed.');
    }
    return null;
  }
  var failed = checkPreconditions();
  if (failed) return failed;
  function cursorBounds() {
    var bounds = el.getBoundingClientRect();
    if (fill) {
      return JSON.stringify(visibleCursorBounds(el) || {skip_cursor: true});
    }
    return JSON.stringify({left: bounds.left, top: bounds.top,
                           width: bounds.width, height: bounds.height});
  }
  if (fill) {
    if (!isTextField(el)) {
      return fail('Fill requires a text input, textarea, or contenteditable host.');
    }
    if (!visible(el) || !isWritableField(el)) {
      return fail('The field must be visible, enabled, and writable.');
    }
    var richText = isEditingHost(el);
    if (richText) text = normalizeEditorText(text);
    function hasRequestedValue() {
      // A matching text value alone does not prove embedded content was removed.
      return fieldValue(el) === text && (!richText || !el.querySelector(
        'img,hr,svg,canvas,video,audio,iframe,object,embed,input,textarea,select,button,[contenteditable="false" i]'));
    }
    el.focus();
    function selectContents() {
      if (!richText) { el.select(); return; }
      var range = document.createRange();
      range.selectNodeContents(el);
      var selection = window.getSelection();
      selection.removeAllRanges();
      selection.addRange(range);
    }
    function checkField() {
      if (!el.isConnected || document.activeElement !== el ||
          isEditingHost(el) !== richText ||
          el.getAttribute('data-dao-ref') !== refId ||
          document.documentElement.getAttribute('data-dao-snapshot') !== snapshotId ||
          !visible(el) || !isWritableField(el)) {
        return fail('The field changed or lost focus before filling.');
      }
      return checkPreconditions();
    }
    failed = checkField();
    if (failed) return failed;
    if (animate) return cursorBounds();
    selectContents();
    failed = checkField();
    if (failed) return failed;
    // Use Chromium's editor so input events and controlled form state update.
    // Keep validation and editing in one task: a second CDP call could type
    // into a different field after a focus handler or timer redirects focus.
    if (!hasRequestedValue()) {
      // execCommand emits trusted input, but no beforeinput. Give the page a
      // cancelable notification before editing; this notification is synthetic.
      if (!el.dispatchEvent(new InputEvent('beforeinput', {
        bubbles: true, cancelable: true, composed: true,
        inputType: text ? 'insertText' : 'deleteContentBackward',
        data: text || null
      }))) {
        return fail('The page canceled filling the field.');
      }
      failed = checkField();
      if (failed) return failed;
      selectContents();
      failed = checkField();
      if (failed) return failed;
      // insertText can leave adjacent ordinary spaces that normal CSS collapses.
      // Preserve those runs as Chromium does when typing spaces individually.
      var insertedText = richText &&
          !['pre','pre-wrap','break-spaces'].includes(getComputedStyle(el).whiteSpace) ?
          text.replace(/ (?= )/g, '\u00a0') : text;
      document.execCommand(text ? 'insertText' : 'delete', false, insertedText);
    }
    if (!el.isConnected || !hasRequestedValue()) {
      return fail('The field did not retain the requested value.');
    }
    return JSON.stringify({filled: true, ref_id: refId});
  }
  if (animate) return cursorBounds();
  el.click();
  return JSON.stringify({clicked: true, ref_id: refId});
})
)js") + "(" + QuoteForJavaScript(*ref_id) +
                             "," + QuoteForJavaScript(*snapshot_id) + "," +
                             preconditions_json + "," +
                             (fill ? "true" : "false") + "," +
                             QuoteForJavaScript(text ? *text : "") + "," +
                             (animate ? "true" : "false") + ")";
  base::DictValue params;
  params.Set("expression", script);
  params.Set("returnByValue", true);
  if (!animate && ui_delegate_ && ui_delegate_->GrantsUserActivation()) {
    params.Set("userGesture", true);
  }
  SendCommand(request_id, "Runtime.evaluate", std::move(params),
              base::BindOnce(
                  [](base::WeakPtr<DaoPageTools> self, std::string request_id,
                     bool animate,
                     DaoDevToolsClient::CommandResult result) {
                    if (!self) {
                      return;
                    }
                    if (!result.has_value()) {
                      self->FinishError(request_id, std::move(result).error());
                      return;
                    }
                    std::optional<std::string> json = RemoteString(result);
                    std::optional<base::Value> parsed =
                        json ? base::JSONReader::Read(*json,
                                                      base::JSON_PARSE_RFC)
                             : std::nullopt;
                    if (!parsed || !parsed->is_dict()) {
                      self->FinishError(
                          request_id,
                          InternalError("Guarded action evaluation failed."));
                      return;
                    }
                    if (const std::string* error =
                            parsed->GetDict().FindString("error")) {
                      self->FinishError(request_id, InvalidArgument(*error));
                      return;
                    }
                    Operation* operation = self->FindOperation(request_id);
                    if (!operation) {
                      return;
                    }
                    if (animate) {
                      const base::DictValue& rect = parsed->GetDict();
                      if (rect.FindBool("skip_cursor").value_or(false)) {
                        self->ExecuteRefAction(request_id, false);
                        return;
                      }
                      const auto left = rect.FindDouble("left");
                      const auto top = rect.FindDouble("top");
                      const auto width = rect.FindDouble("width");
                      const auto height = rect.FindDouble("height");
                      if (!left || !top || !width || !height) {
                        self->FinishError(
                            request_id, InternalError("Invalid action bounds."));
                        return;
                      }
                      const gfx::RectF bounds(*left, *top, *width, *height);
                      const gfx::PointF center = bounds.CenterPoint();
                      operation->cursor_started = true;
                      self->ui_delegate_->MoveCursor(
                          operation->target.get(), center.x(), center.y(),
                          operation->name == "fill_by_ref"
                              ? std::nullopt
                              : std::make_optional(bounds),
                          base::BindOnce(
                              [](base::WeakPtr<DaoPageTools> self,
                                 std::string request_id, bool moved) {
                                if (!self) {
                                  return;
                                }
                                Operation* operation =
                                    self->FindOperation(request_id);
                                if (!operation) {
                                  return;
                                }
                                operation->cursor_started = moved;
                                if (!self->ValidateOperationTarget(request_id)) {
                                  return;
                                }
                                operation = self->FindOperation(request_id);
                                operation->ref_cursor_moved = moved;
                                if (moved) {
                                  self->TrackCursor(operation->target.get());
                                }
                                // Revalidate after animation before acting.
                                self->ExecuteRefAction(request_id, false);
                              },
                              self, request_id));
                      return;
                    }
                    if (operation->ref_cursor_moved && self->ui_delegate_ &&
                        operation->name == "click_by_ref") {
                      self->ui_delegate_->PlayClickRipple(
                          operation->target.get());
                    }
                    self->FinishSuccess(request_id, std::move(*parsed));
                  },
                  weak_factory_.GetWeakPtr(), std::string(request_id), animate));
}

void DaoPageTools::ExecuteCaptureScreenshot(std::string_view request_id) {
  Operation* operation = FindOperation(request_id);
  base::DictValue params;
  params.Set("format", "jpeg");
  params.Set("quality", 60);
  if (const base::DictValue* clip = operation->arguments.FindDict("clip")) {
    const std::optional<double> x = clip->FindDouble("x");
    const std::optional<double> y = clip->FindDouble("y");
    const std::optional<double> width = clip->FindDouble("width");
    const std::optional<double> height = clip->FindDouble("height");
    const double scale = clip->FindDouble("scale").value_or(1.0);
    if (!x || !y || !width || !height || *width <= 0 || *height <= 0 ||
        scale <= 0) {
      FinishError(request_id, InvalidArgument("Invalid screenshot clip."));
      return;
    }
    params.Set("clip", base::DictValue()
                           .Set("x", *x)
                           .Set("y", *y)
                           .Set("width", *width)
                           .Set("height", *height)
                           .Set("scale", scale));
  }
  SendCommand(
      request_id, "Page.captureScreenshot", std::move(params),
      base::BindOnce(
          [](base::WeakPtr<DaoPageTools> self, std::string request_id,
             DaoDevToolsClient::CommandResult response) {
            if (!self) {
              return;
            }
            if (!response.has_value()) {
              self->FinishError(request_id, std::move(response).error());
              return;
            }
            const std::string* data =
                response->is_dict() ? response->GetDict().FindString("data")
                                    : nullptr;
            if (!data) {
              self->FinishError(
                  request_id,
                  InternalError("No screenshot data was returned."));
              return;
            }
            DaoBrowserToolResult result;
            result.ok = true;
            result.data = base::Value(
                base::DictValue().Set("data", *data).Set("format", "jpeg"));
            result.media =
                DaoToolMedia{.mime_type = "image/jpeg", .data = *data};
            self->Finish(request_id, std::move(result));
          },
          weak_factory_.GetWeakPtr(), std::string(request_id)));
}

void DaoPageTools::ExecuteClickElement(std::string_view request_id) {
  Operation* operation = FindOperation(request_id);
  const std::string* selector = operation->arguments.FindString("selector");
  if (!selector || selector->empty()) {
    FinishError(request_id, InvalidArgument("Selector must not be empty."));
    return;
  }
  const std::string selector_copy = *selector;
  if (!ValidateOperationTarget(request_id)) {
    return;
  }
  const std::string script =
      "(() => { const el = document.querySelector(" +
      QuoteForJavaScript(selector_copy) +
      "); if (!el) return 'element not found'; el.click(); return 'clicked'; "
      "})()";
  base::DictValue params;
  params.Set("expression", script);
  params.Set("returnByValue", true);
  SendCommand(
      request_id, "Runtime.evaluate", std::move(params),
      base::BindOnce(
          [](base::WeakPtr<DaoPageTools> self, std::string request_id,
             DaoDevToolsClient::CommandResult response) {
            if (!self) {
              return;
            }
            if (!response.has_value()) {
              self->FinishError(request_id, std::move(response).error());
              return;
            }
            self->FinishSuccess(
                request_id,
                base::Value(base::DictValue().Set(
                    "result", RemoteString(response).value_or(std::string()))));
          },
          weak_factory_.GetWeakPtr(), std::string(request_id)));
}

void DaoPageTools::ExecuteAnimatedClick(std::string_view request_id,
                                        std::string selector) {
  if (!FindOperation(request_id) || !ValidateOperationTarget(request_id)) {
    return;
  }
  Operation* operation = FindOperation(request_id);
  if (!operation) {
    return;
  }
  operation->temporary_highlight = true;
  operation->highlight_generation = NewHighlightGeneration();
  const std::string script =
      std::string(kHighlightInjectScript) +
      "; (() => { const selector = " + QuoteForJavaScript(selector) +
      "; const el = document.querySelector(selector);"
      "if (!el) return JSON.stringify({error:'element not found'});"
      "window.__dao_agent__.showHighlight(selector," +
      QuoteForJavaScript(operation->highlight_generation) +
      ");"
      "const r = el.getBoundingClientRect();"
      "return JSON.stringify({x:r.left+r.width/2,y:r.top+r.height/2}); })()";
  base::DictValue params;
  params.Set("expression", script);
  params.Set("returnByValue", true);
  SendCommand(
      request_id, "Runtime.evaluate", std::move(params),
      base::BindOnce(&DaoPageTools::OnAnimatedClickBounds,
                     weak_factory_.GetWeakPtr(), std::string(request_id)));
}

void DaoPageTools::OnAnimatedClickBounds(
    std::string request_id,
    DaoDevToolsClient::CommandResult result) {
  if (!ValidateOperationTarget(request_id)) {
    return;
  }
  Operation* operation = FindOperation(request_id);
  if (!operation) {
    return;
  }
  if (!result.has_value()) {
    FinishError(request_id, std::move(result).error());
    return;
  }
  std::optional<std::string> json = RemoteString(result);
  std::optional<base::Value> parsed =
      json ? base::JSONReader::Read(*json, base::JSON_PARSE_RFC) : std::nullopt;
  if (!parsed || !parsed->is_dict() || parsed->GetDict().FindString("error")) {
    FinishError(request_id, InvalidArgument("Page element was not found."));
    return;
  }
  const double x = parsed->GetDict().FindDouble("x").value_or(0);
  const double y = parsed->GetDict().FindDouble("y").value_or(0);
  if (!ui_delegate_) {
    OnAnimatedCursorMoved(request_id, x, y, true);
    return;
  }
  // The page highlight already frames agent_click targets.
  ui_delegate_->MoveCursor(
      operation->target.get(), x, y, std::nullopt,
      base::BindOnce(&DaoPageTools::OnAnimatedCursorMoved,
                     weak_factory_.GetWeakPtr(), request_id, x, y));
}

void DaoPageTools::OnAnimatedCursorMoved(std::string request_id,
                                         double x,
                                         double y,
                                         bool moved) {
  if (!ValidateOperationTarget(request_id)) {
    return;
  }
  Operation* operation = FindOperation(request_id);
  if (!operation) {
    return;
  }
  if (moved && ui_delegate_) {
    TrackCursor(operation->target.get());
    ui_delegate_->PlayClickRipple(operation->target.get());
  }
  if (!moved) {
    DispatchBackgroundClick(request_id, x, y);
    return;
  }
  DispatchMouseMove(request_id, x, y);
}

void DaoPageTools::DispatchBackgroundClick(std::string_view request_id,
                                           double x,
                                           double y) {
  Operation* operation = FindOperation(request_id);
  if (!operation) {
    return;
  }
  operation->pending_background_click_commands = 3;
  for (const char* type : {"mouseMoved", "mousePressed", "mouseReleased"}) {
    base::DictValue params;
    params.Set("type", type);
    params.Set("x", static_cast<int>(x));
    params.Set("y", static_cast<int>(y));
    const bool moved = std::string_view(type) == "mouseMoved";
    params.Set("button", moved ? "none" : "left");
    params.Set("buttons", std::string_view(type) == "mousePressed" ? 1 : 0);
    if (!moved) {
      params.Set("clickCount", 1);
    }
    SendCommand(request_id, "Input.dispatchMouseEvent", std::move(params),
                base::BindOnce(&DaoPageTools::OnBackgroundClickCommand,
                               weak_factory_.GetWeakPtr(),
                               std::string(request_id)));
    if (!FindOperation(request_id)) {
      return;
    }
  }
}

void DaoPageTools::OnBackgroundClickCommand(
    std::string request_id,
    DaoDevToolsClient::CommandResult result) {
  Operation* operation = FindOperation(request_id);
  if (!operation) {
    return;
  }
  if (!result.has_value()) {
    FinishError(request_id, std::move(result).error());
    return;
  }
  if (--operation->pending_background_click_commands == 0) {
    FinishAnimatedClick(request_id, base::Value());
  }
}

void DaoPageTools::DispatchMouseMove(std::string_view request_id,
                                     double x,
                                     double y) {
  base::DictValue params;
  params.Set("type", "mouseMoved");
  params.Set("x", static_cast<int>(x));
  params.Set("y", static_cast<int>(y));
  params.Set("button", "none");
  params.Set("buttons", 0);
  SendCommand(request_id, "Input.dispatchMouseEvent", std::move(params),
              base::BindOnce(&DaoPageTools::DispatchMousePress,
                             weak_factory_.GetWeakPtr(),
                             std::string(request_id), x, y));
}

void DaoPageTools::DispatchMousePress(std::string request_id,
                                      double x,
                                      double y,
                                      DaoDevToolsClient::CommandResult result) {
  if (!ValidateOperationTarget(request_id)) {
    return;
  }
  if (!result.has_value()) {
    FinishError(request_id, std::move(result).error());
    return;
  }
  base::DictValue params;
  params.Set("type", "mousePressed");
  params.Set("x", static_cast<int>(x));
  params.Set("y", static_cast<int>(y));
  params.Set("button", "left");
  params.Set("buttons", 1);
  params.Set("clickCount", 1);
  SendCommand(request_id, "Input.dispatchMouseEvent", std::move(params),
              base::BindOnce(&DaoPageTools::DispatchMouseRelease,
                             weak_factory_.GetWeakPtr(), request_id, x, y));
}

void DaoPageTools::DispatchMouseRelease(
    std::string request_id,
    double x,
    double y,
    DaoDevToolsClient::CommandResult result) {
  if (!ValidateOperationTarget(request_id)) {
    return;
  }
  if (!result.has_value()) {
    FinishError(request_id, std::move(result).error());
    return;
  }
  base::DictValue params;
  params.Set("type", "mouseReleased");
  params.Set("x", static_cast<int>(x));
  params.Set("y", static_cast<int>(y));
  params.Set("button", "left");
  params.Set("buttons", 0);
  params.Set("clickCount", 1);
  SendCommand(request_id, "Input.dispatchMouseEvent", std::move(params),
              base::BindOnce(&DaoPageTools::FinishAnimatedClick,
                             weak_factory_.GetWeakPtr(), request_id));
}

void DaoPageTools::FinishAnimatedClick(
    std::string request_id,
    DaoDevToolsClient::CommandResult result) {
  Operation* operation = FindOperation(request_id);
  if (!operation) {
    return;
  }
  if (!result.has_value()) {
    FinishError(request_id, std::move(result).error());
    return;
  }
  base::DictValue params;
  params.Set("expression",
             ClearHighlightScript(operation->highlight_generation));
  params.Set("returnByValue", true);
  SendCommand(request_id, "Runtime.evaluate", std::move(params),
              base::BindOnce(
                  [](base::WeakPtr<DaoPageTools> self, std::string request_id,
                     DaoDevToolsClient::CommandResult result) {
                    if (!self) {
                      return;
                    }
                    Operation* operation = self->FindOperation(request_id);
                    if (!operation) {
                      return;
                    }
                    if (!HighlightCleanupSucceeded(result)) {
                      self->QueueHighlightCleanup(
                          operation->target,
                          std::move(operation->highlight_generation));
                    } else {
                      operation->highlight_generation.clear();
                    }
                    operation->temporary_highlight = false;
                    self->FinishSuccess(
                        request_id,
                        base::Value(base::DictValue().Set("success", true)));
                  },
                  weak_factory_.GetWeakPtr(), request_id));
}

void DaoPageTools::ExecuteMoveCursor(std::string_view request_id) {
  Operation* operation = FindOperation(request_id);
  const std::optional<double> x = operation->arguments.FindDouble("x");
  const std::optional<double> y = operation->arguments.FindDouble("y");
  if (!x || !y || !ui_delegate_ || !operation->target) {
    FinishError(request_id,
                InternalError("Agent cursor target is unavailable."));
    return;
  }
  ui_delegate_->MoveCursor(
      operation->target.get(), *x, *y, std::nullopt,
      base::BindOnce(
          [](base::WeakPtr<DaoPageTools> self, std::string request_id,
             bool moved) {
            if (!self) {
              return;
            }
            if (!self->ValidateOperationTarget(request_id)) {
              return;
            }
            Operation* operation = self->FindOperation(request_id);
            if (!operation) {
              return;
            }
            if (moved) {
              self->TrackCursor(operation->target.get());
            }
            self->FinishSuccess(request_id, base::Value(true));
          },
          weak_factory_.GetWeakPtr(), std::string(request_id)));
}

void DaoPageTools::ExecuteHighlightElement(std::string_view request_id) {
  Operation* operation = FindOperation(request_id);
  const std::string* selector = operation->arguments.FindString("selector");
  if (!selector || selector->empty()) {
    FinishError(request_id, InvalidArgument("Selector must not be empty."));
    return;
  }
  operation->highlight_generation = NewHighlightGeneration();
  for (auto it = highlighted_targets_.begin();
       it != highlighted_targets_.end();) {
    if (!it->target) {
      it = highlighted_targets_.erase(it);
    } else if (it->target.get() == operation->target.get()) {
      QueueHighlightCleanup(it->target, std::move(it->generation));
      it = highlighted_targets_.erase(it);
    } else {
      ++it;
    }
  }
  highlighted_targets_.push_back(
      {operation->target, operation->highlight_generation});
  base::DictValue params;
  params.Set("expression",
             std::string(kHighlightInjectScript) +
                 "; window.__dao_agent__.showHighlight(" +
                 QuoteForJavaScript(*selector) + "," +
                 QuoteForJavaScript(operation->highlight_generation) + ")");
  params.Set("returnByValue", true);
  SendCommand(request_id, "Runtime.evaluate", std::move(params),
              base::BindOnce(
                  [](base::WeakPtr<DaoPageTools> self, std::string request_id,
                     DaoDevToolsClient::CommandResult result) {
                    if (!self) {
                      return;
                    }
                    if (!result.has_value()) {
                      self->FinishError(request_id, std::move(result).error());
                      return;
                    }
                    if (!self->ValidateOperationTarget(request_id)) {
                      return;
                    }
                    Operation* operation = self->FindOperation(request_id);
                    if (!operation) {
                      return;
                    }
                    operation->persistent_highlight_committed = true;
                    self->FinishSuccess(
                        request_id,
                        base::Value(base::DictValue().Set("success", true)));
                  },
                  weak_factory_.GetWeakPtr(), std::string(request_id)));
}

void DaoPageTools::ExecuteScroll(std::string_view request_id, bool up) {
  Operation* operation = FindOperation(request_id);
  const std::string* snapshot_id = operation->arguments.FindString("snapshot_id");
  const std::string* document_id = operation->arguments.FindString("document_id");
  if ((snapshot_id || document_id) &&
      (!snapshot_id || snapshot_id->empty() || !document_id ||
       *document_id != "document-" + base::NumberToString(operation->document_sequence_number))) {
    FinishError(request_id, InvalidArgument("The scroll document is stale."));
    return;
  }
  const std::string guard = snapshot_id ?
      "if(document.documentElement.getAttribute('data-dao-snapshot')!==" +
      QuoteForJavaScript(*snapshot_id) +
      ")return JSON.stringify({error:'The scroll snapshot is stale.'});" : "";
  const double amount = operation->arguments.FindDouble("amount").value_or(0.0);
  const std::string amount_expression =
      amount > 0 && std::isfinite(amount)
          ? std::string(up ? "-" : "") + base::NumberToString(amount)
          : std::string(up ? "-" : "") + "Math.round(window.innerHeight * 0.8)";
  const std::string script =
      "(() => { " + guard + "const amount = " + amount_expression +
      "; window.scrollBy({top:amount,behavior:" +
      (snapshot_id ? "'instant'" : "'smooth'") + "});"
      "return JSON.stringify({scrollY:Math.round(window.scrollY" +
      (snapshot_id ? std::string() : "+amount") + "),"
      "scrollHeight:document.documentElement.scrollHeight,"
      "viewportHeight:window.innerHeight}); })()";
  base::DictValue params;
  params.Set("expression", script);
  params.Set("returnByValue", true);
  SendCommand(request_id, "Runtime.evaluate", std::move(params),
              base::BindOnce(
                  [](base::WeakPtr<DaoPageTools> self, std::string request_id,
                     DaoDevToolsClient::CommandResult result) {
                    if (!self) {
                      return;
                    }
                    if (!result.has_value()) {
                      self->FinishError(request_id, std::move(result).error());
                      return;
                    }
                    std::optional<std::string> json = RemoteString(result);
                    std::optional<base::Value> parsed =
                        json ? base::JSONReader::Read(*json,
                                                      base::JSON_PARSE_RFC)
                             : std::nullopt;
                    if (!parsed || !parsed->is_dict()) {
                      self->FinishError(request_id,
                                        InternalError("Page scroll failed."));
                      return;
                    }
                    if (const std::string* error = parsed->GetDict().FindString("error")) {
                      self->FinishError(request_id, InvalidArgument(*error));
                      return;
                    }
                    self->FinishSuccess(request_id, std::move(*parsed));
                  },
                  weak_factory_.GetWeakPtr(), std::string(request_id)));
}

void DaoPageTools::ExecuteScrollToElement(std::string_view request_id) {
  Operation* operation = FindOperation(request_id);
  const std::string* ref_id = operation->arguments.FindString("ref_id");
  const std::string* selector = operation->arguments.FindString("selector");
  std::string query;
  if (ref_id && !ref_id->empty()) {
    query = "[data-dao-ref=" + QuoteForJavaScript(*ref_id) + "]";
  } else if (selector && !selector->empty()) {
    query = *selector;
  } else {
    FinishError(request_id, InvalidArgument("selector or ref_id is required."));
    return;
  }
  const std::string script =
      "(() => { const el=document.querySelector(" + QuoteForJavaScript(query) +
      "); if(!el) return JSON.stringify({error:'element not found'});"
      "el.scrollIntoView({behavior:'instant',block:'center'});"
      "return JSON.stringify({scrolled:true}); })()";
  base::DictValue params;
  params.Set("expression", script);
  params.Set("returnByValue", true);
  SendCommand(
      request_id, "Runtime.evaluate", std::move(params),
      base::BindOnce(
          [](base::WeakPtr<DaoPageTools> self, std::string request_id,
             std::string query,
             DaoDevToolsClient::CommandResult result) {
            if (!self) {
              return;
            }
            if (!result.has_value()) {
              self->FinishError(request_id, std::move(result).error());
              return;
            }
            std::optional<std::string> json = RemoteString(result);
            std::optional<base::Value> parsed =
                json ? base::JSONReader::Read(*json, base::JSON_PARSE_RFC)
                     : std::nullopt;
            if (!parsed || !parsed->is_dict()) {
              self->FinishError(
                  request_id,
                  InternalError("Scroll-to-element evaluation failed."));
              return;
            }
            if (parsed->GetDict().FindString("error")) {
              self->FinishSuccess(request_id, std::move(*parsed));
              return;
            }
            self->ShowActionCursor(
                request_id,
                "document.querySelector(" + QuoteForJavaScript(query) + ")",
                base::BindOnce(&DaoPageTools::FinishSuccess, self, request_id,
                               std::move(*parsed)));
          },
          weak_factory_.GetWeakPtr(), std::string(request_id), query));
}

void DaoPageTools::ExecutePressKeyChord(std::string_view request_id) {
  Operation* operation = FindOperation(request_id);
  const std::string* keys = operation->arguments.FindString("keys");
  if (!keys || keys->empty()) {
    FinishError(request_id, InvalidArgument("Key chord must not be empty."));
    return;
  }
  std::vector<std::string> parts = base::SplitString(
      *keys, "+", base::TRIM_WHITESPACE, base::SPLIT_WANT_ALL);
  int modifiers = 0;
  for (size_t i = 0; i + 1 < parts.size(); ++i) {
    const std::string modifier = base::ToLowerASCII(parts[i]);
    int bit = 0;
    if (modifier == "alt" || modifier == "option") {
      bit = 1;
    }
    if (modifier == "ctrl" || modifier == "control") {
      bit = 2;
    }
    if (modifier == "cmd" || modifier == "meta" || modifier == "command") {
      bit = 4;
    }
    if (modifier == "shift") {
      bit = 8;
    }
    if (!bit || (modifiers & bit)) {
      FinishError(request_id, InvalidArgument("Invalid key chord modifier."));
      return;
    }
    modifiers |= bit;
  }
  std::string key = parts.back();
  const std::string lower_key = base::ToLowerASCII(key);
  // Shortcut letters are case-insensitive; only an explicit Shift modifies
  // their case. Preserve uppercase characters when pressing a key by itself.
  if ((modifiers & 7) && key.size() == 1 && base::IsAsciiAlpha(key[0])) {
    key = lower_key;
  }
  constexpr auto kAliases =
      std::to_array<std::pair<std::string_view, std::string_view>>({
          {"enter", "Enter"},
          {"tab", "Tab"},
          {"escape", "Escape"},
          {"esc", "Escape"},
          {"backspace", "Backspace"},
          {"delete", "Delete"},
          {"space", " "},
          {"plus", "+"},
          {"up", "ArrowUp"},
          {"down", "ArrowDown"},
          {"left", "ArrowLeft"},
          {"right", "ArrowRight"},
          {"arrowup", "ArrowUp"},
          {"arrowdown", "ArrowDown"},
          {"arrowleft", "ArrowLeft"},
          {"arrowright", "ArrowRight"},
          {"home", "Home"},
          {"end", "End"},
          {"pageup", "PageUp"},
          {"pagedown", "PageDown"},
          {"insert", "Insert"},
      });
  for (const auto& [alias, value] : kAliases) {
    if (lower_key == alias) {
      key = value;
    }
  }
  if (lower_key.size() > 1 && lower_key[0] == 'f') {
    key = base::ToUpperASCII(key);
  }
  ui::DomKey dom_key = ui::KeycodeConverter::KeyStringToDomKey(key);
  const ui::DomCode code = ui::UsLayoutDomKeyToDomCode(dom_key);
  if (code == ui::DomCode::NONE ||
      ui::KeycodeConverter::IsDomKeyForModifier(dom_key)) {
    FinishError(request_id,
                InvalidArgument("Unsupported key. Use type_text for text."));
    return;
  }
  const ui::KeyboardCode virtual_key = ui::DomCodeToUsLayoutKeyboardCode(code);
  if (dom_key.IsCharacter()) {
    ui::DomKey unshifted;
    ui::KeyboardCode unused;
    if (ui::DomCodeToUsLayoutDomKey(code, 0, &unshifted, &unused) &&
        dom_key != unshifted) {
      modifiers |= 8;
    }
    if ((modifiers & 8) && ui::DomCodeToUsLayoutDomKey(code, ui::EF_SHIFT_DOWN,
                                                       &dom_key, &unused)) {
      key = ui::KeycodeConverter::DomKeyToKeyString(dom_key);
    }
  }
  std::string text;
  if (!(modifiers & 7)) {
    if (key == "Enter") {
      text = "\r";
    } else if (dom_key.IsCharacter() && dom_key.ToCharacter() >= 0x20 &&
               dom_key.ToCharacter() != 0x7f) {
      text = key;
    }
  }
  base::DictValue params;
  params.Set("type", text.empty() ? "rawKeyDown" : "keyDown");
  params.Set("key", key);
  params.Set("code", ui::KeycodeConverter::DomCodeToCodeString(code));
  params.Set("windowsVirtualKeyCode", static_cast<int>(virtual_key));
  params.Set("modifiers", modifiers);
  base::DictValue key_up = params.Clone();
  key_up.Set("type", "keyUp");
  if (!text.empty()) {
    params.Set("text", text);
  }
  // CDP has no native OS event for macOS editing shortcuts.
#if BUILDFLAG(IS_MAC)
  constexpr auto kEditingCommands =
      std::to_array<std::tuple<int, ui::KeyboardCode, std::string_view>>({
          {4, ui::VKEY_A, "selectAll"},
          {4, ui::VKEY_LEFT, "moveToLeftEndOfLine"},
          {4, ui::VKEY_RIGHT, "moveToRightEndOfLine"},
          {4, ui::VKEY_UP, "moveToBeginningOfDocument"},
          {4, ui::VKEY_DOWN, "moveToEndOfDocument"},
          {12, ui::VKEY_LEFT, "moveToLeftEndOfLineAndModifySelection"},
          {12, ui::VKEY_RIGHT, "moveToRightEndOfLineAndModifySelection"},
          {12, ui::VKEY_UP, "moveToBeginningOfDocumentAndModifySelection"},
          {12, ui::VKEY_DOWN, "moveToEndOfDocumentAndModifySelection"},
          {4, ui::VKEY_BACK, "deleteToBeginningOfLine"},
          {4, ui::VKEY_Z, "undo"},
          {12, ui::VKEY_Z, "redo"},
      });
  for (const auto& [command_modifiers, command_key, command] : kEditingCommands) {
    if (modifiers == command_modifiers && virtual_key == command_key) {
      params.Set("commands", base::ListValue().Append(command));
      break;
    }
  }
#else
  if (modifiers == 2 && lower_key == "a") {
    params.Set("commands", base::ListValue().Append("selectAll"));
  }
#endif
  // Queue both events before waiting for renderer acknowledgements. Cancelling
  // the operation must not strand a key while its keydown handler is running.
  base::WeakPtr<DaoPageTools> weak_this = weak_factory_.GetWeakPtr();
  SendCommand(
      request_id, "Input.dispatchKeyEvent", std::move(params),
      base::BindOnce(
          [](base::WeakPtr<DaoPageTools> self, std::string request_id,
             DaoDevToolsClient::CommandResult result) {
            if (self && !result.has_value()) {
              self->FinishError(request_id, std::move(result).error());
            }
          },
          weak_this, std::string(request_id)));
  if (!weak_this) {
    return;
  }
  weak_this->SendCommand(
      request_id, "Input.dispatchKeyEvent", std::move(key_up),
      base::BindOnce(
          [](base::WeakPtr<DaoPageTools> self, std::string request_id,
             DaoDevToolsClient::CommandResult result) {
            if (!self) {
              return;
            }
            if (!result.has_value()) {
              self->FinishError(request_id, std::move(result).error());
              return;
            }
            self->FinishSuccess(
                request_id, base::Value(base::DictValue().Set("success", true)));
          },
          weak_this, std::string(request_id)));
}

void DaoPageTools::ExecuteTypeText(std::string_view request_id) {
  Operation* operation = FindOperation(request_id);
  const std::string* text = operation->arguments.FindString("text");
  if (!text || text->empty()) {
    FinishError(request_id, InvalidArgument("Text must not be empty."));
    return;
  }
  if (!operation->arguments.FindBool("clear").value_or(false)) {
    InsertText(request_id);
    return;
  }
  base::DictValue params;
  params.Set(
      "expression",
      "(async () => { const el=document.activeElement; let selection;"
      "if(el&&(el.tagName==='INPUT'||el.tagName==='TEXTAREA')) "
      "selection=el.select();"
      "else selection=document.execCommand('selectAll');"
      "if(selection&&typeof selection.then==='function') await selection;"
      "return 'selected'; })()");
  params.Set("returnByValue", true);
  params.Set("awaitPromise", true);
  SendCommand(request_id, "Runtime.evaluate", std::move(params),
              base::BindOnce(
                  [](base::WeakPtr<DaoPageTools> self, std::string request_id,
                     DaoDevToolsClient::CommandResult result) {
                    if (!self) {
                      return;
                    }
                    if (!result.has_value()) {
                      self->FinishError(request_id, std::move(result).error());
                      return;
                    }
                    self->InsertText(request_id);
                  },
                  weak_factory_.GetWeakPtr(), std::string(request_id)));
}

void DaoPageTools::InsertText(std::string_view request_id) {
  if (!FindOperation(request_id) || !ValidateOperationTarget(request_id)) {
    return;
  }
  Operation* operation = FindOperation(request_id);
  if (!operation) {
    return;
  }
  const std::string text = *operation->arguments.FindString("text");
  base::DictValue params;
  params.Set("text", text);
  SendCommand(
      request_id, "Input.insertText", std::move(params),
      base::BindOnce(
          [](base::WeakPtr<DaoPageTools> self, std::string request_id,
             std::string text, DaoDevToolsClient::CommandResult result) {
            if (!self) {
              return;
            }
            if (!result.has_value()) {
              self->FinishError(request_id, std::move(result).error());
              return;
            }
            self->FinishSuccess(
                request_id, base::Value(base::DictValue()
                                            .Set("success", true)
                                            .Set("typed", std::move(text))));
          },
          weak_factory_.GetWeakPtr(), std::string(request_id), text));
}

void DaoPageTools::ExecuteScript(std::string_view request_id) {
  Operation* operation = FindOperation(request_id);
  const std::string* code = operation->arguments.FindString("code");
  if (!code || code->empty()) {
    FinishError(request_id, InvalidArgument("Script must not be empty."));
    return;
  }
  const bool lock_tab =
      operation->arguments.FindBool("lock_tab").value_or(false);
  if (lock_tab && !ValidateOperationTarget(request_id)) {
    return;
  }
  if (lock_tab) {
    operation = FindOperation(request_id);
    if (!operation) {
      return;
    }
    AcquireLock(operation);
  }
  if (!ui_delegate_ ||
      operation->target->GetVisibility() == content::Visibility::HIDDEN) {
    EvaluateScript(request_id);
    return;
  }
  auto* frame = operation->target->GetPrimaryMainFrame();
  operation->script_document = frame->GetWeakDocumentPtr();
  operation->script_cursor_id =
      base::Uuid::GenerateRandomV4().AsLowercaseString();
  operation->script_callback.Reset(base::IgnoreArgs<base::Value>(base::BindOnce(
      &DaoPageTools::EvaluateScript, weak_factory_.GetWeakPtr(),
      std::string(request_id))));
  frame->ExecuteJavaScriptInIsolatedWorld(
      base::UTF8ToUTF16(WithCursorGeometry(kObserveScriptActions) + "(" +
                        QuoteForJavaScript(operation->script_cursor_id) + ")"),
      operation->script_callback.callback(), ISOLATED_WORLD_ID_CHROME_INTERNAL);
}

void DaoPageTools::EvaluateScript(std::string_view request_id) {
  Operation* operation = FindOperation(request_id);
  if (!operation) {
    return;
  }
  base::DictValue params;
  params.Set("expression", *operation->arguments.FindString("code"));
  params.Set("returnByValue", true);
  SendCommand(
      request_id, "Runtime.evaluate", std::move(params),
      base::BindOnce(
          [](base::WeakPtr<DaoPageTools> self, std::string request_id,
             DaoDevToolsClient::CommandResult response) {
            if (!self) {
              return;
            }
            if (!response.has_value()) {
              self->FinishError(request_id, std::move(response).error());
              return;
            }
            base::DictValue data;
            const base::Value* value = RemoteValue(response.value());
            if (value) {
              if (value->is_string()) {
                data.Set("result", value->GetString());
              } else {
                std::string json;
                base::JSONWriter::Write(*value, &json);
                data.Set("result", std::move(json));
              }
            }
            if (response->is_dict()) {
              const base::Value* exception =
                  response->GetDict().Find("exceptionDetails");
              if (exception) {
                std::string json;
                base::JSONWriter::Write(*exception, &json);
                data.Set("error", std::move(json));
              }
            }
            Operation* operation = self->FindOperation(request_id);
            if (operation->script_cursor_id.empty()) {
              self->FinishSuccess(request_id, base::Value(std::move(data)));
              return;
            }
            // Only the script needs input exclusion. Its visual feedback
            // belongs to the tab after that temporary lock is released.
            self->ReleaseLock(operation);
            operation->waiting_for_cursor = true;
            self->FinishSuccess(request_id, base::Value(std::move(data)));
            operation->script_callback.Reset(base::BindOnce(
                &DaoPageTools::OnScriptAction, self, request_id));
            operation->StopScriptObservation();
          },
          weak_factory_.GetWeakPtr(), std::string(request_id)));
}

void DaoPageTools::OnScriptAction(std::string request_id, base::Value action) {
  Operation* operation = FindOperation(request_id);
  if (!operation) {
    return;
  }
  const auto* point = action.GetIfDict();
  if (point && operation->target &&
      operation->script_document.AsRenderFrameHostIfValid() ==
          operation->target->GetPrimaryMainFrame()) {
    const auto x = point->FindDouble("x");
    const auto y = point->FindDouble("y");
    if (x && y && std::isfinite(*x) && std::isfinite(*y)) {
      MoveActionCursor(request_id, *x, *y,
                       point->FindBool("click").value_or(false));
      return;
    }
  }
  operation->waiting_for_cursor = false;
  Finish(request_id, std::move(*operation->pending_result));
}

}  // namespace dao
