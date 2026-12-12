# .prproj fixtures

Both files here are gzip-compressed `<PremiereData Version="3">` documents.
Neither is produced by our own writer: a fixture we wrote ourselves would only
prove that the reader accepts the writer's output.

| File | Origin | SHA-256 (file) | SHA-256 (decompressed XML) |
| --- | --- | --- | --- |
| `test.prproj` | CC0 sample project already in this tree (source of the counts in `test_interchange_prproj.cpp`) | see git history | — |
| `prproj_two_sequences.prproj` | Real project saved by Adobe Premiere Pro, sanitised as described below | `43814a3ed7b244d6a926fa255fca0b24de436acc77b0385d903007aa188284cd` | `be405925b35db415be462bfdac3995f3a4998509066e04b9749fa0d512bda029` |

## prproj_two_sequences.prproj

A project with two timelines, five video and five audio tracks, 64 clips on
tracks, 31 effect components on those clips, 28 media items (27 distinct
paths), 43 base64 payloads and 1,223 objects. The counts are asserted by
`tests/test_interchange_prproj.cpp` and `tests/test_interchange_prproj_model.cpp`.

It is a derivative of a project the user authored. The original file is **not**
in this repository: it carries the user's own paths and project names. This
copy was produced by replacing those strings and nothing else, then verified to
be structurally identical to the original:

- every element tag and every element count is unchanged (13,339 elements,
  451 distinct tags);
- every object id, object GUID and ClassID is unchanged, in the same order
  (1,223 objects);
- every one of the 43 base64 payloads decodes to the same bytes;
- the reader's output is unchanged apart from the replaced text: 28 media,
  2 sequences, 5 + 5 tracks, 64 clips, 31 effects, 245 properties, 77 report
  findings.

Replacements (original value -> value in this file):

| Original | Replacement |
| --- | --- |
| `C:\Users\adred` | `C:\Users\editor` |
| `F:\ثاني بروجكت` | `F:\مشروع_مثال` |
| `حلقة جديدة` | `حلقة تجريبية` |
| `A001_11012305_C012` | `CAM_A_0001` |
| `A001_11012329_C014` | `CAM_A_0002` |
| `A001_11012339_C015` | `CAM_A_0003` |
| `Untitled-esv2-42p-bg-10p-music-10p.mp3` | `sample-music.mp3` |
| `Untitled Linked Comp 01/Untitled Project.aep` | `Linked Comp 01/sample-project.aep` |
| `Untitled Project.aep` | `sample-project.aep` |
| `2026-11-07`, `2026-11-12` | `2026-01-01`, `2026-01-02` |
| `Timeline 1 (Resolve)` | `Sequence 02` |
| the first sequence's name | `Sequence 01` |

Arabic is kept on purpose: 24 of the 27 distinct media paths contain an
Arabic directory name, so the UTF-8 path case is exercised by the fixture
rather than by a hand-written string.

The file was re-gzipped with Python's `gzip` (level 9, `mtime=0`) after
editing, so its container bytes are not the ones Premiere wrote. Every test
that compares bytes compares the **decompressed XML**, not the gzip wrapper.

If you add another binary fixture here, list its extension as `binary` in the
repository `.gitattributes`, as the image fixtures do.
