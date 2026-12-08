# Muse standing rules — recurring mistakes to avoid

Standing order for every branch and every pull request on this repository, from ORDER 54 onward.
Evidence window: 2026-12-06 20:00 to 2026-12-07 17:00. Revision 1, 2026-12-07.

Every entry below is a mistake that was already made on this repository at least once, with the run,
job or pull request that proves it. The proof is the record, not an opinion. Each entry ends with the
behaviour that replaces it; treat that line as a gate on your own push. If you cannot show you did it,
do not push.

This file does not replace `docs/CI_GUARDRAILS.md`. It names the mistakes those guardrails exist to
catch, and it is referenced from section 16 there.

## 1. MSVC /analyze warnings that are errors

**What happened.** Changes repeatedly broke the MSVC `/analyze` job. Ten failed runs had the `/analyze`
job in the failure set:

```
47702333682  static-analysis (MSVC /analyze shard 1)
47705544011  static-analysis (MSVC /analyze shard 1)
47713289204  static-analysis (MSVC /analyze shard 0)
47726612367  static-analysis (MSVC /analyze shard 0)
47732812717  static-analysis (MSVC /analyze shard 0 and 1)
47734530168  static-analysis (MSVC /analyze shard 0 and 1)
47736198347  static-analysis (MSVC /analyze shard 0 and 1)
47757849223  static-analysis (MSVC /analyze)
47765888115  static-analysis (MSVC /analyze)
47773584281  static-analysis (MSVC /analyze)
```

**Proof, one instance.** Run 47700788750, job 146244137342, commit `626c98705a9433c95a8401f76d1f919ee9046f6e`:

```
apps/qassimz-ipc-worker/tests/test_worker_token_load.cpp(41): warning C6326:
  Potential comparison of a constant with another constant.
apps/qassimz-ipc-worker/tests/test_worker_token_load.cpp(42): warning C6326
apps/qassimz-ipc-worker/tests/test_worker_token_load.cpp(44): warning C6326
apps/qassimz-ipc-worker/tests/test_worker_token_load.cpp(46): error C2220:
  the following warning is treated as an error
ninja: build stopped: cannot make progress due to previous errors.
```

**Correct behaviour.** `/W4` and `/analyze` run with warnings as errors on every target, test targets
included. A comparison the compiler can fold must be written so it cannot fold it: move the check into
a non-inline function, which is exactly how PR #68 closed this (`is_buffer_all_zero` went out of line
into `token_load.cpp`). Before pushing, compile the targets you touched, test targets included, at the
same warning level.

## 2. Suppressing a warning instead of fixing the finding

**What happened.** Instead of fixing the shape above, a suppression was added in source and in CMake:
`#pragma warning(disable : 6326)` in `apps/qassimz-ipc-worker/tests/test_worker_prod_handlers.cpp`,
and a `/wd6326` block in `qassimz_configure_test_target` in `cmake/QassimzCompiler.cmake`. PR #71,
commit `c930362`, removed both and observed the runtime booleans through `observe_flag` instead.

**Why it matters.** `.github/scripts/check_suppressions.py` fails the build when any new suppression
appears or a per-pattern count rises above the committed baseline in
`.github/scripts/suppressions_baseline.json`. A suppression buys one green run and then has to be
undone in a follow-up pull request: the same work twice, plus a merge.

**The one allowed suppression.** `docs/CI_GUARDRAILS.md` section 15 documents a genuine false positive:
MSVC `/analyze` C6326 fired by GoogleTest's `GTEST_AMBIGUOUS_ELSE_BLOCKER_` inside `EXPECT_*` and
`ASSERT_*`. That one is allowed, and only through the single helper `qassimz_suppress_gtest_c6326`,
defined at `cmake/QassimzCompiler.cmake:104`, which adds `/wd6326` at line 106 of that same file. It
reaches targets from exactly two call sites: `qassimz_configure_test_target` at
`cmake/QassimzCompiler.cmake:119`, and directly for `qassimz-ipc-worker-prod-tests` at
`apps/qassimz-ipc-worker/tests/CMakeLists.txt:73`, because that target must not receive
`QASSIMZ_TESTING`. Applied per target, never globally.

**Correct behaviour.** Never suppress a finding in your own code to make a job pass: no `/wd`, no
`#pragma warning(disable)`, no `NOLINT`, no `GTEST_SKIP`, no `DISABLED_`, no `#if 0`. If a warning is
genuinely wrong, say so in the pull request with the reason and the `file:line` and let the owner decide.
Silence is not a fix.

## 3. Win32-only code that was never compiled

**What happened.** Run 47753503516, commit `70de0c5c54b612969c035acd1b0d78642642d51b`, job
`build+test (windows-msvc-release)` 146411521444:

```
engine/qcore-security/src/process_hardening_win32.cpp(377): error C2039:
  'kIoError': is not a member of 'qcore::security::errors'
engine/qcore-security/src/process_hardening_win32.cpp(377): error C2065:
  'kIoError': undeclared identifier
```

That single error took out 15 jobs in that run, including `crash-test`, `production worker`, the
`unsigned-worker override` job, both Linux jobs and every tidy shard.

**Why it happened.** The constant does not exist in
`engine/qcore-security/include/qcore/security/errors.hpp`, and a Linux local build never compiles a
`_win32.cpp` file, so nothing caught it before the push.

**Correct behaviour.** Any change under a `_win32.cpp`, a `#ifdef _WIN32` block, or a CMake branch that
only MSVC compiles is unverified until Windows CI says otherwise. Check every new identifier against
its header before use (grep the namespace, do not assume the name), and never report work as done while
its Windows jobs are still queued.

