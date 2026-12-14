'use strict';
const assert = require('node:assert/strict');
const {readFileSync} = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const origin = 'https://app.qassimz.local';
const id = '0123456789abcdef0123456789abcdef';
const base = {transfer_id: id, url: origin + '/results/' + id, mime: 'image/png',
  byte_size: 333, width: 64, height: 48, frame_number: 0};
const script = readFileSync(path.join(__dirname, 'consumer.js'), 'utf8');
const good = [[220, 31, 47, 255], [29, 188, 61, 255], [36, 66, 218, 255], [206, 186, 40, 255]];
function consumer(config = {}) {
  const checks = {fetches: [], closed: false};
  const sandbox = {
    window: {}, location: {origin},
    fetch: async (url) => {
      checks.fetches.push(url);
      if (url !== base.url) return {status: config.missStatus ?? 404,
        arrayBuffer: async () => new ArrayBuffer(0)};
      return {status: config.status ?? 200, headers: {get: () => 'image/png'},
        blob: async () => ({size: config.length ?? 333})};
    },
    createImageBitmap: async () => ({width: 64, height: 48, close: () => {checks.closed = true;}}),
    document: {createElement: () => ({getContext: () => ({drawImage: () => {},
      getImageData: (x, y) => ({data: (config.colors ?? good)[2 * (y > 20) + (x > 20)]})})})}
  };
  vm.runInNewContext(script, sandbox);
  return { check: sandbox.window.checkFirstFrame, checks };
}
(async () => {
  const success = consumer();
  await success.check(base);
  assert.equal(success.checks.fetches.length, 2);
  assert.equal(success.checks.closed, true);
  const extra = consumer();
  await assert.rejects(extra.check({...base, extra: true}), /wrong ready-event keys/);
  assert.equal(extra.checks.fetches.length, 0);
  await assert.rejects(consumer().check({...base, url: 'https://example.invalid/frame'}), /wrong result URL/);
  await assert.rejects(consumer({status: 404}).check(base), /not immediately available/);
  await assert.rejects(consumer({length: 222}).check(base), /wrong HTTP byte count/);
  const wrongFrame = consumer({colors: good.map(() => [15, 17, 17, 255])});
  await assert.rejects(wrongFrame.check(base), /frame pixel mismatch/);
  assert.equal(wrongFrame.checks.closed, true);
  await assert.rejects(consumer({missStatus: 200}).check(base), /empty 404/);
  console.log('first-frame consumer: success and six planted failures passed');
})().catch((error) => { console.error(error); process.exitCode = 1; });
