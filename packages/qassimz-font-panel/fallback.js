// packages/qassimz-font-panel/fallback.js — the page the host loads when the
// panel itself fails to load (§6.4). It shows the facts the host put in the
// query string: the resolved ui folder, the URL it tried, the log file, and
// whether index.html was readable at that moment. Nothing here invents a
// reason: it prints what the host measured, in Arabic and English.
(function () {
  "use strict";

  var strings = {
    ar: {
      headline: "تعذّر تحميل الواجهة.",
      explain: "الصفحة الرئيسية لم تُفتح داخل التطبيق. التفاصيل أدناه.",
      heading: "التفاصيل",
      ui: "مجلد الواجهة",
      home: "عنوان الصفحة",
      log: "ملف السجل",
      state: "حالة index.html",
      hint: "أرسل ملف السجل مع التقرير: هو الذي يسمّي السبب.",
      reload: "إعادة المحاولة",
      toggle: "English"
    },
    en: {
      headline: "The interface failed to load.",
      explain: "The main page did not open inside the app. The details are below.",
      heading: "Details",
      ui: "UI folder",
      home: "Page URL",
      log: "Log file",
      state: "index.html",
      hint: "Send the log file with the report: it names the reason.",
      reload: "Try again",
      toggle: "العربية"
    }
  };

  var language = "ar";
  var params = new URLSearchParams(window.location.search);

  function el(id) {
    return document.getElementById(id);
  }

  function value(key, fallback) {
    var text = params.get(key);
    return text && text.length > 0 ? text : fallback;
  }

  function applyLanguage() {
    var t = strings[language];
    document.documentElement.lang = language;
    document.documentElement.dir = language === "ar" ? "rtl" : "ltr";
    el("headline").textContent = t.headline;
    el("explain").textContent = t.explain;
    el("detail-heading").textContent = t.heading;
    el("dt-ui").textContent = t.ui;
    el("dt-home").textContent = t.home;
    el("dt-log").textContent = t.log;
    el("dt-state").textContent = t.state;
    el("hint").textContent = t.hint;
    el("reload").textContent = t.reload;
    el("language-toggle").textContent = t.toggle;
  }

  // Values come from the query string and are rendered as text only — never
  // as markup.
  el("ui-folder").textContent = value("ui", "—");
  el("home-url").textContent = value("home", "—");
  el("log-file").textContent = value("log", "—");
  el("index-state").textContent = value("index", "—");

  el("language-toggle").addEventListener("click", function () {
    language = language === "ar" ? "en" : "ar";
    applyLanguage();
  });

  // The host reloads the main UI on this message; it never restarts the
  // process.
  el("reload").addEventListener("click", function () {
    if (!window.chrome || !window.chrome.webview) {
      return;
    }
    window.chrome.webview.postMessage({
      v: 1,
      id: "fontdraft-fallback-reload-1",
      type: "host.reload_ui",
      payload: {}
    });
  });

  applyLanguage();
})();
