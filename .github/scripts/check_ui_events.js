// D-06 UI check: host events (no pending id) must reach the
// render path without throwing, and the pending-call path must
// keep working. Runs app.js against a stub DOM + webview.
// Usage: node check_ui_events.js [path-to-app.js]
"use strict";
const fs = require("fs");
const path = process.argv[2] || "apps/qassimz-host/ui/app.js";
const source = fs.readFileSync(path, "utf8");

function makeEl() {
  return {
    textContent: "",
    className: "",
    disabled: false,
    hidden: false,
    src: "",
    onload: null,
    onerror: null,
    listeners: {},
    addEventListener(name, fn) {
      (this.listeners[name] = this.listeners[name] || []).push(fn);
    },
    removeAttribute() {
      this.src = "";
    },
    setAttribute(name, value) {
      this[name] = value;
    },
  };
}
const elements = {
  status: makeEl(),
  version: makeEl(),
  "storage-status": makeEl(),
  "worker-status": makeEl(),
  degradation: makeEl(),
  "document-open": makeEl(),
  "document-layers": makeEl(),
  "document-readonly": makeEl(),
  "first-frame-open": makeEl(),
  "first-frame-status": makeEl(),
  "first-frame-image": makeEl(),
};
let listener = null;
const posted = [];
global.window = {
  location: { origin: "https://app.qassimz.local" },
  chrome: {
    webview: {
      addEventListener: (name, fn) => {
        if (name === "message") listener = fn;
      },
      postMessage: (msg) => posted.push(msg),
    },
  },
};
global.document = { getElementById: (id) => elements[id] || makeEl() };

eval(source);

function dispatch(data) {
  listener({ data });
}

let failures = 0;
function check(name, condition) {
  if (!condition) {
    console.error("FAIL: " + name);
    failures += 1;
  } else {
    console.log("ok: " + name);
  }
}

// Events without an id reach the render path.
dispatch({ v: 1, type: "host.storage_status", payload: { degraded: true, notes: "cache disabled" } });
check("storage event rendered", elements["storage-status"].textContent.includes("cache disabled"));
dispatch({ v: 1, type: "host.worker_status", payload: { state: "running", restart_count: 2, degraded: false, dropped_log_lines: 3 } });
check("worker event rendered", elements["worker-status"].textContent.includes("running"));
check("dropped lines rendered", elements["worker-status"].textContent.includes("3"));
dispatch({ v: 1, type: "host.degradation", payload: { reason: "worker failed" } });
check("degradation rendered", elements["degradation"].textContent.includes("worker failed"));

// Missing/partial payloads do not throw.
dispatch({ v: 1, type: "host.storage_status" });
dispatch({ v: 1, type: "host.worker_status", payload: null });
dispatch({ v: 1, type: "host.degradation", payload: {} });
dispatch(null);
dispatch({});
check("partial payloads survived", true);

// Pending-call path still resolves (host.ping was posted on load).
const ping = posted.find((m) => m.type === "host.ping");
check("ping posted", !!ping);
dispatch({ v: 1, id: ping.id, ok: true, result: { pong: true } });

const pendingDoc = posted.find((m) => m.type === "host.get_pending_document");
if (pendingDoc) {
  dispatch({ v: 1, id: pendingDoc.id, ok: true, result: { present: false } });
}

// Document open triggers host.open_document and renders layers + read-only warning.
dispatch({
  v: 1,
  type: "host.document_open",
  payload: { present: true, path: "/docs/a.psd", doc_type: "", origin: "shell", reason: "" },
});
const openDoc = posted.find((m) => m.type === "host.open_document");
check("open_document posted from document_open", !!openDoc);
if (openDoc) {
  dispatch({
    v: 1,
    id: openDoc.id,
    ok: true,
    result: {
      ok: true,
      width: 200,
      height: 200,
      colour_mode: "rgb",
      bit_depth: 8,
      source_format: "psd",
      read_only: true,
      read_only_warning: "read-only test warning",
      layer_count: 1,
      "layer.0.name": "Layer 1",
      "layer.0.kind": "raster",
      "layer.0.visible": true,
      "layer.0.opacity": 255,
      "layer.0.blend": "normal",
      "layer.0.depth": 0,
    },
  });
}
const ackDoc = posted.find((m) => m.type === "host.ack_document_open");
if (ackDoc) {
  dispatch({ v: 1, id: ackDoc.id, ok: true, result: { acknowledged: true } });
}

setTimeout(() => {
  const version = posted.find((m) => m.type === "host.get_version");
  check("version call followed ping", !!version);
  if (version) {
    dispatch({ v: 1, id: version.id, ok: true, result: { version: "0.0.0", commit: "test" } });
  }
  setTimeout(() => {
    check("version rendered", elements.version.textContent.includes("0.0.0"));
    check("document layers rendered", elements["document-layers"].textContent.includes("Layer 1 (raster, opacity 255, normal)"));
    check("document readonly rendered", elements["document-readonly"].textContent === "read-only test warning");
    if (failures > 0) {
      console.error(failures + " UI check(s) failed");
      process.exit(1);
    }
    console.log("ui events check: all passed");
  }, 50);
}, 50);

// E1 first frame: the preview button posts the picker request, the result
// event sets the image source and reveals it only after it loads, and a
// cancel or failure re-enables the button.
const frameButton = elements["first-frame-open"];
const frameStatus = elements["first-frame-status"];
const frameImage = elements["first-frame-image"];
check("preview button wired", (frameButton.listeners.click || []).length === 1);
posted.length = 0;
(frameButton.listeners.click || []).forEach((fn) => fn());
check("picker requested", posted.some((m) => m.type === "host.select_first_frame"));
check("button disabled while waiting", frameButton.disabled === true);
const transferId = "0123456789abcdef0123456789abcdef";
dispatch({
  v: 1,
  type: "host.result_ready",
  payload: {
    transfer_id: transferId,
    url: "https://app.qassimz.local/results/" + transferId,
    mime: "image/png",
    byte_size: 4,
    width: 64,
    height: 48,
    frame_number: 0,
  },
});
check("result sets the image source", frameImage.src === "https://app.qassimz.local/results/" + transferId);
check("image stays hidden until it loads", frameImage.hidden === true);
if (typeof frameImage.onload === "function") {
  frameImage.onload();
}
check("image shown once loaded", frameImage.hidden === false);
check("button re-enabled after load", frameButton.disabled === false);
check("status reports the frame", frameStatus.textContent.length > 0);
frameImage.src = "";
dispatch({
  v: 1,
  type: "host.result_ready",
  payload: {
    transfer_id: transferId,
    url: "https://evil.invalid/results/" + transferId,
    mime: "image/png",
    byte_size: 4,
    width: 64,
    height: 48,
    frame_number: 0,
  },
});
check("foreign origin ignored", frameImage.src === "");
dispatch({ v: 1, type: "host.result_ready", payload: { transfer_id: "short", url: "/results/short", mime: "image/png" } });
check("malformed result ignored", frameImage.src === "");
dispatch({ v: 1, type: "host.first_frame_cancelled", payload: {} });
check("cancel re-enables the button", frameButton.disabled === false);
dispatch({ v: 1, type: "host.first_frame_failed", payload: {} });
check("failure re-enables the button", frameButton.disabled === false);

if (failures > 0) {
  process.exit(1);
}
