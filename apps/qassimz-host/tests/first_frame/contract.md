# E1 first-frame acceptance

## Test input

`first-frame-colors.mp4` is an authored 64x48, two-frame H.264/MP4 test clip, not an externally licensed movie. It uses 4:2:0 limited-range BT.709 and no audio. SHA-256: `c13b6c2421017911a1eb45687f088ec5c6d8aac4aeb16125f94b20ea799f3730`.

The first frame is four color quadrants. At centers (12,12), (52,12), (12,36), (52,36), the separately decoded RGB reference is `(220,31,47)`, `(29,188,61)`, `(36,66,218)`, `(206,186,40)`. Use a small per-channel tolerance (start at 4; measure against the pinned Windows build before selecting the bound), never a compressed-PNG hash. The second frame is uniformly dark and guards against returning a later frame. Verify alpha is 255 after retrieving the result. There is also an independent, human-checkable quadrant color oracle.

## Path

1. Start the installed standard-user host from a staged package. Select the clip using a native picker, not a renderer-supplied file path. Host holds a read-only file capability, with lifetime scoped to one request and bound to the current worker launch. The worker must not reopen a renderer-defined path. No network inputs or dependent sidecars in this slice.
2. Enqueue work without blocking the host UI for decode. The selected source closes on completion, cancellation, or disconnect. Do not allow a stale callback after restart, shutdown, or page replacement to publish into a newer session.
3. Decode frame 0 on the worker via dynamically loaded FFmpeg. Return bounded output to the host over a separate bulk mechanism, not pixels carried in the JSON control bridge. Prefer an encoded PNG for this slice. Register complete bytes and MIME before posting the event on the UI thread.
4. Test consumer receives exactly `transfer_id`, `url`, `mime`, `byte_size`, `width`, `height`, and `frame_number`; same-origin HTTPS URL, lowercase 32-hex transfer ID, `image/png`, 64x48, frame number 0. Fetch on receipt and check HTTP 200, MIME, byte count, and independent quadrant values. Fetch an unknown or expired ID and check an empty 404. Test a refused input and a canceled request with no ready event. The event itself is never an inbound request type.

Portable unit checks can validate input ownership and result handling; only a real WebView2 callback in the staged Windows package proves the end-to-end resource request. Do not report the portable checks as proof of that path. This is not a general import or sandbox claim, playback or timeline UI. Third-party native plugins are excluded; AppContainer IPC compatibility comes after this slice, before releasing untrusted media handling.

## Implementation checkpoints

- The frozen local route is separate from the renderer control bridge. The
  route can be exercised without file selection, and the fixture consumer can
  be exercised against fake responses to prove its assertions are meaningful.
- The supervisor pump must grant input and output capabilities to the same
  authenticated worker launch used by the decode request. Never derive a
  process handle from a published PID in the app. Keep raw process handles in
  `child_process`. Publish only a finished, validated result; a renderer reload
  invalidates the pending publication without freeing any in-flight data.
- First-use FFmpeg loading must reuse the installed-directory loader; do not
  link its regular import libraries into the worker. Decode a local file from
  the granted input only (custom AVIO, forced MP4 demuxer, no external
  protocols or child inputs), and apply bounded output and decode work.
- The latest CI staging already proves package layout. Extend that proof tree
  to run a real host-and-worker first-frame smoke before cleanup. The uploaded
  host bundle continues to omit the codec DLLs.
