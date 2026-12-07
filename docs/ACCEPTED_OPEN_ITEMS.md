# Accepted open items

Items the project knowingly closes without. Each one is real, tracked,
and cannot be closed by hosted CI. Accepting them does not mean they are
proven. Recheck this file when the owner runs the manual checks or
starts the updater phase.

| Item | What it is | Why hosted CI cannot close it |
|---|---|---|
| GAP-02 | The real Microsoft Defender on-access lock on `MoveFileExW`, as seen by `atomic_file`'s replace retry (10 attempts, 25 ms doubling to 200 ms). Retry logic is unit-tested against `io_backend_fake`, and the wall-clock retry test uses a handle without `FILE_SHARE_DELETE`, which has the same shape but is not Defender. | A hosted runner cannot make Defender hold a file on demand, and its Defender timing and exclusions differ from a real machine. |
| Phase 03 §9 manual host run | Run the Release `qassimz-host.exe` with `WebView2Loader.dll` and `ui/` on the owner's Windows 11 PC: window opens at 1280x800, PerMonitorV2 DPI, save and restore of window state across restarts, fullscreen toggle, fallback page after three renderer kills, dark title bar. | It needs a real desktop session, a real display and DPI settings, and a person watching. |
| Issue #33 | Wire `verify_revocation_payload` into the runtime update flow. | There is no update flow yet; nothing can deliver a revocation payload at runtime. |
| Issue #34 | Runtime key rejection without a new build. | Same: depends on the update flow that delivers the revocation payload. |
| Issue #35 | Enforce the 30-day offline revocation-check cap at runtime. | Same: depends on the update flow, which is the thing that records successful revocation checks. |

## GAP-02: what proves it on the owner's PC

Run steps 1 and 2 of the manual smoke in `docs/DEFENDER_SMOKE_PLAN.md`
on a real Windows machine, as a standard (non-admin) user, with Defender
real-time protection on and no exclusions for the app folder:

1. 20 settings saves in a row. All must succeed with no sharing-violation
   error surfaced.
2. The same, with a large file copy running in the background.

Record in the tracking issue: date, Windows build, Defender engine
version, and pass or fail per step. GAP-02 closes only when both steps
pass and that record exists. The second-user DPAPI check from the same
plan (step 4) already passed on 2026-12-05 and is not part of GAP-02.

Tracking note: Issue #26 is closed (it was closed after the DPAPI check),
but GAP-02 is still open. Open a new issue for GAP-02 and link it here
when the owner schedules the run.

## Deferred to the updater phase

Issues #33, #34 and #35 stay open and unimplemented. Authenticode
revocation checking in Phase 06 is the existing Phase 05 D2 policy, not
#33. Production keys are pinned and revoked keys are rejected at build
time with `kSecurityKeyRevoked`; what is missing is runtime delivery.
