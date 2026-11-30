// Proof UI (Step 4): exercises the host<->UI bridge once on load:
// host.ping (must answer {pong:true}) and host.get_version (must answer
// the real version + git commit, never hardcoded). The protocol is §6:
// envelope {v:1, id, type, payload}, response {v, id, ok, result} or
// {ok:false, error:{code, message}}.
(function () {
  "use strict";
  var statusEl = document.getElementById("status");
  var versionEl = document.getElementById("version");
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

  window.chrome.webview.addEventListener("message", function (event) {
    var msg = event.data;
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
    })
    .catch(function (err) {
      setStatus("خطأ في الجسر: " + err.message, false);
    });
})();
