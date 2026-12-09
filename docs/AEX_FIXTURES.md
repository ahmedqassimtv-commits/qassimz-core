# The `.aex` fixtures, and what three real modules showed

**Status: record and convention, not a decision.** It records the local fixture rule that ORDER 66 section 8 makes a hard boundary, and the facts the three supplied modules showed when their own structures were read. Where this page and a header disagree, the header wins.

## 1. The rule

An Adobe plugin binary never enters this repository, in any form: not in the tree, not in `tests/`, not in a patch, not in a commit, not in a CI cache, not in an artifact, not attached to a pull request. `.gitignore` carries `fixtures-local/` and `*.aex` for that reason, and the ignore lines are a second line of defence, not the rule itself.

The fixtures live on the owner's machine in a gitignored directory:

```
fixtures-local/aex/*.aex        # default, override with -DQASSIMZ_AEX_FIXTURES_DIR=<dir>
```

`qcore-plugin-aex-local-tests` is the only target that reads them. It is built only with `-DQASSIMZ_AEX_LOCAL_FIXTURES=ON`, no CI preset sets that option, and CMake registers the tests only when the directory actually holds a `.aex` file (otherwise the configure log says so). There is no `GTEST_SKIP` anywhere in the tree for this: a fixture test that cannot run is not registered, and its source is still compiled in every preset so it cannot rot.

## 2. What the adapter reads

`qcore::plugin::aex::describe_file` reads the file as bytes and parses only:

| Structure | What it gives |
|---|---|
| PE headers, section table | machine, PE32/PE32+, DLL flag, RVA-to-offset mapping |
| Export directory | every exported name, its ordinal and its RVA |
| Resource directory | every resource type, name, language and size, including a `PiPL` when one is present |
| `RT_VERSION` (type 16) | `CompanyName`, `FileVersion`, `ProductVersion`, `InternalName`, `OriginalFilename`, `Build Number` and the rest of the string table |
| Localization table | `$$$/…=…` strings, including `$$$/AE/Effect/Name/<x>` and `$$$/MediaCore/FiltersAndEffects/Category/<x>` |

It loads nothing, calls no entry point and executes no Adobe code. Nothing in it is discovered by disassembly (ORDER 66 section 8.2).

What it does **not** produce is a parameter declaration. A modern effect's parameter list (count, types, flags, defaults) is produced by `PluginDataEntryFunction` at run time, inside a host, and none of the three fixtures stores it in a resource. `module_description::parameter_labels` carries the localization table's label-shaped entries and is explicitly not a declaration; `module_description::parameters` stays empty for all three, with the reason in `parameters_note`.

## 3. The three fixtures

All three report `CompanyName = Adobe`, `ProductName = Adobe DVA 2025`, `ProductVersion = 25.6.6`, `FileVersion = 25.6.6.4`, `Build Number = 4`, from their own `RT_VERSION` resource. That is a later build than the 25.1.0.73 install the dossier surveyed.

| Local name | Size | SHA-256 | Exports (ordinal) | Family |
|---|---|---|---|---|
| `AddGrain.aex` | 679,944 | `4194edec9012097cb875ecd292a2c6a858356c3882d40123fe5954dfb2d1264e` | `FilterMain` (1), `PluginDataEntryFunction` (2) | Premiere video filter |
| `3DGlasses.aex` | 80,392 | `8938be660dab907bf48fa2025010d08d733390bec15a6175f974e7dbd54effaf` | `EffectMainExtra` (1), `EffectMainExtra2` (2), `PluginDataEntryFunction` (3) | AE effect |
| `3D Camera Tracker.aex` | 15,085,576 | `dd42354e10955264cab80d068c3afbc393c4ae303792c934ef6b177ff9e6a837` | five `RQSession` C++ symbols (1–5), `EffectMainExtra` (6), `PluginDataEntryFunction` (7) | AE effect |

Effect names and categories, from each module's own localization table: Add Grain / Noise & Grain, 3D Glasses / Perspective, 3D Camera Tracker / Perspective.

### What none of them has

- **No `PiPL` resource.** The four-character signature appears zero times in each file, and the resource directory holds exactly two types: 16 (`RT_VERSION`) and 24 (`RT_MANIFEST`). A reader that looks for PiPL first finds nothing on any of the three.
- **No `EffectMain`.** Not one of the three exports it. `EffectMainExtra` (two of three) and `EffectMainExtra2` (one of three) are what is actually there, alongside `FilterMain` on the Premiere-shaped one.
- **No parameter declaration in the file**, as section 2 says.

### Where a string scan misleads

A plain byte scan of the tracker reports `EffectMain` twice and `EffectMainExtra` once. Both are substrings of `EffectMainExtra` and of mangled C++ type names; the export table is the only authority on what a module exports. The same scan over `3DGlasses.aex` reports four `EffectMain` hits for the same reason.

## 4. Running the fixture tests

```sh
cmake --preset <preset> -DQASSIMZ_AEX_LOCAL_FIXTURES=ON \
      -DQASSIMZ_AEX_FIXTURES_DIR=/absolute/path/to/fixtures-local/aex
cmake --build --preset <preset> --target qcore-plugin-aex-local-tests
./out/build/<preset>/engine/qcore-plugin/qcore-plugin-aex-local-tests
```

The test prints the full description of every fixture it finds and fails if a fixture cannot be described, if it exports nothing, if it carries no metadata entry, or if its `CompanyName` is not `Adobe`. A pull request that touches the reader carries that output with the fixture hashes above.
