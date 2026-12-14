# Replacing the FFmpeg libraries

QASSIMZ ships FFmpeg as five separate DLLs in the `worker-codecs` folder next to
`qassimz-ipc-worker.exe`. They are ordinary files, not embedded in the program,
so you can replace them with your own build of the same version. FFmpeg is used
under the LGPL 2.1, and this is the mechanism that licence requires: the app has
to keep working with a modified version of the library if you install one.

## What the app does with those files

Every time the worker starts, it checks the five DLLs against a list of SHA-256
hashes built into it:

- **The files match.** They load. This is the normal case.
- **A file does not match, and you have not accepted a replacement.** Nothing
  loads, and the app tells you which file differs and what to do about it.
- **A file does not match, and you have accepted a replacement.** The app checks
  that the replacement is interface-compatible (same major and minor version,
  reports an LGPL build, exports what the app calls) and then loads it.

## How to install a replacement

1. Build or obtain the **same FFmpeg release this app was built with**, as
   shared libraries for Windows x64, configured for LGPL only (`--disable-gpl
   --disable-nonfree`). If you are not sure which release that is, install a
   replacement and the refusal message names the major and minor versions it
   expects. Replace the five DLLs already in `worker-codecs` (they are the
   `avutil`, `avcodec`, `avformat`, `swscale` and `swresample` libraries) and
   any DLL they depend on that is also in that folder.
2. Quit QASSIMZ.
3. Copy your DLLs over the ones in `worker-codecs`. Keep the file names: the app
   loads them by name.
4. Create a plain-text file named `REPLACEMENT.txt` in the same `worker-codecs`
   folder. The app does not parse it, but it is the record that you replaced the
   libraries deliberately, and it is what support will ask for. Write down what
   you installed:

   ```
   Replaced by: your name or organisation
   Build: FFmpeg <release>, LGPL, shared, built from https://... on <date>
   Reason: why you replaced it
   ```

5. Start QASSIMZ. The app records the replacement, with the hashes of what you
   installed, in `%TEMP%\qassimz-worker-stderr.log`.

To go back to the shipped libraries, delete `REPLACEMENT.txt` and restore the
original DLLs (reinstalling does both).

## If a replacement is refused

The app refuses a replacement rather than loading something it cannot trust, and
it tells you which of these happened:

- **"is not the codec file this build pins"**: the file differs and there is no
  `REPLACEMENT.txt`. Add one as above if the replacement was deliberate.
- **"is not interface-compatible"**: the DLL loaded but does not match the
  version this build was made with, reports a GPL build, or lacks a function the
  app calls. The message names the check that failed. Rebuild against the same
  FFmpeg version and the LGPL configuration.
- **"could not be loaded"**: Windows refused to load the file, usually because
  it is a different architecture (32-bit, or ARM64) or is not a valid DLL.

The full message, including the expected and actual SHA-256, is in
`%TEMP%\qassimz-worker-stderr.log`.

## What this does not protect against

The hashes protect the shipped libraries from accidental or unwanted
substitution. They do not authenticate a replacement: if you accept one, the app
loads what you installed. Anyone who can write to the `worker-codecs` folder can
also write `REPLACEMENT.txt`, which is why the folder belongs inside the
installation directory and not somewhere shared.
