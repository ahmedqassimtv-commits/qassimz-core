// Fallback page (Step 4, §6.4): the Restart button posts host.reload_ui
// to the host; the host reloads the main UI (ui/index.html).
(function () {
  "use strict";
  var button = document.getElementById("reload");
  var status = document.getElementById("status");
  button.addEventListener("click", function () {
    status.textContent = "جارٍ إعادة تحميل الواجهة…";
    button.disabled = true;
    window.chrome.webview.postMessage({
      v: 1,
      id: "fallback-reload-1",
      type: "host.reload_ui",
      payload: {}
    });
  });
})();
