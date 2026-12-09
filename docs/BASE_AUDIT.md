# BASE-01 audit — four units and the production NOLINT inventory

Date: 2026-12-03 (defect sweep, Commit 3). Scope: complete the read
of the four units the defect sweep flagged as partially reviewed
(`diagnostics.cpp`, `config.hpp`, `bridge.hpp`, `window.cpp`) and
verify every production `NOLINT` in the tree. Documentation only —
no code change came out of this audit beyond the Commit 3 fixes
themselves (DIAG-01/02/03, BASE-02/03, LOG-01, JSON-01).

## Production NOLINT inventory (10, all verified justified)

| # | Location | Check | Verdict |
|---|----------|-------|---------|
| 1 | `engine/qcore-base/include/qcore/config.hpp:31` | `bugprone-exception-escape` | Justified false positive. The implicit move constructor is implicitly `noexcept`; the analyzer's throwing path goes through `unordered_map` rehash with unequal allocators, which cannot occur with `std::allocator`. Declaring a user move constructor would change the type's special-member surface for no behavioural gain. |
| 2 | `engine/qcore-host/include/qcore/host/bridge.hpp:146` | `bugprone-exception-escape` | Justified false positive. The implicit destructor destroys a `std::map` of `std::string`/`std::function` and a raw non-owning pointer; the chain cannot throw with `std::allocator` (libstdc++ marks it `noexcept`; MSVC STL's unmarked destructor still cannot throw here). |
| 3 | `engine/qcore-host/src/window.cpp:315` | `performance-no-int-to-ptr`, `bugprone-int-to-pointer-cast` | Justified ABI requirement. `LPARAM`/`LONG_PTR` are integer-typed by the Win32 ABI; the cast is funnelled through one helper (`lparam_to_ptr<T>`) and the target types are fixed by the message contract (`WM_NCCREATE`, `GWLP_USERDATA`, `WM_GETMINMAXINFO`, `WM_DPICHANGED`). Correctly scoped to a single line. |
| 4 | `engine/qcore-diagnostics/src/diagnostics.cpp` (`test::deliberate_null_crash`) | `clang-analyzer-core.NullDereference` | Justified by construction: the null-pointer write is the entire purpose of the crash-test helper, additionally bracketed by an MSVC `#pragma warning` push/pop. |
| 5 | `engine/qcore-base/include/qcore/result.hpp:48` | `bugprone-exception-escape` | Justified false positive (same MSVC STL case as #1). The implicitly defaulted copy assignment of `result<T,E>` is flagged through `unordered_map` internals on the MSVC STL; with `std::allocator` the path cannot throw, and `result` never throws across a `noexcept` boundary. A user-declared assignment operator would change the type's special-member surface for no behavioural gain. |
| 6 | `engine/qcore-storage/src/rollback_store.cpp:295` | `bugprone-exception-escape` | Justified false positive. `parsed_store_state` moves a `std::map` with `std::allocator`, whose move is nonthrowing by the standard; MSVC STL allocation internals trigger the diagnostic. |
| 7 | `engine/qcore-storage/src/rollback_store.cpp:270` | `clang-analyzer-unix.BlockInCriticalSection` | Justified accepted pattern (F-09, confirmed on a second analyzer run, clang-tidy 23.1.6: `read` at :270 inside the critical section entered at :646 via `reload_and_merge_locked`). The fd is a verified regular file (`S_ISREG` checked, size bounded by `kMaxRollbackStoreBytes`, opened `O_RDONLY|O_NOFOLLOW`): the read is bounded local-disk IO, not a peer-blocking read. `mutex_` must stay held across reload+merge or a concurrent write could interleave and lose an update. |
| 8 | `apps/qassimz-host/src/crash_notice.cpp:34` | `bugprone-easily-swappable-parameters` | Justified API requirement. The signature takes two `std::filesystem::path` roots (the dump directory and the app data root) followed by a language id, in an order fixed by the Shell crash-dialog order, and every call site names both roots. Bundling them into a struct would change the interface that order specifies, for no behavioural gain. |
| 9 | `engine/qcore-project/include/qcore/project/object.hpp:42` | `bugprone-exception-escape` | Justified false positive, the same case as #1 and #5. `object`'s implicit default constructor allocates through `std::string` and `std::map` and is treated as `noexcept` because the MSVC STL marks those constructors `noexcept`, so a `bad_alloc` there would terminate; the pinned 22.1.8 reports exactly the path it already reports at `result.hpp:48`. Added in REG-165, on the first CI run that ever analysed these headers. |
| 10 | `engine/qcore-project/include/qcore/project/property.hpp:142` | `bugprone-exception-escape` | Justified false positive, the same case one level down. `property_set`'s implicit default constructor allocates its `std::map`; the analysis reports both types, so suppressing only `property_set` would not have cleared `object`. REG-165 records why a declaration change was considered and rejected. |

No other production `NOLINT` exists in `engine/` or `apps/`
(test files excluded). Each suppression carries its justification
in the adjacent comment; none suppresses a whole file or check
family beyond the one line.

## Unit reads

- **`diagnostics.cpp` (836 lines)** — portable report writer +
  Win32 WER backend. The crash filter's allocation-free discipline
  (fixed buffers, install-time rendering, re-entrancy guard,
  catch-all returning `EXCEPTION_EXECUTE_HANDLER`) is sound. The
  defects found here were exactly DIAG-01 (no retention), DIAG-02
  (`.string()` in install errors), DIAG-03 (non-atomic installed
  flag + zeroed path buffers racing an in-flight filter) — all
  fixed in this commit. One residual, accepted: a crash inside the
  install window (filter registered, flag not yet published) falls
  through to default handling instead of writing a dump.
- **`config.hpp` (84 lines)** — small surface; the deliberate
  non-`noexcept` default constructor (defined in `config.cpp`) is
  correct and documented. BASE-03 (`.string()` in `load_file`
  errors) fixed in this commit via `qcore::path_to_utf8`.
- **`bridge.hpp` (220 lines)** — message/validation contract is
  consistent with the Phase 03 bridge protocol; the single NOLINT
  is item 2 above. No defect found.
- **`window.cpp` (1276 lines)** — Win32 boundary helpers are
  best-effort with logged failures; ABI casts funnelled as in item
  3. Geometry/state logic lives in the pure `detail/` headers.
  No defect found beyond what earlier phases already gated.

## Outcome

BASE-01 is closed as *verified*: the four units are read, the ten
production NOLINTs are justified and correctly scoped, and the
defects the read surfaced are the ones this commit fixes. The
"zero NOLINT" wording alignment is done (DOC-01, Commit 11):
the exact inventory lives in `docs/CI_GUARDRAILS.md` §10.
