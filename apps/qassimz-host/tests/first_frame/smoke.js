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
  let reason = 'no verdict was reached';
  function finish(passed, why) {
    if (done) return;
    done = true;
    if (why) reason = String(why).slice(0, 180);
    void call('host.selftest_first_frame_verdict', {passed, reason});
  }
  window.chrome.webview.addEventListener('message', async ({data}) => {
    try {
      if (data.type === 'host.result_ready') {
        if (!queued || done) return finish(false, 'result arrived before it was requested');
        await window.checkFirstFrame(data.payload);
        return finish(true, 'result verified');
      }
      if (data.type === 'host.first_frame_failed') return finish(false, 'host reported a failed frame');
      if (data.type === 'host.first_frame_cancelled') return finish(false, 'host reported a cancelled selection');
      if (data.type === 'host.worker_status' && !queued && !done && data.payload.state === 'running') {
        queued = true;
        if (!(await call('host.selftest_first_frame', {})).queued) return finish(false, 'host refused the frame request');
      }
      const reply = pending.get(data.id);
      if (reply) {
        pending.delete(data.id);
        if (data.ok) reply.resolve(data.result);
        else reply.reject(new Error('host refused request'));
      }
    } catch (err) { finish(false, (err && (err.name + ': ' + err.message)) || 'assertion threw'); }
  });
  setTimeout(() => finish(false, 'timed out waiting for the result'), 90000);
})();
