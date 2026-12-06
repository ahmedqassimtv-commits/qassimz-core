// Proof UI (Step 4): exercises the host<->UI bridge once on load:
// host.ping (must answer {pong:true}) and host.get_version (must answer
// the real version + git commit, never hardcoded). The protocol is §6:
// envelope {v:1, id, type, payload}, response {v, id, ok, result} or
// {ok:false, error:{code, message}}.
(function () {
  "use strict";
  var statusEl = document.getElementById("status");
  var versionEl = document.getElementById("version");
  var storageEl = document.getElementById("storage-status");
  var workerEl = document.getElementById("worker-status");
  var degradationEl = document.getElementById("degradation");
  var pending = new Map();
  var nextId = 1;

  function setStatus(text, ok) {
    statusEl.textContent = text;
    statusEl.className = ok === true ? "ok" : ok === false ? "bad" : "";
  }

  function call(type, payload) {
    return new Promise(function (resolve, reject) {
      var id = "proof-" + nextId++;
      pending.set(id, { resolve: resolve, reject: reject });
      window.chrome.webview.postMessage({
        v: 1,
        id: id,
        type: type,
        payload: payload || {}
      });
      setTimeout(function () {
        if (pending.has(id)) {
          pending.delete(id);
          reject(new Error("timeout waiting for " + type));
        }
      }, 5000);
    });
  }

  // D-06: host events carry no pending id — handle the three
  // event types by name before the id lookup, and render them.
  // Rendering is defensive: a missing or partial payload renders
  // defaults instead of throwing.
  function renderStorageStatus(payload) {
    var notes = payload && typeof payload.notes === "string" ? payload.notes : "";
    var degraded = !!(payload && payload.degraded);
    storageEl.textContent = degraded
      ? "التخزين: متدهور — " + notes
      : "التخزين: سليم";
    storageEl.className = degraded ? "bad" : "ok";
  }

  function renderWorkerStatus(payload) {
    var state = (payload && payload.state) || "unknown";
    var restarts = (payload && payload.restart_count) || 0;
    var degraded = !!(payload && payload.degraded);
    var dropped = (payload && payload.dropped_log_lines) || 0;
    var text = "العامل: " + state + " (إعادات: " + restarts + ")";
    if (dropped > 0) {
      text += " — أسطر سجل محذوفة: " + dropped;
    }
    if (payload && payload.last_error) {
      text += " — " + payload.last_error;
    }
    workerEl.textContent = text;
    workerEl.className = degraded ? "bad" : state === "running" ? "ok" : "";
  }

  function renderDegradation(payload) {
    var reason = (payload && payload.reason) || "سبب غير معروف";
    degradationEl.textContent = "تدهور: " + reason;
    degradationEl.className = "bad";
  }

  function handleEvent(msg) {
    if (!msg || typeof msg.type !== "string") {
      return false;
    }
    try {
      if (msg.type === "host.storage_status") {
        renderStorageStatus(msg.payload);
        return true;
      }
      if (msg.type === "host.worker_status") {
        renderWorkerStatus(msg.payload);
        return true;
      }
      if (msg.type === "host.degradation") {
        renderDegradation(msg.payload);
        return true;
      }
    } catch (err) {
      // A rendering failure must never break the pending-call
      // path or the message listener.
      return true;
    }
    return false;
  }

  window.chrome.webview.addEventListener("message", function (event) {
    var msg = event.data;
    if (handleEvent(msg)) {
      return;
    }
    if (!msg || typeof msg.id !== "string" || !pending.has(msg.id)) {
      return;
    }
    var entry = pending.get(msg.id);
    pending.delete(msg.id);
    if (msg.ok) {
      entry.resolve(msg.result);
    } else {
      entry.reject(
        new Error((msg.error && msg.error.code) || "unknown error"));
    }
  });

  setStatus("جارٍ الاتصال بالمضيف…");
  call("host.ping", {})
    .then(function (result) {
      if (!result || result.pong !== true) {
        throw new Error("unexpected ping result");
      }
      return call("host.get_version", {});
    })
    .then(function (version) {
      versionEl.textContent =
        "Version " + version.version + " (" + version.commit + ")";
      setStatus("الجسر يعمل — المضيف رد على host.ping.", true);
      if (window.CrashDialog) { window.CrashDialog.maybeShow(); }
    })
    .catch(function (err) {
      setStatus("خطأ في الجسر: " + err.message, false);
    });
})();
