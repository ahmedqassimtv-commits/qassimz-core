(function () {
  'use strict';
  let nextId = 1;
  let queued = false;
  let done = false;
  const pending = new Map();
  function call(type, payload) {
    return new Promise((resolve, reject) => {
      const id = 'frame-smoke-' + nextId++;
      pending.set(id, { resolve, reject });
      window.chrome.webview.postMessage({v: 1, id, type, payload});
    });
  }
  function finish(passed) {
    if (done) return;
    done = true;
    void call('host.selftest_first_frame_verdict', {passed});
  }
  window.chrome.webview.addEventListener('message', async ({data}) => {
    try {
      if (data.type === 'host.result_ready') {
        if (!queued || done) return finish(false);
        await window.checkFirstFrame(data.payload);
        return finish(true);
      }
      if (data.type === 'host.first_frame_failed') return finish(false);
      if (data.type === 'host.worker_status' && !queued && !done && data.payload.state === 'running') {
        queued = true;
        if (!(await call('host.selftest_first_frame', {})).queued) return finish(false);
      }
      const reply = pending.get(data.id);
      if (reply) {
        pending.delete(data.id);
        if (data.ok) reply.resolve(data.result);
        else reply.reject(new Error('host refused request'));
      }
    } catch (_) { finish(false); }
  });
  setTimeout(() => finish(false), 90000);
})();
