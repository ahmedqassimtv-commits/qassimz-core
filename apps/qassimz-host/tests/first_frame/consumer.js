// Test consumer for the real WebView2 path. Run after subscribing to the
// bridge event and before asking the host to select the known fixture.
(function () {
  'use strict';
  const keys = ['byte_size', 'frame_number', 'height', 'mime', 'transfer_id', 'url', 'width'];
  const points = [[12, 12], [52, 12], [12, 36], [52, 36]];
  const colors = [[220, 31, 47], [29, 188, 61], [36, 66, 218], [206, 186, 40]];
  function requireCheck(condition, description) {
    if (!condition) throw new Error(description);
  }
  async function checkFirstFrame(payload) {
    requireCheck(payload && Object.keys(payload).sort().join(',') === keys.join(','),
      'wrong ready-event keys');
    requireCheck(typeof payload.transfer_id === 'string' && /^[0-9a-f]{32}$/.test(payload.transfer_id),
      'invalid transfer ID');
    requireCheck(payload.url === location.origin + '/results/' + payload.transfer_id,
      'wrong result URL');
    requireCheck(payload.frame_number === 0 && payload.width === 64 && payload.height === 48,
      'wrong frame or dimensions');
    requireCheck(payload.mime === 'image/png' && Number.isSafeInteger(payload.byte_size) &&
      payload.byte_size > 0, 'invalid MIME or byte size');
    let response;
    try {
      response = await fetch(payload.url, {cache: 'no-store', redirect: 'error'});
    } catch (err) {
      throw new Error('fetch failed for ' + payload.url + ': ' +
                      ((err && err.name) || 'error') + ' ' + ((err && err.message) || ''));
    }
    requireCheck(response.status === 200, 'frame was not immediately available');
    requireCheck(response.headers.get('content-type') === payload.mime, 'wrong HTTP MIME');
    const blob = await response.blob();
    requireCheck(blob.size === payload.byte_size, 'wrong HTTP byte count');
    const bitmap = await createImageBitmap(blob, {colorSpaceConversion: 'none'});
    try {
      requireCheck(bitmap.width === payload.width && bitmap.height === payload.height,
        'image dimensions differ from event');
      const canvas = document.createElement('canvas');
      canvas.width = bitmap.width;
      canvas.height = bitmap.height;
      const context = canvas.getContext('2d', {willReadFrequently: true});
      context.drawImage(bitmap, 0, 0);
      points.forEach(([x, y], index) => {
        const pixel = context.getImageData(x, y, 1, 1).data;
        requireCheck(pixel[3] === 255 && colors[index].every((v, c) => Math.abs(v - pixel[c]) <= 4),
          'frame pixel mismatch at ' + x + ',' + y + ': ' + Array.from(pixel).join(','));
      });
    } finally {
      bitmap.close();
    }
    const missing = payload.transfer_id === '0'.repeat(32) ? '1'.repeat(32) : '0'.repeat(32);
    const miss = await fetch(location.origin + '/results/' + missing, {cache: 'no-store', redirect: 'error'});
    requireCheck(miss.status === 404 && (await miss.arrayBuffer()).byteLength === 0,
      'unknown result did not return an empty 404');
  }
  window.checkFirstFrame = checkFirstFrame;
})();