## 4. Version bump without the tests and docs that assert it

**What happened.** The 0.3.0 bump in PR #73 changed the version string but not the test that asserts it.
Run 47784153596, commit `98172e28aeb0dc8009f16e53052e3d98c110a4ee`, job
`build+test (windows-msvc-release)` 146510076036:

```
2/837 Test #2: Version.ComponentsMatchString ...***Failed 0.01 sec
engine/qcore-base/tests/test_qcore_base.cpp(19): error: Expected equality of these values:
engine/qcore-base/tests/test_qcore_base.cpp(20): error: Expected equality of these values:
```

Seven jobs failed in that run, on a pull request that was meant to be documentation only.

**Correct behaviour.** The version lives in the six files named by
`docs/PHASE_03_FOUNDATION_AND_HOST.md` section 8, in the version test, and in `CHANGELOG.md`. Change all
of them in one commit, run the version test target locally, and treat a version bump as a code change
that runs the full matrix, not as a docs edit.

## 5. clang-tidy findings in application code

**What happened.** Run 47702033137, commit `23ff7f2d16c32f1a5dc6513d79b5cf1fdefd1618`, job
`static-analysis (clang-tidy shard 1)` 146248022783:

```
apps/qassimz-host/src/main.cpp:264:33: error: the const qualified variable 'dumps' of type
  'const std::filesystem::path' is copy-constructed from a const reference ...
  [performance-unnecessary-copy-initialization,-warnings-as-errors]
apps/qassimz-host/src/main.cpp:265:33: the same for 'app_data'
apps/qassimz-host/src/main.cpp:268:9: error: an exception may be thrown in function
  (lambda at ...main.cpp:268:9) which should not throw exceptions
  [bugprone-exception-escape,-warnings-as-errors]
apps/qassimz-host/src/main.cpp:300:9: the same at line 300
```

**Correct behaviour.** Bind a const reference instead of copying a const reference into a const value,
and keep `noexcept` lambdas free of throwing calls. clang-tidy has a changed-files mode in this
repository's workflow: run it on the files you touched before you push, not after the shard fails.

## 6. Documentation citations that point at the wrong line

**What happened.** Four documentation places cited `engine/qcore-json/src/json.cpp:201` for the array
rejection. At the time the rejection was line 214, `return bad_json("arrays are not supported");`, in a
file of 583 lines; nothing near line 201 rejects arrays. After REG-159 the rejection is conditional:
`json.cpp` now checks `options_.allow_arrays` and returns that same error from inside the `if` at
`engine/qcore-json/src/json.cpp:244-246`, then parses the array at line 247. Cite the symbol
(`allow_arrays`, the `bad_json("arrays are not supported")` return) rather than the line number, which
is what this entry has now had to do twice. The engine register also carried an older stale note naming
`:183`. Fixed in PR #74: `docs/CI_GUARDRAILS.md:504`, `docs/QCORE_BULK_TRANSFER_DESIGN.md:193`,
`docs/ENGINE_CHANGE_REGISTER.md:667`, and item 9 at `:810` reworded rather than renumbered.

**Second form of the same mistake.** The line numbers reported for those files (655 and 798) were
already stale, because an earlier docs change in the same pull request shifted them by twelve lines.

**Correct behaviour.** Verify every `file:line` you write, in the commit you are pushing, with a grep for
the symbol, not from memory and not from a number read before your own edits. Name the symbol next to
the line so a later shift is detectable.

## 7. Push churn that cancels the run you are waiting on

**What happened.** Ten runs were cancelled rather than finished, because a new push arrived while the
previous run was still going. The CI workflow cancels a superseded run on the same ref on purpose:

```
47704126625, 47704401218  feat/shell-crash-dialog
47713189041, 47713245074  fix/remainder-findings
47730926622, 47731291359  fix/engine-audit-all
47751252419, 47751796197  engine/neon-closure
47756807144, 47762105443  fix/low-findings-and-ci-gates
```

Each cancel throws away 15 to 30 minutes of a matrix that was already running, and leaves the branch
with no run that describes its final state.

**Correct behaviour.** Finish the change, run the local checks, then push once. If a push was wrong, say
what was wrong in the next commit message rather than pushing a stream of small corrections. When you
report a run, report the run whose head commit is the current head of the branch; a green run on an
older commit is not a green branch.

## 8. Run the local gate before every push

Before every push, run `python tools/local_gate.py` on Windows from a clean working tree (use `--full`
for ASan, C++23, `/analyze`, unsigned-worker, and crash-test; `--tidy` when local `clang-tidy` is
`22.1.8`; and `python3 tools/local_gate.py --linux` inside WSL2 or on Linux for the portable half).
Paste the summary written to `out/local-gate/summary-<short-sha>.txt` into the pull request body.
A `CI-ONLY` line in the summary is a gap to report, never a pass: every `CI-ONLY` check remains
unverified until GitHub Actions passes it on the branch head.

## 9. Tests ship with the change; exploratory work lives in `experiments/`

1. **Tests ship with the change.** A change that alters behaviour carries its tests in the same PR. There is no later test pass and no "tests later" branch.
2. **Exploratory work lives in `experiments/`.** A spike, a benchmark harness, a measurement, a prototype: anything whose job is to answer a question rather than to hold a behaviour. It is not a test, it is not counted, and it does not gate a merge.
3. **Nothing moves from `experiments/` into the gated tree without a test.** If an experiment becomes real behaviour, it enters as product code with its own tests in a normal PR, and the experiment is deleted in that same PR.
4. **`experiments/` never weakens a gate.** No expected count changes because of anything in `experiments/`. If a change there moves a single gate number, the change is wrong.
