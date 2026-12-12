# .github/scripts/stage_windows_app_artifact.ps1
#
# Stage a Windows app artifact and prove it can start on a clean machine.
# Written for FontDraft, parameterised in E0.9 so the host uses the same
# import-table walk instead of a second copy that drifts. The first artifact shipped only the exe, the WebView2 loader and
# ui/, so the owner got "libsodium.dll was not found" and then "sqlite3.dll
# was not found": the imports, not the file list, decide what travels.
#
# Rule: read the built exe's import table, subtract the Windows system DLLs
# below, and require every remaining name to be present in the staged folder.
# Missing one is a hard failure, never a warning.

[CmdletBinding()]
param(
  [Parameter(Mandatory)][string]$BuildDir,
  [Parameter(Mandatory)][string]$StageDir,
  # Which app to stage, relative to the build directory. Defaults keep the
  # original FontDraft call sites working unchanged.
  [string]$AppDir = 'apps/fontdraft',
  [string]$ExeName = 'fontdraft.exe'
)

$ErrorActionPreference = 'Stop'

$appDir = Join-Path $BuildDir $AppDir
$exe = Join-Path $appDir $ExeName
if (-not (Test-Path $exe)) { throw "missing $exe" }

if (Test-Path $StageDir) { Remove-Item -Recurse -Force $StageDir }
New-Item -ItemType Directory -Path $StageDir | Out-Null

Copy-Item $exe (Join-Path $StageDir $ExeName)
Copy-Item (Join-Path $appDir 'WebView2Loader.dll') (Join-Path $StageDir 'WebView2Loader.dll')
Copy-Item (Join-Path $appDir 'ui') (Join-Path $StageDir 'ui') -Recurse

# The host resolves these two pages by name: ui/index.html at startup (a
# missing one refuses to start) and ui/fallback.html when the first
# navigation fails (a missing one is a blank window with no error text, which
# is exactly the report this came from). Check them here so a page that did
# not ship fails the job instead of reaching a desktop.
foreach ($required in @('ui/index.html', 'ui/fallback.html')) {
  $candidate = Join-Path $StageDir $required
  if (-not (Test-Path $candidate -PathType Leaf)) {
    throw "the artifact is missing $required, which the host resolves by name"
  }
}

# Where a shipped DLL may come from: every vcpkg triplet's bin under the build
# directory (the triplet name is the overlay's, so it is discovered, not
# assumed), then the MSVC redistributable CRT folder for the app-local
# MSVC/VCRUNTIME deployment Microsoft permits.
$roots = @()
$installed = Join-Path $BuildDir 'vcpkg_installed'
if (Test-Path $installed) {
  $roots += Get-ChildItem $installed -Directory |
    ForEach-Object { Join-Path $_.FullName 'bin' } |
    Where-Object { Test-Path $_ }
}
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (Test-Path $vswhere) {
  $vs = & $vswhere -latest -products * -property installationPath
  if ($vs) {
    $redist = Join-Path $vs 'VC\Redist\MSVC'
    if (Test-Path $redist) {
      $roots += Get-ChildItem $redist -Directory |
        Sort-Object Name -Descending |
        ForEach-Object { Join-Path $_.FullName 'x64' } |
        Where-Object { Test-Path $_ } |
        ForEach-Object { Get-ChildItem $_ -Directory | ForEach-Object { $_.FullName } }
    }
  }
}
$roots += $appDir

# Windows system DLLs the exe may name without them travelling with it. The
# list is the owner's, not a list of the non-system DLLs we happen to know
# about: a dependency added later is then caught instead of forgotten.
# dbghelp.dll is here because the host writes minidumps through it. It is a
# System32 DLL: it travels with Windows, never with the app. A copy sitting
# beside the exe would be a DLL-hijack target, which is the exact class of
# mistake this script exists to catch.
$system = @(
  'advapi32.dll', 'bcrypt.dll', 'crypt32.dll', 'dbghelp.dll', 'dwmapi.dll',
  'gdi32.dll', 'kernel32.dll', 'ole32.dll', 'shell32.dll', 'user32.dll',
  'winhttp.dll', 'wintrust.dll'
)

$imports = (& dumpbin /dependents $exe) |
  Select-String -Pattern '^\s+([A-Za-z0-9_.\-]+\.dll)\s*$' |
  ForEach-Object { $_.Matches[0].Groups[1].Value.ToLowerInvariant() } |
  Sort-Object -Unique
if (-not $imports) { throw "dumpbin reported no imports for $exe" }

