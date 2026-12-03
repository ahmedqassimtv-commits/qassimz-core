# Changelog

## Unreleased

### Changed

- **HOST-01 (qcore-host bridge):** error responses to the web now
  carry one fixed generic message per error code. Internal detail
  (parser text, handler messages, echoed type/field names) is
  written to the local log only and never sent to the page.
- **HOST-02 (qcore-host webview):** iframe navigations are now
  hooked (FrameNavigationStarting) to the same navigation policy
  as top-level navigations; frames get no extra allowance.
- **HOST-03 (qcore-host webview):** an empty `user_data_folder`
  now fails `create()` with `kInvalidArgument` instead of falling
  back to the shared default Edge profile with a warning.
- **HOST-04 (qcore-host bridge):** the `handle_incoming(origin,
  raw)` overload without a `security_policy` now denies all
  origins instead of silently applying the default policy.
- **HOST-10 (qcore-host recovery):** the `recovery` constructor
  no longer throws on invalid options (it falls back to the
  defaults); `recovery::create()` is the checked path returning
  `kInvalidArgument`.

- **APP-01 (qassimz-ipc-worker):** the `demo.echo`, `demo.delay`
  and `demo.shutdown` request handlers are now testing-only. They
  register exclusively in `QASSIMZ_TESTING` builds; a production
  worker registers none of them and answers `unknown_type`, so
  there is no shutdown-by-request path in production.
- **APP-04 (qassimz-host):** crash dumps no longer fall back to a
  `crashes` folder beside the executable when `%LOCALAPPDATA%` is
  unavailable. A missing `LOCALAPPDATA` or an over-long dump path
  is now an explicit startup failure with a clear message, and the
  executable directory is never written to.
- **APP-05 (qassimz-host):** the host now holds the
  single-instance lock (`%LOCALAPPDATA%\QASSIMZ.Host\instance.lock`)
  for its lifetime; a second instance exits with an explicit
  "already running" message.
- **APP-02/APP-03 (qassimz-ipc-worker):** the session token is
  removed from the worker's environment after startup and startup
  copies are zeroized; the shutdown drain is bounded (2 s) and
  pump failures during drain exit with code 2 instead of being
  ignored.
