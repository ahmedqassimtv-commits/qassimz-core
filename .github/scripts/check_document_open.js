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
  const el = { className: "" };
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
  //    posts host.ack_document_open.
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
  const renderIdx = timeline.findIndex((e) => e.startsWith("render:"));
  const ackIdx = timeline.indexOf("post:host.ack_document_open");
  check(
    "render ran strictly before ack_document_open",
    renderIdx >= 0 && ackIdx > renderIdx
  );

  if (ackCalls.length > 0) {
    dispatch({
      v: 1,
      id: ackCalls[0].id,
      ok: true,
      result: { acknowledged: true },
    });
  }

  if (failures > 0) {
    console.error(failures + " document-open UI check(s) failed");
    process.exit(1);
  }
  console.log("document-open UI check: all passed");
}, 50);
