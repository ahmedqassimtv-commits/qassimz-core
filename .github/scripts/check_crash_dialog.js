// Crash-dialog render check (Shell crash dialog): the notice
// renders only when present, in the host's language, with the
// exact approved copy, and its buttons post the right bridge
// calls. Runs crash-dialog.js against a stub DOM + webview.
// Usage: node check_crash_dialog.js [path-to-crash-dialog.js]
"use strict";
const fs = require("fs");
const path = process.argv[2] || "apps/qassimz-host/ui/crash-dialog.js";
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

function makeEl(tag) {
  const el = {
    tagName: (tag || "div").toUpperCase(),
    children: [],
    parentNode: null,
    className: "",
    id: "",
    type: "",
    attrs: {},
    listeners: {},
    _text: "",
    setAttribute(name, value) {
      this.attrs[name] = value;
    },
    appendChild(child) {
      child.parentNode = this;
      this.children.push(child);
      return child;
    },
    removeChild(child) {
      const i = this.children.indexOf(child);
      if (i >= 0) this.children.splice(i, 1);
      child.parentNode = null;
      return child;
    },
    addEventListener(name, fn) {
      (this.listeners[name] = this.listeners[name] || []).push(fn);
    },
    click() {
      (this.listeners.click || []).forEach((fn) => fn({ target: this }));
    },
    focus() {
      document.activeElement = this;
    },
  };
  Object.defineProperty(el, "textContent", {
    get() {
      return this._text + this.children.map((c) => c.textContent).join("");
    },
    set(value) {
      this._text = value;
      this.children = [];
    },
  });
  return el;
}

function findByClass(root, cls) {
  if (!root) return null;
  if ((root.className || "").split(" ").includes(cls)) return root;
  for (const child of root.children || []) {
    const found = findByClass(child, cls);
    if (found) return found;
  }
  return null;
}

const body = makeEl("body");
let messageListener = null;
const posted = [];
global.window = {
  chrome: {
    webview: {
      addEventListener: (name, fn) => {
        if (name === "message") messageListener = fn;
      },
      postMessage: (msg) => posted.push(msg),
    },
  },
};
global.document = {
  body,
  activeElement: null,
  createElement: (tag) => makeEl(tag),
  contains: (el) => {
    let node = el;
    while (node) {
      if (node === body) return true;
      node = node.parentNode;
    }
    return false;
  },
};

eval(source);

function dispatch(data) {
  messageListener({ data });
}

function respondTo(type, result) {
  const msg = posted.find((m) => m.type === type);
  if (!msg) throw new Error("no posted message of type " + type);
  dispatch({ v: 1, id: msg.id, ok: true, result });
}

function postedTypes() {
  return posted.map((m) => m.type);
}

async function tick() {
  await Promise.resolve();
  await Promise.resolve();
  await Promise.resolve();
}

(async () => {
  // a. present=false -> nothing renders.
  const first = window.CrashDialog.maybeShow();
  respondTo("host.get_crash_notice", {
    present: false,
    unacknowledged: 0,
    language: "en",
  });
  await first;
  check("present=false renders nothing", findByClass(body, "qz-crash") === null);

  // b. Arabic notice.
  posted.length = 0;
  const second = window.CrashDialog.maybeShow();
  respondTo("host.get_crash_notice", {
    present: true,
    unacknowledged: 1,
    language: "ar",
  });
  await second;
  let dialog = findByClass(body, "qz-crash");
  check("arabic dialog rendered", dialog !== null);
  check("arabic dir/lang", dialog.attrs.dir === "rtl" && dialog.attrs.lang === "ar");
  check(
    "arabic heading",
    findByClass(dialog, "qz-crash-title").textContent === "حصل خطأ غير متوقع"
  );
  const arBody = findByClass(dialog, "qz-crash-body");
  check("arabic body has two spans", arBody.children.length === 2);
  check(
    "arabic body lines",
    arBody.children[0].textContent === "البرنامج اتقفل فجأة المرة اللي فاتت." &&
      arBody.children[1].textContent === "اتحفظ تقرير عن المشكلة عشان نقدر نصلحها."
  );
  check(
    "arabic buttons",
    findByClass(dialog, "qz-crash-primary").textContent === "افتح مجلد التقارير" &&
      findByClass(dialog, "qz-crash-secondary").textContent === "تمام"
  );

  // f. No path-like text anywhere in the rendered dialog.
  const rendered = dialog.textContent;
  check(
    "no path text rendered",
    !rendered.includes("/") &&
      !rendered.includes("\\") &&
      !rendered.includes(".dmp") &&
      !rendered.includes("crashes")
  );

  // d. Primary: opened=true -> ack follows.
  posted.length = 0;
  findByClass(dialog, "qz-crash-primary").click();
  check("primary posts open", postedTypes().includes("host.open_crash_folder"));
  respondTo("host.open_crash_folder", { opened: true });
  await tick();
  check("opened=true acks", postedTypes().includes("host.ack_crash_notice"));
  respondTo("host.ack_crash_notice", { acknowledged: true });
  await tick();
  check("dialog closed after ack", findByClass(body, "qz-crash") === null);

  // c + d(false) + e. English notice, opened=false closes
  // without acking; then secondary acks only. The module shows
  // once per session, so re-eval it for a fresh session.
  eval(source);
  posted.length = 0;
  const third = window.CrashDialog.maybeShow();
  respondTo("host.get_crash_notice", {
    present: true,
    unacknowledged: 2,
    language: "en",
  });
  await third;
  dialog = findByClass(body, "qz-crash");
  check("english dialog rendered", dialog !== null);
  check("english dir/lang", dialog.attrs.dir === "ltr" && dialog.attrs.lang === "en");
  check(
    "english heading",
    findByClass(dialog, "qz-crash-title").textContent === "Something went wrong"
  );
  const enBody = findByClass(dialog, "qz-crash-body");
  check(
    "english body lines",
    enBody.children.length === 2 &&
      enBody.children[0].textContent ===
        "The Shell closed unexpectedly last time." &&
      enBody.children[1].textContent ===
        "A report was saved so the problem can be fixed."
  );
  check(
    "english buttons",
    findByClass(dialog, "qz-crash-primary").textContent ===
      "Open report folder" &&
      findByClass(dialog, "qz-crash-secondary").textContent === "Close"
  );

  posted.length = 0;
  findByClass(dialog, "qz-crash-primary").click();
  respondTo("host.open_crash_folder", { opened: false });
  await tick();
  check(
    "opened=false closes without ack",
    !postedTypes().includes("host.ack_crash_notice") &&
      findByClass(body, "qz-crash") === null
  );

  eval(source);
  posted.length = 0;
  const fifth = window.CrashDialog.maybeShow();
  respondTo("host.get_crash_notice", {
    present: true,
    unacknowledged: 1,
    language: "en",
  });
  await fifth;
  dialog = findByClass(body, "qz-crash");
  posted.length = 0;
  findByClass(dialog, "qz-crash-secondary").click();
  check(
    "secondary posts ack only",
    postedTypes().length === 1 && postedTypes()[0] === "host.ack_crash_notice"
  );
  respondTo("host.ack_crash_notice", { acknowledged: true });
  await tick();
  check("secondary closes", findByClass(body, "qz-crash") === null);

  if (failures > 0) {
    console.error(failures + " crash-dialog check(s) failed");
    process.exit(1);
  }
  console.log("crash dialog checks passed");
})();
