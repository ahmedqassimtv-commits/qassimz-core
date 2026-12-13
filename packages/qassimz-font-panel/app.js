// packages/qassimz-font-panel/app.js — the FontDraft font panel (ORDER 66
// Stage B).
//
// Talks to the host over bridge protocol v1: request {v:1, id, type,
// payload}, response {v, id, ok, result} or {v, id, ok:false, error}.
// Lists arrive as objects with contiguous numeric string keys plus a count
// (docs/ENGINE_API.md, bridge section), so every list read here walks
// 0..count-1 and never assumes an array.
//
// Nothing here activates a font: activation is Stage C. A deprecated face
// is listed and refused, and a specimen renders in the UI font until the
// faces are served.
(function () {
  "use strict";

  var strings = {
    ar: {
      title: "FontDraft",
      library: "المكتبة",
      specimen: "العيّنة",
      empty: "اختر عائلة من المكتبة.",
      filter: "ابحث عن عائلة",
      specimenText: "نص العيّنة",
      size: "الحجم",
      licence: "الترخيص",
      excluded: "عائلات غير مشمولة",
      weights: "الأوزان",
      deprecated: "موقوف",
      loading: "جارٍ التحميل…",
      noLibrary: "لم تُحمَّل المكتبة.",
      toggle: "English",
      designer: "المصمّم",
      languages: "اللغات",
      files: "الملفات",
      notServed: "غير مخدوم",
      nothingServed: "لم يُخدَّم أي وزن لهذه العائلة."
    },
    en: {
      title: "FontDraft",
      library: "Library",
      specimen: "Specimen",
      empty: "Pick a family from the library.",
      filter: "Search families",
      specimenText: "Specimen text",
      size: "Size",
      licence: "Licence",
      excluded: "Families not included",
      weights: "Weights",
      deprecated: "deprecated",
      loading: "Loading…",
      noLibrary: "No font library loaded.",
      toggle: "العربية",
      designer: "Designer",
      languages: "Languages",
      files: "Files",
      notServed: "not served",
      nothingServed: "No weight of this family could be served."
    }
  };

  var state = {
    language: "ar",
    families: [],
    detail: null,
    status: null,
    faces: null
  };

  var pending = {};
  var nextId = 1;

  // The panel ships under a CSP with style-src 'self', so an inline style
  // attribute or a <style> element is refused by the page's own policy. The
  // dynamic rules (@font-face for the served faces, the specimen size) go
  // through a constructed stylesheet instead, which the policy allows.
  var dynamicSheet = null;
  if (typeof CSSStyleSheet === "function") {
    dynamicSheet = new CSSStyleSheet();
    document.adoptedStyleSheets = document.adoptedStyleSheets.concat([dynamicSheet]);
  }

  function setDynamicRules(rules) {
    if (!dynamicSheet) {
      return;
    }
    dynamicSheet.replaceSync(rules.join("\n"));
  }

  function t(key) {
    return strings[state.language][key] || key;
  }

  function call(type, payload) {
    return new Promise(function (resolve, reject) {
      if (!window.chrome || !window.chrome.webview) {
        reject(new Error("no host bridge"));
        return;
      }
      var id = "fontdraft-" + nextId++;
      pending[id] = { resolve: resolve, reject: reject };
      window.chrome.webview.postMessage({
        v: 1,
        id: id,
        type: type,
        payload: payload || {}
      });
    });
  }

  window.chrome.webview.addEventListener("message", function (event) {
    var message = event.data || {};
    var waiter = pending[message.id];
    if (!waiter) {
      return;
    }
    delete pending[message.id];
    if (message.ok) {
      waiter.resolve(message.result || {});
    } else {
      waiter.reject(new Error((message.error && message.error.code) || "failed"));
    }
  });

  // A list that arrived as {count, "<n>": item} becomes an array, walking
  // exactly the keys the host promised.
  function listOf(object, countKey) {
    var out = [];
    if (!object) {
      return out;
    }
    var count = typeof object[countKey] === "number" ? object[countKey] : 0;
    for (var i = 0; i < count; i += 1) {
      var item = object[String(i)];
      if (item) {
        out.push(item);
      }
    }
    return out;
  }

  function el(id) {
    return document.getElementById(id);
  }

  function familyName(family) {
    if (state.language === "ar" && family.name_ar) {
      return family.name_ar;
    }
    return family.name || family.id;
  }

  function showError(message) {
    var box = el("error");
    box.textContent = message;
    box.hidden = false;
  }

  function renderStatus() {
    var status = state.status || {};
    el("library-line").textContent =
      (status.library || "") + " · " + (status.library_version || "");
    var notice = el("notice");
    if (status.notice) {
      notice.textContent = status.notice;
      notice.hidden = false;
    }
    var excluded = el("excluded-list");
    excluded.textContent = "";
    listOf(status.excluded, "excluded_count").forEach(function (entry) {
      var item = document.createElement("li");
      var name = document.createElement("strong");
      name.textContent = entry.name || entry.id;
      var reason = document.createElement("span");
      reason.className = "muted";
      reason.textContent = " — " + (entry.reason || "");
      item.appendChild(name);
      item.appendChild(reason);
      excluded.appendChild(item);
    });
  }

  function renderFamilies() {
    var list = el("families");
    list.textContent = "";
    var query = (el("filter").value || "").trim().toLowerCase();
    state.families.forEach(function (family) {
      var label = familyName(family);
      if (query && label.toLowerCase().indexOf(query) === -1 &&
          (family.id || "").toLowerCase().indexOf(query) === -1) {
        return;
      }
      var item = document.createElement("li");
      var button = document.createElement("button");
      button.type = "button";
      button.className = "card";
      var name = document.createElement("span");
      name.className = "card-name";
      name.textContent = label;
      var meta = document.createElement("span");
      meta.className = "card-meta";
      // The count lives inside the list object, per the payload contract:
      // {count, "<n>": item}. Reading it as a sibling of the list is what left
      // the panel empty.
      var weightCount = family.weights && typeof family.weights.weight_count === "number"
        ? family.weights.weight_count
        : 0;
      meta.textContent = (family.designer || "") + " · " +
        weightCount + " " + t("weights");
      button.appendChild(name);
      button.appendChild(meta);
      button.addEventListener("click", function () {
        showFamily(family);
      });
      item.appendChild(button);
      list.appendChild(item);
    });
  }

  // The faces the host actually served for this family, by font id.
  function servedFace(fontId) {
    var faces = (state.faces && state.faces.faces) || {};
    var count = (state.faces && state.faces.face_count) || 0;
    for (var i = 0; i < count; i += 1) {
      var face = faces[String(i)];
      if (face && face.font_id === fontId) {
        return face;
      }
    }
    return null;
  }

  function faceFamilyName(fontId) {
    return "fd-" + fontId;
  }

  function renderSpecimens() {
    var family = state.detail;
    if (!family) {
      return;
    }
    var text = el("specimen-text").value || "";
    var size = el("specimen-size").value;
    el("specimen-size-value").textContent = size;
    var rules = [".specimen-text { font-size: " + size + "px; }"];
    var box = el("specimens");
    box.textContent = "";
    listOf(family.weights, "weight_count").forEach(function (slot) {
      var row = document.createElement("div");
      row.className = "specimen";
      var face = servedFace(slot.font_id);
      if (slot.deprecated || !slot.usable) {
        row.className += " specimen-unavailable";
      } else if (!face) {
        row.className += " specimen-unserved";
      }
      if (face) {
        // @font-face for the served file: the page fetches it from the mapped
        // fonts host, which is the whole point of Stage C.
        rules.push(
          "@font-face { font-family: \"" + faceFamilyName(slot.font_id) +
          "\"; src: url(\"" + face.url + "\") format(\"" +
          (face.format === "otf" ? "opentype" : "truetype") +
          "\"); font-weight: " + (slot.weight || 400) + "; font-style: " +
          (slot.style === "italic" ? "italic" : "normal") + "; }");
        rules.push(
          ".face-" + slot.font_id + " { font-family: \"" +
          faceFamilyName(slot.font_id) + "\", inherit; }");
      }
      var sample = document.createElement("p");
      sample.className = "specimen-text" + (face ? " face-" + slot.font_id : "");
      sample.textContent = text;
      var label = document.createElement("span");
      label.className = "specimen-label";
      label.textContent = (slot.weight || "") + " · " + (slot.style || "") +
        (slot.deprecated ? " · " + t("deprecated") : "") +
        (!face && !slot.deprecated ? " · " + t("notServed") : "");
      row.appendChild(sample);
      row.appendChild(label);
      box.appendChild(row);
    });
    setDynamicRules(rules);
  }

  // Ask the host to materialise this family's faces and serve them.
  function activate(family) {
    state.faces = null;
    return call("fonts.activate", { family_id: family.id }).then(function (reply) {
      if (reply.error) {
        showError(reply.error);
        return;
      }
      state.faces = reply;
      if (!reply.face_count) {
        showError(t("nothingServed"));
      }
      renderSpecimens();
    }).catch(function (error) {
      showError(String(error && error.message ? error.message : error));
    });
  }

  function renderLicence() {
    var family = state.detail;
    var list = el("licence");
    list.textContent = "";
    var licence = (family && family.licence) || {};
    var rows = [
      ["SPDX", licence.spdx],
      ["Name", licence.name],
      ["URL", licence.url],
      ["File", licence.file],
      ["SHA-256", licence.file_sha256]
    ];
    rows.forEach(function (row) {
      if (!row[1]) {
        return;
      }
      var term = document.createElement("dt");
      term.textContent = row[0];
      var value = document.createElement("dd");
      value.textContent = row[1];
      list.appendChild(term);
      list.appendChild(value);
    });
  }

  function showFamily(family) {
    state.detail = family;
    el("empty").hidden = true;
    el("family-detail").hidden = false;
    el("family-name").textContent = familyName(family);
    el("family-meta").textContent = [
      family.designer ? t("designer") + ": " + family.designer : "",
      family.languages ? t("languages") + ": " + family.languages : ""
    ].filter(Boolean).join(" · ");
    renderSpecimens();
    renderLicence();
    activate(family);
  }

  function applyLanguage() {
    var arabic = state.language === "ar";
    document.documentElement.lang = arabic ? "ar" : "en";
    document.documentElement.dir = arabic ? "rtl" : "ltr";
    el("library-heading").textContent = t("library");
    el("detail-heading").textContent = t("specimen");
    el("empty").textContent = t("empty");
    el("filter").placeholder = t("filter");
    el("language-toggle").textContent = t("toggle");
    el("loading").textContent = t("loading");
    if (state.detail) {
      el("family-name").textContent = familyName(state.detail);
      renderSpecimens();
    }
    renderFamilies();
  }

  async function loadAll() {
    el("loading").hidden = false;
    try {
      var status = await call("fonts.status", {});
      if (status.error) {
        showError(status.error);
        return;
      }
      state.status = status;
      renderStatus();

      var families = [];
      var cursor = "";
      for (var page = 0; page < 200; page += 1) {
        var reply = await call("fonts.families", { cursor: cursor, limit: 32 });
        if (reply.error) {
          showError(reply.error);
          break;
        }
        families = families.concat(listOf(reply.families, "family_count"));
        if (!reply.has_more || !reply.next_cursor) {
          break;
        }
        cursor = reply.next_cursor;
      }
      state.families = families;
      renderFamilies();
      if (families.length > 0) {
        showFamily(families[0]);
      }
    } catch (error) {
      showError(String(error && error.message ? error.message : error));
    } finally {
      el("loading").hidden = true;
    }
  }

  el("language-toggle").addEventListener("click", function () {
    state.language = state.language === "ar" ? "en" : "ar";
    applyLanguage();
  });
  el("filter").addEventListener("input", renderFamilies);
  el("specimen-text").addEventListener("input", renderSpecimens);
  el("specimen-size").addEventListener("input", renderSpecimens);

  applyLanguage();
  loadAll();
})();
