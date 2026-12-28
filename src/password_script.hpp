#pragma once

namespace zenlite {

// Runs in isolated WebKitScriptWorld ("zenlite_pwd_world") so untrusted webpage JS
// CANNOT inspect, intercept, or invoke the browser's password message handler!
inline constexpr const char* kPasswordManagerScript = R"JS(
(function() {
  if (window.__zenlitePwdInit) return;
  window.__zenlitePwdInit = true;

  var filledOnce = false;
  var lastCaptured = '';

  function isVisible(el) {
    if (!el || el.disabled || el.readOnly) return false;
    var s = window.getComputedStyle(el);
    return s && s.display !== 'none' && s.visibility !== 'hidden';
  }

  function findPasswordInputs(root) {
    var list = (root || document).querySelectorAll('input[type="password"]');
    var out = [];
    for (var i = 0; i < list.length; i++) {
      if (isVisible(list[i])) out.push(list[i]);
    }
    return out;
  }

  function findUsernameInput(pwInput) {
    var container = pwInput.form || pwInput.closest('form, [role="dialog"], main, section, div') || document;
    var candidates = container.querySelectorAll(
      'input[autocomplete="username"], input[type="email"], input[name*="user" i], input[name*="mail" i], input[name*="login" i], input[name*="account" i], input[name*="phone" i], input[type="text"], input:not([type])'
    );
    var best = null;
    for (var i = 0; i < candidates.length; i++) {
      var el = candidates[i];
      if (el === pwInput || !isVisible(el)) continue;
      var t = (el.type || 'text').toLowerCase();
      if (t === 'hidden' || t === 'submit' || t === 'button' || t === 'checkbox' || t === 'radio' || t === 'search') continue;
      // Prefer inputs appearing before the password field in DOM order
      if (el.compareDocumentPosition(pwInput) & Node.DOCUMENT_POSITION_FOLLOWING) {
        best = el;
      } else if (!best) {
        best = el;
      }
    }
    return best;
  }

  function setNativeValue(el, val) {
    if (!el) return;
    var desc = Object.getOwnPropertyDescriptor(window.HTMLInputElement.prototype, 'value');
    if (desc && desc.set) {
      desc.set.call(el, val);
    } else {
      el.value = val;
    }
    el.dispatchEvent(new Event('input', { bubbles: true }));
    el.dispatchEvent(new Event('change', { bubbles: true }));
  }

  // Called by C++ backend inside this isolated world to fill saved credentials
  window.__zenliteFill = function(username, password, force) {
    var pws = findPasswordInputs(document);
    if (!pws.length) return false;
    var pw = pws[0];
    if (!force && pw.value && pw.value.length > 0) return false;
    var userEl = findUsernameInput(pw);
    if (userEl && username && (force || !userEl.value)) {
      setNativeValue(userEl, username);
    }
    setNativeValue(pw, password);
    filledOnce = true;
    return true;
  };

  function postMsg(obj) {
    try {
      if (window.webkit && window.webkit.messageHandlers && window.webkit.messageHandlers.zenlitePwd) {
        window.webkit.messageHandlers.zenlitePwd.postMessage(JSON.stringify(obj));
      }
    } catch (e) {}
  }

  function tryCapture(pwEl) {
    if (!pwEl || !pwEl.value || pwEl.value.length < 1) return;
    var origin = window.location.origin;
    if (!origin || origin === 'null') return;
    var userEl = findUsernameInput(pwEl);
    var username = userEl ? (userEl.value || '').trim() : '';
    var password = pwEl.value;
    var sig = origin + '\x00' + username + '\x00' + password;
    if (sig === lastCaptured) return;
    lastCaptured = sig;
    postMsg({
      type: 'capture',
      origin: origin,
      username: username,
      password: password
    });
  }

  function requestAutofillIfFormPresent() {
    if (filledOnce) return;
    var pws = findPasswordInputs(document);
    if (!pws.length) return;
    var origin = window.location.origin;
    if (!origin || origin === 'null') return;
    postMsg({ type: 'need_fill', origin: origin });
  }

  // Capture on standard form submit
  document.addEventListener('submit', function(ev) {
    var pws = findPasswordInputs(ev.target || document);
    if (pws.length) tryCapture(pws[0]);
  }, true);

  // Capture on SPA login button click or Enter inside password field
  document.addEventListener('click', function(ev) {
    var btn = ev.target && ev.target.closest ? ev.target.closest('button, input[type="submit"], [role="button"]') : null;
    if (!btn) return;
    var pws = findPasswordInputs(btn.form || document);
    if (pws.length && pws[0].value) tryCapture(pws[0]);
  }, true);

  document.addEventListener('keydown', function(ev) {
    if (ev.key === 'Enter' && ev.target && ev.target.tagName === 'INPUT' && ev.target.type === 'password') {
      tryCapture(ev.target);
    }
  }, true);

  // Detect dynamically mounted SPA login forms (debounced, low overhead)
  var scanTimer = null;
  function scheduleScan() {
    if (filledOnce || scanTimer) return;
    scanTimer = setTimeout(function() {
      scanTimer = null;
      requestAutofillIfFormPresent();
    }, 350);
  }

  if (document.readyState === 'loading') {
    document.addEventListener('DOMContentLoaded', scheduleScan, { once: true });
  } else {
    scheduleScan();
  }

  var obs = new MutationObserver(function() {
    if (!filledOnce) scheduleScan();
  });
  if (document.documentElement) {
    obs.observe(document.documentElement, { childList: true, subtree: true });
    // Stop observing after 20s to save CPU/RAM on long-lived pages
    setTimeout(function() { try { obs.disconnect(); } catch(e) {} }, 20000);
  }
})();
)JS";