$missing = @()
$staged = @()
foreach ($name in $imports) {
  if ($system -contains $name) { continue }
  if ($name -like 'api-ms-win-*') { continue }
  if ($name -like 'ext-ms-*') { continue }
  if (Test-Path (Join-Path $StageDir $name)) { continue }
  $source = $null
  foreach ($root in $roots) {
    $candidate = Join-Path $root $name
    if (Test-Path $candidate) { $source = $candidate; break }
  }
  if ($null -eq $source) { $missing += $name; continue }
  Copy-Item $source (Join-Path $StageDir $name)
  $staged += $name
}

foreach ($name in $staged) { Write-Host "staged $name" }
Write-Host "imports: $($imports -join ', ')"
if ($missing.Count -gt 0) {
  throw ("$ExeName imports DLLs that are not in the artifact: " + ($missing -join ', '))
}

# --- FFmpeg must travel as separate, replaceable DLLs -----------------------
# The engine links FFmpeg under the LGPL (docs/LICENCE-NOTES.md section 4), and
# the LGPL permits a closed-source binary only while the libraries stay dynamic
# and replaceable: a compatible build has to be droppable in their place. A
# static link puts FFmpeg's code inside our executable, where it cannot be
# replaced and where the licence of the whole binary changes.
#
# Two things are checked, and the second is the one that matters:
#   1. every av* DLL the executable imports is in the artifact. The import walk
#      above already copies it there; it is listed here so the property is
#      visible in the log instead of inferred from "nothing failed".
#   2. no FFmpeg code is inside the executable. FFmpeg's own version strings
#      (Lavc62.11.100, Lavf62.11.100, ...) exist in any binary that contains it,
#      so a marker in an executable that imports no av* DLL is a static link,
#      and the job fails rather than shipping it.
$ffmpegImportPattern = '^av(codec|format|util|filter|device)|^sw(scale|resample)'
$ffmpegMarkerPattern = 'Lav[cfuid][0-9]+\.[0-9]+'
$licenceTargets = @([pscustomobject]@{ Path = $exe; Name = $ExeName })
$workerCandidate = Join-Path $BuildDir 'bin/qassimz-ipc-worker.exe'
if (Test-Path $workerCandidate) {
  # The worker is a shipped binary too, and it is where decoding will live.
  $licenceTargets += [pscustomobject]@{ Path = $workerCandidate; Name = 'qassimz-ipc-worker.exe' }
}
$ffmpegDlls = @()
foreach ($target in $licenceTargets) {
  $targetImports = (& dumpbin /dependents $target.Path) |
    Select-String -Pattern '^\s+([A-Za-z0-9_.\-]+\.dll)\s*$' |
    ForEach-Object { $_.Matches[0].Groups[1].Value.ToLowerInvariant() } |
    Sort-Object -Unique
  $avImports = @($targetImports | Where-Object { $_ -match $ffmpegImportPattern })
  $text = [System.Text.Encoding]::GetEncoding(28591).GetString(
    [System.IO.File]::ReadAllBytes($target.Path))
  $markers = @([regex]::Matches($text, $ffmpegMarkerPattern) |
    ForEach-Object { $_.Value } | Sort-Object -Unique)
  if ($markers.Count -gt 0 -and $avImports.Count -eq 0) {
    throw ("$($target.Name) contains FFmpeg's own version markers (" + ($markers -join ', ') + ") and imports no FFmpeg DLL, so FFmpeg is statically linked into it. The engine links FFmpeg under the LGPL, which needs the libraries to travel as separate, replaceable DLLs: a static link puts them inside our binary and changes the licence of the whole binary. See docs/LICENCE-NOTES.md section 4.")
  }
  foreach ($name in $avImports) {
    if (-not (Test-Path (Join-Path $StageDir $name))) {
      throw ("$($target.Name) imports $name and it is not in the artifact; LGPL replaceability needs the DLL to travel beside the executable")
    }
    $ffmpegDlls += $name
  }
  Write-Host ("ffmpeg check: {0}: {1} FFmpeg import(s), {2} FFmpeg version marker(s)" -f $target.Name, $avImports.Count, $markers.Count)
}
if ($ffmpegDlls.Count -eq 0) {
  Write-Host "ffmpeg check: no shipped executable links FFmpeg yet, so no FFmpeg DLL travels with this artifact; the marker check above fails if one ever contains it instead"
} else {
  Write-Host ("ffmpeg check: replaceable DLLs in the artifact: " + (($ffmpegDlls | Sort-Object -Unique) -join ', '))
}

Write-Host "artifact contents:"
Get-ChildItem $StageDir -Recurse -File |
  Sort-Object FullName |
  ForEach-Object { "{0,10}  {1}" -f $_.Length, $_.FullName.Substring($StageDir.Length + 1) }
