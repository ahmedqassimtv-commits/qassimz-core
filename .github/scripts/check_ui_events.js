// D-06 UI check: host events (no pending id) must reach the
// render path without throwing, and the pending-call path must
// keep working. Runs app.js against a stub DOM + webview.
// Usage: node check_ui_events.js [path-to-app.js]
"use strict";
const fs = require("fs");
const path = process.argv[2] || "apps/qassimz-host/ui/app.js";
const source = fs.readFileSync(path, "utf8");

function makeEl() {
  return { textContent: "", className: "" };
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
};
let listener = null;
const posted = [];
global.window = {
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
