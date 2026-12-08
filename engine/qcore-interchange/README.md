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
| Premiere Pro `.prproj` | Yes | No | Gzip + CRC-32 + ISIZE verification before XML parse; 64 MiB cap; refuses `Version > 3`; flat `ObjectID`/`ObjectUID` graph resolution; unknown classes and opaque base64 blobs reported in `import_report::dropped`. |

## Honest Scope

The `.prproj` reader is strictly read-only and makes no Premiere Pro parity
claim. Anything the reader does not understand is explicitly listed in
`timeline_project::report.dropped`.
