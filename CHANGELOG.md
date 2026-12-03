# Changelog

## Unreleased

### Changed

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
