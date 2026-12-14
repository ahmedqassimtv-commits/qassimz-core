// ORDER 54 Stage 1 PR 3 UI check: on load the page posts
// host.get_pending_document exactly once; an inbound host.document_open
// with present=true reaches the render path without throwing; and
// host.ack_document_open is posted only after the load/render path ran,
// never before. Runs app.js against a stub DOM + webview.
// Usage: node check_document_open.js [path-to-app.js]
"use strict";
const fs = require("fs");
const path = process.argv[2] || "apps/qassimz-host/ui/app.js";
const source = fs.readFileSync(path, "utf8");

let failures = 0;
function check(name, condition) {
  if (!condition) {
    console.error("FAIL: " + name);
    failures += 1;
  } else {
    console.log("ok: " + name);
  }
}

const timeline = [];
function makeEl(id) {
  let text = "";
  // The page wires interactive controls at load time (the E1 preview
  // button), so a stub element has to carry the shape a real one has.
  const el = {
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
  Object.defineProperty(el, "textContent", {
    get() {
      return text;
    },
    set(value) {
      text = String(value);
      if (id === "document-open") {
        timeline.push("render:" + text);
      }
    },
  });
  return el;
}

const elements = {
  status: makeEl("status"),
  version: makeEl("version"),
  "storage-status": makeEl("storage-status"),
  "worker-status": makeEl("worker-status"),
  degradation: makeEl("degradation"),
  "document-open": makeEl("document-open"),
  "document-layers": makeEl("document-layers"),
  "document-readonly": makeEl("document-readonly"),
};

let listener = null;
const posted = [];
global.window = {
  chrome: {
    webview: {
      addEventListener: (name, fn) => {
        if (name === "message") listener = fn;
      },
      postMessage: (msg) => {
        posted.push(msg);
        timeline.push("post:" + msg.type);
      },
    },
  },
};
global.document = { getElementById: (id) => elements[id] || makeEl(id) };

eval(source);

function dispatch(data) {
  listener({ data });
}

// 1. On load, host.get_pending_document is posted exactly once, and
//    host.ack_document_open has NOT been posted yet.
const pendingCalls = posted.filter((m) => m.type === "host.get_pending_document");
check("get_pending_document posted exactly once on load", pendingCalls.length === 1);
check(
  "ack_document_open not posted before load completes",
  posted.filter((m) => m.type === "host.ack_document_open").length === 0
);

// Respond to host.get_pending_document with present=false -> no ack.
dispatch({
  v: 1,
  id: pendingCalls[0].id,
  ok: true,
  result: { present: false, path: "", doc_type: "", origin: "", reason: "" },
});

// Resolve ping + version cleanly so no dangling timeouts remain.
const ping = posted.find((m) => m.type === "host.ping");
if (ping) {
  dispatch({ v: 1, id: ping.id, ok: true, result: { pong: true } });
}

setTimeout(() => {
  const version = posted.find((m) => m.type === "host.get_version");
  if (version) {
    dispatch({
      v: 1,
      id: version.id,
      ok: true,
      result: { version: "0.0.0", commit: "test" },
    });
  }

  check(
    "present=false does not post ack_document_open",
    posted.filter((m) => m.type === "host.ack_document_open").length === 0
  );

  // 2. Partial/null host.document_open payloads do not throw or ack.
  dispatch({ v: 1, type: "host.document_open" });
  dispatch({ v: 1, type: "host.document_open", payload: null });
  dispatch({ v: 1, type: "host.document_open", payload: { present: false } });
  check(
    "partial/false document_open does not post ack",
    posted.filter((m) => m.type === "host.ack_document_open").length === 0
  );

  // 3. Inbound host.document_open with present=true renders first, then
  //    posts host.ack_document_open and host.open_document.
  timeline.length = 0;
  dispatch({
    v: 1,
    type: "host.document_open",
    payload: {
      present: true,
      path: "C:\\Docs\\sample.qdt",
      doc_type: "com.qassimz.document",
      origin: "shell",
      reason: "",
    },
  });

  check(
    "document_open rendered path",
    elements["document-open"].textContent.includes("C:\\Docs\\sample.qdt")
  );
  const ackCalls = posted.filter((m) => m.type === "host.ack_document_open");
  check("ack_document_open posted after render", ackCalls.length === 1);
  const openCalls = posted.filter((m) => m.type === "host.open_document");
  check("open_document posted once after render", openCalls.length === 1);
  const renderIdx = timeline.findIndex((e) => e.startsWith("render:"));
  const ackIdx = timeline.indexOf("post:host.ack_document_open");
  const openIdx = timeline.indexOf("post:host.open_document");
  check(
    "render ran strictly before ack_document_open",
    renderIdx >= 0 && ackIdx > renderIdx
  );
  check(
    "render ran strictly before open_document",
    renderIdx >= 0 && openIdx > renderIdx
  );

  if (ackCalls.length > 0) {
    dispatch({
      v: 1,
      id: ackCalls[0].id,
      ok: true,
      result: { acknowledged: true },
    });
  }

  // 4. Respond to host.open_document with nested layers + read-only warning.
  if (openCalls.length > 0) {
    check(
      "open_document carries path",
      openCalls[0].payload && openCalls[0].payload.path === "C:\\Docs\\sample.qdt"
    );
    dispatch({
      v: 1,
      id: openCalls[0].id,
      ok: true,
      result: {
        ok: true,
        width: 200,
        height: 200,
        colour_mode: "rgb",
        bit_depth: 8,
        source_format: "psd",
        read_only: true,
        read_only_warning: "SVG opened read-only",
        layer_count: 2,
        "layer.0.name": "Group 1",
        "layer.0.kind": "group",
        "layer.0.visible": true,
        "layer.0.opacity": 255,
        "layer.0.blend": "pass_through",
        "layer.0.depth": 0,
        "layer.1.name": "Layer 1",
        "layer.1.kind": "raster",
        "layer.1.visible": false,
        "layer.1.opacity": 128,
        "layer.1.blend": "multiply",
        "layer.1.depth": 1,
      },
    });
  }

  setTimeout(() => {
    const layersText = elements["document-layers"].textContent;
    check(
      "layers rendered parent line",
      layersText.includes("Group 1 (group, opacity 255, pass_through)")
    );
    check(
      "layers rendered indented hidden child line",
      layersText.includes("  Layer 1 (raster, opacity 128, multiply) hidden")
    );
    check(
      "readonly warning rendered",
      elements["document-readonly"].textContent === "SVG opened read-only"
    );

    // 5. Failure reply renders code + message and clears readonly warning.
    dispatch({
      v: 1,
      type: "host.document_open",
      payload: {
        present: true,
        path: "C:\\Docs\\missing.psd",
        doc_type: "",
        origin: "shell",
        reason: "",
      },
    });
    const allOpenCalls = posted.filter((m) => m.type === "host.open_document");
    const allAckCalls = posted.filter((m) => m.type === "host.ack_document_open");
    if (allAckCalls.length > 1) {
      dispatch({
        v: 1,
        id: allAckCalls[1].id,
        ok: true,
        result: { acknowledged: true },
      });
    }
    if (allOpenCalls.length > 1) {
      dispatch({
        v: 1,
        id: allOpenCalls[1].id,
        ok: true,
        result: {
          ok: false,
          code: "file_not_found",
          message: "document file does not exist",
        },
      });
    }
    setTimeout(() => {
      check(
        "failure reply rendered code and message",
        elements["document-layers"].textContent.includes("file_not_found") &&
          elements["document-layers"].textContent.includes("document file does not exist")
      );
      check(
        "failure reply clears readonly element",
        elements["document-readonly"].textContent === ""
      );

      if (failures > 0) {
        console.error(failures + " document-open UI check(s) failed");
        process.exit(1);
      }
      console.log("document-open UI check: all passed");
    }, 50);
  }, 50);
}, 50);