// Ultra-lightweight memory-saver user script (runs in "zenlite_eco_world"):
// 1. Marks initial and SPA-inserted images lazy & async-decoded to prevent eager bitmap RAM spikes.
// 2. Limits video preload buffers to metadata unless actively playing.
// 3. Pauses hidden muted video elements when a tab loses visibility to save decoder RAM/CPU.
inline constexpr const char* kMemorySaverScript = R"JS(
(function() {
  if (window.__zenliteMemInit) return;
  window.__zenliteMemInit = true;

  function tuneImg(img) {
    if (!img || img.nodeType !== 1) return;
    if (!img.hasAttribute('loading')) img.setAttribute('loading', 'lazy');
    if (!img.hasAttribute('decoding')) img.setAttribute('decoding', 'async');
  }

  function tuneVideo(v) {
    if (!v || v.nodeType !== 1) return;
    if (v.paused && !v.autoplay && (!v.preload || v.preload === 'auto')) {
      v.preload = 'metadata';
    }
  }

  function applyLazy(root) {
    var scope = root || document;
    if (!scope.getElementsByTagName) return;
    var imgs = scope.getElementsByTagName('img');
    for (var i = 0; i < imgs.length; i++) tuneImg(imgs[i]);
    var vids = scope.getElementsByTagName('video');
    for (var j = 0; j < vids.length; j++) tuneVideo(vids[j]);
  }

  if (document.readyState === 'loading') {
    document.addEventListener('DOMContentLoaded', function() { applyLazy(document); }, { once: true });
  } else {
    applyLazy(document);
  }

  // Handle SPA / infinite-scroll DOM insertions with low-overhead batching
  var pendingNodes = [];
  var flushTimer = null;
  function flushPending() {
    flushTimer = null;
    var batch = pendingNodes;
    pendingNodes = [];
    for (var i = 0; i < batch.length; i++) {
      var n = batch[i];
      if (!n || n.nodeType !== 1) continue;
      if (n.tagName === 'IMG') tuneImg(n);
      else if (n.tagName === 'VIDEO') tuneVideo(n);
      else applyLazy(n);
    }
  }

  if (typeof MutationObserver !== 'undefined' && document.documentElement) {
    var obs = new MutationObserver(function(muts) {
      if (pendingNodes.length > 200) return;
      for (var i = 0; i < muts.length; i++) {
        var added = muts[i].addedNodes;
        for (var j = 0; j < added.length; j++) {
          if (added[j].nodeType === 1) pendingNodes.push(added[j]);
        }
      }
      if (pendingNodes.length && !flushTimer) {
        flushTimer = setTimeout(flushPending, 250);
      }
    });
    obs.observe(document.documentElement, { childList: true, subtree: true });
  }

  document.addEventListener('visibilitychange', function() {
    if (!document.hidden) return;
    var vids = document.getElementsByTagName('video');
    for (var i = 0; i < vids.length; i++) {
      if (!vids[i].paused && vids[i].muted) {
        try { vids[i].pause(); } catch(e) {}
      }
    }
  });
})();
)JS";

} // namespace zenlite
