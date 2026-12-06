// Crash-recovery dialog (Shell crash dialog): shown once on the
// launch after a crash, over the app UI. Owns its own bridge
// transport with "crash-" message ids so it can never collide
// with app.js, and never shows a path, a dump name, or an
// exception string. Nothing leaves the machine: the only
// actions open the report folder locally or acknowledge.
(function () {
  "use strict";

  var COPY = {
    en: {
      heading: "Something went wrong",
      body1: "The Shell closed unexpectedly last time.",
      body2: "A report was saved so the problem can be fixed.",
      primary: "Open report folder",
      secondary: "Close"
    },
    ar: {
      heading: "حصل خطأ غير متوقع",
      body1: "البرنامج اتقفل فجأة المرة اللي فاتت.",
      body2: "اتحفظ تقرير عن المشكلة عشان نقدر نصلحها.",
      primary: "افتح مجلد التقارير",
      secondary: "تمام"
    }
  };

  var pending = new Map();
  var nextId = 1;
  var shown = false;

  function call(type) {
    return new Promise(function (resolve, reject) {
      var id = "crash-" + nextId++;
      pending.set(id, { resolve: resolve, reject: reject });
      window.chrome.webview.postMessage({
        v: 1,
        id: id,
        type: type,
        payload: {}
      });
      setTimeout(function () {
        if (pending.has(id)) {
          pending.delete(id);
          reject(new Error("timeout waiting for " + type));
        }
      }, 10000);
    });
  }

  window.chrome.webview.addEventListener("message", function (event) {
    var msg = event && event.data;
    if (!msg || typeof msg.id !== "string" || !pending.has(msg.id)) {
      return;
    }
    var entry = pending.get(msg.id);
    pending.delete(msg.id);
    if (msg.ok === true) {
      entry.resolve(msg.result || {});
    } else {
      entry.reject(new Error("bridge call failed"));
    }
  });

  function buildDialog(notice) {
    var arabic = notice.language === "ar";
    var copy = arabic ? COPY.ar : COPY.en;

    var scrim = document.createElement("div");
    scrim.className = "qz-crash-scrim";

    var dialog = document.createElement("div");
    dialog.className = "qz-crash";
    dialog.setAttribute("role", "dialog");
    dialog.setAttribute("aria-modal", "true");
    dialog.setAttribute("aria-labelledby", "qz-crash-title");
    dialog.setAttribute("dir", arabic ? "rtl" : "ltr");
    dialog.setAttribute("lang", arabic ? "ar" : "en");

    var mark = document.createElement("div");
    mark.className = "qz-crash-mark";
    mark.setAttribute("aria-hidden", "true");
    var markText = document.createElement("span");
    markText.textContent = "QZ";
    mark.appendChild(markText);
    dialog.appendChild(mark);

    var title = document.createElement("h1");
    title.className = "qz-crash-title";
    title.id = "qz-crash-title";
    title.textContent = copy.heading;
    dialog.appendChild(title);

    var body = document.createElement("p");
    body.className = "qz-crash-body";
    var line1 = document.createElement("span");
    line1.textContent = copy.body1;
    var line2 = document.createElement("span");
    line2.textContent = copy.body2;
    body.appendChild(line1);
    body.appendChild(line2);
    dialog.appendChild(body);

    var rule = document.createElement("div");
    rule.className = "qz-crash-rule";
    dialog.appendChild(rule);

    var actions = document.createElement("div");
    actions.className = "qz-crash-actions";
    var secondary = document.createElement("button");
    secondary.type = "button";
    secondary.className = "qz-crash-secondary";
    secondary.textContent = copy.secondary;
    var primary = document.createElement("button");
    primary.type = "button";
    primary.className = "qz-crash-primary";
    primary.textContent = copy.primary;
    actions.appendChild(secondary);
    actions.appendChild(primary);
    dialog.appendChild(actions);

    scrim.appendChild(dialog);
    return { scrim: scrim, dialog: dialog, primary: primary, secondary: secondary };
  }

  function maybeShow() {
    if (shown) {
      return Promise.resolve();
    }
    return call("host.get_crash_notice")
      .then(function (notice) {
        if (!notice || notice.present !== true) {
          return;
        }
        shown = true;
        var previouslyFocused = document.activeElement || null;
        var parts = buildDialog(notice);
        var scrim = parts.scrim;
        var closed = false;

        function close() {
          if (closed) {
            return;
          }
          closed = true;
          if (scrim.parentNode) {
            scrim.parentNode.removeChild(scrim);
          }
          if (
            previouslyFocused &&
            document.contains(previouslyFocused) &&
            typeof previouslyFocused.focus === "function"
          ) {
            previouslyFocused.focus();
          }
        }

        function acknowledgeThenClose() {
          call("host.ack_crash_notice")
            .catch(function () {
              // Acknowledging is best-effort from the UI side: a
              // failed ack leaves the notice for the next launch,
              // it never traps the user in the dialog.
            })
            .then(close);
        }

        parts.secondary.addEventListener("click", function () {
          acknowledgeThenClose();
        });

        parts.primary.addEventListener("click", function () {
          call("host.open_crash_folder")
            .then(function (result) {
              if (result && result.opened === true) {
                acknowledgeThenClose();
              } else {
                close();
              }
            })
            .catch(function () {
              close();
            });
        });

        parts.dialog.addEventListener("keydown", function (event) {
          if (event.key === "Escape") {
            event.preventDefault();
            acknowledgeThenClose();
            return;
          }
          if (event.key === "Enter") {
            var target = event.target;
            var isButton =
              target &&
              typeof target.tagName === "string" &&
              target.tagName.toLowerCase() === "button";
            if (!isButton) {
              event.preventDefault();
              parts.primary.click();
            }
            return;
          }
          if (event.key === "Tab") {
            event.preventDefault();
            var buttons = [parts.secondary, parts.primary];
            var index = buttons.indexOf(document.activeElement);
            var next = event.shiftKey
              ? buttons[(index + buttons.length - 1) % buttons.length]
              : buttons[(index + 1) % buttons.length];
            next.focus();
          }
        });

        document.body.appendChild(scrim);
        parts.primary.focus();
      })
      .catch(function (err) {
        // A failed notice must never break the app UI.
        if (typeof console !== "undefined" && console.warn) {
          console.warn("crash notice unavailable:", err && err.message);
        }
      });
  }

  window.CrashDialog = { maybeShow: maybeShow };
})();
