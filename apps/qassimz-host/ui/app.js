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
  var documentEl = document.getElementById("document-open");
  var layersEl = document.getElementById("document-layers");
  var readonlyEl = document.getElementById("document-readonly");
  var frameButton = document.getElementById("first-frame-open");
  var frameStatus = document.getElementById("first-frame-status");
  var frameImage = document.getElementById("first-frame-image");
  var pending = new Map();
  var nextId = 1;

  function setStatus(text, ok) {
    statusEl.textContent = text;
    statusEl.className = ok === true ? "ok" : ok === false ? "bad" : "";
  }

  function call(type, payload) {
    return new Promise(function (resolve, reject) {
      var id = "proof-" + nextId++;
      var timer = setTimeout(function () {
        if (pending.has(id)) {
          pending.delete(id);
          reject(new Error("timeout waiting for " + type));
        }
      }, 5000);
      pending.set(id, { resolve: resolve, reject: reject, timer: timer });
      window.chrome.webview.postMessage({
        v: 1,
        id: id,
        type: type,
        payload: payload || {}
      });
    });
  }

  // D-06: host events carry no pending id — handle the event types by
  // name before the id lookup, and render them. Rendering is defensive:
  // a missing or partial payload renders defaults instead of throwing.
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

  // ORDER 54 Stage 1 PR 3: render an opened document first, and only
  // acknowledge after the load/render path succeeds. A payload with
  // present !== true is ignored without acknowledging.
  function renderDocumentOpen(payload) {
    if (!payload || payload.present !== true) {
      return false;
    }
    var docPath = typeof payload.path === "string" ? payload.path : "";
    var docType = typeof payload.doc_type === "string" ? payload.doc_type : "";
    var reason = typeof payload.reason === "string" ? payload.reason : "";
    if (documentEl) {
      if (reason) {
        documentEl.textContent = "المستند: " + docPath + " — " + reason;
        documentEl.className = "bad";
      } else {
        documentEl.textContent = docType
          ? "المستند: " + docPath + " (" + docType + ")"
          : "المستند: " + docPath;
        documentEl.className = "ok";
      }
    }
    return true;
  }

  function renderDocumentLayers(reply) {
    if (!reply || reply.ok !== true) {
      var code = (reply && typeof reply.code === "string" && reply.code) || "error";
      var message = (reply && typeof reply.message === "string") ? reply.message : "";
      if (layersEl) {
        layersEl.textContent = message ? code + ": " + message : code;
        layersEl.className = "bad";
      }
      if (readonlyEl) {
        readonlyEl.textContent = "";
        readonlyEl.className = "";
      }
      return;
    }
    var lines = [];
    var width = typeof reply.width === "number" ? reply.width : 0;
    var height = typeof reply.height === "number" ? reply.height : 0;
    var mode = typeof reply.colour_mode === "string" ? reply.colour_mode : "";
    var depthBits = typeof reply.bit_depth === "number" ? reply.bit_depth : 0;
    var format = typeof reply.source_format === "string" ? reply.source_format : "";
    lines.push(width + "x" + height + " " + mode + " " + depthBits + "-bit " + format);

    var count = typeof reply.layer_count === "number" ? reply.layer_count : 0;
    for (var i = 0; i < count; i += 1) {
      var prefix = "layer." + i + ".";
      var depth = typeof reply[prefix + "depth"] === "number" && reply[prefix + "depth"] > 0
        ? reply[prefix + "depth"]
        : 0;
      var indent = "";
      for (var d = 0; d < depth; d += 1) {
        indent += "  ";
      }
      var name = typeof reply[prefix + "name"] === "string" ? reply[prefix + "name"] : "";
      var kind = typeof reply[prefix + "kind"] === "string" ? reply[prefix + "kind"] : "";
      var opacity = typeof reply[prefix + "opacity"] === "number" ? reply[prefix + "opacity"] : 0;
      var blend = typeof reply[prefix + "blend"] === "string" ? reply[prefix + "blend"] : "";
      var visible = reply[prefix + "visible"] !== false;
      var line = indent + name + " (" + kind + ", opacity " + opacity + ", " + blend + ")";
      if (!visible) {
        line += " hidden";
      }
      lines.push(line);
    }
    if (layersEl) {
      layersEl.textContent = lines.join("\n");
      layersEl.className = "ok";
    }
    if (readonlyEl) {
      var isReadOnly = reply.read_only === true;
      var warning = isReadOnly && typeof reply.read_only_warning === "string"
        ? reply.read_only_warning
        : "";
      readonlyEl.textContent = warning;
      readonlyEl.className = isReadOnly ? "bad" : "";
    }
  }

  function handleDocumentOpen(payload) {
    if (!renderDocumentOpen(payload)) {
      return;
    }
    call("host.ack_document_open", {}).catch(function () {
      // Acknowledgement failure is non-fatal; the host keeps the pending
      // document so a subsequent reload can retry.
    });
    var docPath = typeof payload.path === "string" ? payload.path : "";
    if (docPath) {
      call("host.open_document", { path: docPath })
        .then(function (result) {
          renderDocumentLayers(result);
        })
        .catch(function (err) {
          renderDocumentLayers({
            ok: false,
            code: "bridge_error",
            message: (err && err.message) || "unknown error"
          });
        });
    }
  }

  function finishPreview(message) {
    if (frameStatus) frameStatus.textContent = message;
    if (frameButton) frameButton.disabled = false;
  }

  if (frameButton) frameButton.addEventListener("click", function () {
    frameButton.disabled = true;
    if (frameImage) {
      frameImage.hidden = true;
      frameImage.removeAttribute("src");
    }
    if (frameStatus) frameStatus.textContent = "جارٍ إعداد المعاينة…";
    call("host.select_first_frame", {}).then(function (reply) {
      if (!reply.queued) finishPreview("لم يتم اختيار ملف.");
    }).catch(function () { finishPreview("تعذّرت معاينة الملف."); });
  });

  function handleEvent(msg) {
    if (!msg || typeof msg.type !== "string") {
      return false;
    }
    try {
      if (msg.type === "host.result_ready") {
        var frame = msg.payload;
        if (frameImage && frame && frame.mime === "image/png" &&
            /^[0-9a-f]{32}$/.test(frame.transfer_id) &&
            frame.url === window.location.origin + "/results/" + frame.transfer_id) {
          frameImage.onload = function () {
            frameImage.hidden = false;
            finishPreview("أول إطار من الفيديو.");
          };
          frameImage.onerror = function () { finishPreview("تعذّر عرض المعاينة."); };
          frameImage.src = frame.url;
        }
        return true;
      }
      if (msg.type === "host.first_frame_cancelled") {
        finishPreview("لم يتم اختيار ملف.");
        return true;
      }
      if (msg.type === "host.first_frame_failed") {
        finishPreview("تعذّرت معاينة الملف.");
        return true;
      }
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
      if (msg.type === "host.document_open") {
        handleDocumentOpen(msg.payload);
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
    if (entry.timer) {
      clearTimeout(entry.timer);
    }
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

  // ORDER 54 Stage 1 PR 3: request any pending document once on load.
  call("host.get_pending_document", {})
    .then(function (doc) {
      handleDocumentOpen(doc);
    })
    .catch(function () {
      // Non-fatal: the host keeps the pending document until acknowledged.
    });
})();
