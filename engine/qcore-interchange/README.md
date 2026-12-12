# qcore-interchange

Portable C++20 timeline interchange and project-file reader/writer module for
Qassimz Core.

## Timebase

All timeline positions, durations, and in/out points use an exact integer tick
timebase (`kTicksPerSecond = 254,016,000,000` ticks/second). No floating-point
time values are stored in the timeline model.

## Supported Formats

| Format | Read | Write | Notes |
| --- | :---: | :---: | --- |
| XMEML (FCP7 XML v4 & v5) | Yes | Yes | Sequences, tracks, clips, transitions, markers; unsupported elements (e.g. Time Remap, nested sequences) reported in `import_report::dropped`. |
| OpenTimelineIO (`.otio` JSON) | Yes | Yes | Timeline, Stack, Track, Clip, Gap, Transition, Marker, ExternalReference, RationalTime. |
| FCPXML (1.9 – 1.11) | Yes | No | Resources, library/event/project/sequence/spine, asset-clip, gap, marker. |
| EDL CMX 3600 | Yes | Yes | Title, reel, V/A channel, cuts, dissolves/wipes, SMPTE timecodes, `* FROM CLIP NAME:`; `M2` speed lines reported in `import_report::dropped`. |
| `.fcproj` (`format: "filmcraft.project"`) | Yes | No | Read-only foreign project reader; refuses `schema_version > 1`. |
| `.qdproj` (`format: "qassimz.qdproj"`) | Yes | Yes | Native pretty-printed UTF-8 JSON project format carrying exact integer ticks, bins, media, LUTs, clip effects, and `qcore-color` presets; refuses `schema_version > 1`. |
| Premiere Pro `.prproj` | Yes | Yes | Gzip + CRC-32 + ISIZE verification before XML parse; 64 MiB cap; any `Version` from 1 upward is parsed (a newer file is recorded, not refused); flat `ObjectID`/`ObjectUID` graph resolution; Lumetri Color mapping to `qcore-color` presets; byte-preserving round trip - a save with no edits returns the identical file, an edited save splices only the values it owns; fresh `.prproj` export. |

## Honest Scope

The `.prproj` reader/writer preserves the whole document during round-trip
editing: the writer never re-serialises, it splices replacement text into the
source it read, so unknown Premiere classes, opaque base64 blobs, UI state,
keyframe lists and off-timeline clips come back byte for byte. A save with no
edits returns the original file, gzip container included. It maps standard
Lumetri Color parameters into `qcore-color` presets and makes no full Premiere
Pro parity claim. What the model does not keep is listed in
`import_report::dropped` with its tag and location, including the keyframe
lists and off-timeline clips it does not type.
