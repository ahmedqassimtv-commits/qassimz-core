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
  # Not mandatory so that -SelfTest can run without a build: the self-test
  # proves the FFmpeg check fires, and a check nobody has seen fire is a claim
  # about a regex rather than a control.
  [string]$BuildDir,
  [string]$StageDir,
  # Which app to stage, relative to the build directory. Defaults keep the
  # original FontDraft call sites working unchanged.
  [string]$AppDir = 'apps/fontdraft',
  [string]$ExeName = 'fontdraft.exe',
  [switch]$SelfTest
)

$ErrorActionPreference = 'Stop'

# --- FFmpeg must travel as separate, replaceable DLLs -----------------------
# The engine links FFmpeg under the LGPL (docs/LICENCE-NOTES.md section 4), and
# the LGPL permits a closed-source binary only while the libraries stay dynamic
# and replaceable: a compatible build has to be droppable in their place. A
# static link puts FFmpeg's code inside our executable, where it cannot be
# replaced and where the licence of the whole binary changes.
#
# The check itself is Test-FfmpegLicence below, which takes an import list and
# an executable's bytes so that -SelfTest can prove each outcome on a real
# filesystem without a Windows build: the static-link case, the dynamic case
# with the DLL staged, and the dynamic case with the DLL missing.
$ffmpegImportPattern = '^av(codec|format|util|filter|device)|^sw(scale|resample)'
$ffmpegMarkerPattern = 'Lav[cfuid][0-9]+\.[0-9]+'

# Latin-1 round-trips every byte, so a marker is found wherever it sits in the
# file. ReadAllBytes rather than Get-Content: an executable is not text.
function Read-ExecutableText {
  param([Parameter(Mandatory)][string]$Path)
  return [System.Text.Encoding]::GetEncoding(28591).GetString(
    [System.IO.File]::ReadAllBytes($Path))
}

function Test-FfmpegLicence {
  param(
    [Parameter(Mandatory)][string]$Name,
    [Parameter(Mandatory)][AllowEmptyCollection()][string[]]$Imports,
    [Parameter(Mandatory)][AllowEmptyString()][string]$Text,
    [AllowEmptyCollection()][string[]]$Staged = @()
  )
  $avImports = @($Imports | Where-Object { $_ -match $script:ffmpegImportPattern })
  $markers = @([regex]::Matches($Text, $script:ffmpegMarkerPattern) |
    ForEach-Object { $_.Value } | Sort-Object -Unique)
  if ($markers.Count -gt 0 -and $avImports.Count -eq 0) {
    return [pscustomobject]@{
      Name = $Name
      Status = 'static-link'
      AvDlls = @()
      Markers = $markers
      Detail = ("$Name contains FFmpeg's own version markers (" + ($markers -join ', ') + ") and imports no FFmpeg DLL, so FFmpeg is statically linked into it. The engine links FFmpeg under the LGPL, which needs the libraries to travel as separate, replaceable DLLs: a static link puts them inside our binary and changes the licence of the whole binary. See docs/LICENCE-NOTES.md section 4.")
    }
  }
  $missing = @($avImports | Where-Object { $Staged -notcontains $_ })
  if ($missing.Count -gt 0) {
    return [pscustomobject]@{
      Name = $Name
      Status = 'missing-dll'
      AvDlls = $avImports
      Markers = $markers
      Detail = ("$Name imports " + ($missing -join ', ') + " and the artifact does not contain it; LGPL replaceability needs the DLL to travel beside the executable")
    }
  }
  return [pscustomobject]@{
    Name = $Name
    Status = 'ok'
    AvDlls = $avImports
    Markers = $markers
    Detail = ("$Name imports $($avImports.Count) FFmpeg DLL(s) and carries $($markers.Count) FFmpeg version marker(s)")
  }
}

function Invoke-FfmpegSelfTest {
  # Each case is a real file on disk, read back through the same byte path the
  # gate uses, so the encoding and the regex are exercised and not just the
  # branching.
  $root = Join-Path ([System.IO.Path]::GetTempPath()) ("ffmpeg-licence-selftest-" + [guid]::NewGuid().ToString('N'))
  New-Item -ItemType Directory -Path $root | Out-Null
  $cases = @(
    @{ Name = 'static link (markers, no av* import)'; File = 'static.exe'; Bytes = "MZ....Lavc62.11.100....Lavf62.11.100...."; Imports = @('kernel32.dll'); Staged = @(); Expect = 'static-link' },
    @{ Name = 'dynamic link, DLL staged';             File = 'dynamic.exe'; Bytes = "MZ....no markers here....";         Imports = @('kernel32.dll', 'avcodec-62.dll'); Staged = @('avcodec-62.dll'); Expect = 'ok' },
    @{ Name = 'dynamic link, DLL missing';             File = 'missing.exe'; Bytes = "MZ....no markers here....";         Imports = @('kernel32.dll', 'avcodec-62.dll'); Staged = @(); Expect = 'missing-dll' },
    @{ Name = 'no FFmpeg at all';                      File = 'clean.exe';   Bytes = "MZ....nothing to see....";          Imports = @('kernel32.dll'); Staged = @(); Expect = 'ok' }
  )
  $failures = 0
  try {
    foreach ($case in $cases) {
      $path = Join-Path $root $case.File
      [System.IO.File]::WriteAllBytes($path, [System.Text.Encoding]::GetEncoding(28591).GetBytes($case.Bytes))
      $text = Read-ExecutableText -Path $path
      $result = Test-FfmpegLicence -Name $case.Name -Imports $case.Imports -Text $text -Staged $case.Staged
      $ok = $result.Status -eq $case.Expect
      if (-not $ok) { $failures++ }
      $label = if ($ok) { 'ok  ' } else { 'FAIL' }
      Write-Host ("self-test {0} {1}: expected {2}, got {3}" -f $label, $case.Name, $case.Expect, $result.Status)
    }
  } finally {
    Remove-Item -Recurse -Force $root -ErrorAction SilentlyContinue
  }
  Write-Host ("self-test: {0} failure(s)" -f $failures)
  if ($failures -gt 0) { return 1 }
  return 0
}

if ($SelfTest) {
  exit (Invoke-FfmpegSelfTest)
}

if ([string]::IsNullOrEmpty($BuildDir) -or [string]::IsNullOrEmpty($StageDir)) {
  throw "-BuildDir and -StageDir are required unless -SelfTest is given"
}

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
$redistRoots = @()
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
      $redistRoots = @(Get-ChildItem $redist -Directory |
        Sort-Object Name -Descending |
        ForEach-Object { Join-Path $_.FullName 'x64' } |
        Where-Object { Test-Path $_ } |
        ForEach-Object { Get-ChildItem $_ -Directory | ForEach-Object { $_.FullName } })
      $roots += $redistRoots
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

# --- FFmpeg: the licence property, on the artifact we just built -----------
. (Join-Path $PSScriptRoot 'stage_worker_ffmpeg.ps1')
$licenceTargets = @([pscustomobject]@{ Path = $exe; Name = $ExeName })
$stagedNames = @(Get-ChildItem $StageDir -File | ForEach-Object { $_.Name.ToLowerInvariant() })
if ($ExeName -ieq 'qassimz-host.exe') {
  & (Join-Path $PSScriptRoot 'test_stage_worker_ffmpeg.ps1')
  $workerName = 'qassimz-ipc-worker.exe'
  $workerCandidate = Join-Path $BuildDir "bin/$workerName"
  $vcpkgBin = Join-Path $installed 'x64-windows/bin'
  # Prove the full package on the runner, outside the upload root. Do not
  # distribute these LGPL DLLs until the corresponding-source and notice
  # work in docs/LICENCE-NOTES.md section 4 is complete.
  $proofDir = Join-Path ([System.IO.Path]::GetTempPath()) ("qassimz-host-codec-proof-" + [guid]::NewGuid().ToString('N'))
  New-Item -ItemType Directory -Path $proofDir | Out-Null
  try {
    Get-ChildItem -LiteralPath $StageDir | Copy-Item -Destination $proofDir -Recurse
    Stage-WorkerFfmpeg $workerCandidate $vcpkgBin $proofDir $redistRoots
    $proofWorker = Join-Path $proofDir $workerName
    if (-not (Test-Path -LiteralPath $proofWorker -PathType Leaf)) {
      throw "host package inventory lacks its production worker: $proofWorker"
    }
    Test-StagedWorkerCodecRuntime $proofDir
    Test-StagedFirstFrame $proofDir
    $null = Copy-VerifiedRuntimeFile $proofWorker (Join-Path $StageDir $workerName)
    Write-Host 'worker package: complete codec runtime tested on this runner only; no codec DLLs in uploaded host artifact'
  } finally {
    # A runner-local proof tree must not mask the failure that brought us
    # here: retry, then warn instead of throwing a cleanup error over it.
    $removed = $false
    for ($attempt = 0; $attempt -lt 4 -and -not $removed; $attempt++) {
      try {
        Remove-Item -LiteralPath $proofDir -Recurse -Force -ErrorAction Stop
        $removed = $true
      } catch {
        Start-Sleep -Seconds 1
      }
    }
    if (-not $removed) {
      Write-Warning "could not remove the runner-local proof tree: $proofDir"
    }
  }
  $stagedWorker = Join-Path $StageDir $workerName
  if (-not (Test-Path -LiteralPath $stagedWorker -PathType Leaf)) {
    throw "host artifact inventory lacks its production worker: $stagedWorker"
  }
  $licenceTargets += [pscustomobject]@{ Path = $stagedWorker; Name = $workerName }
}
$ffmpegDlls = @()
foreach ($target in $licenceTargets) {
  $targetImports = @(Get-BinaryDependencies $target.Path)
  $result = Test-FfmpegLicence -Name $target.Name -Imports @($targetImports) -Text (Read-ExecutableText -Path $target.Path) -Staged $stagedNames
  if ($result.Status -ne 'ok') { throw $result.Detail }
  $ffmpegDlls += $result.AvDlls
  Write-Host ("ffmpeg check: " + $result.Detail)
}
if ($ffmpegDlls.Count -eq 0) {
  Write-Host "ffmpeg check: no executable has direct or delay-load FFmpeg imports; the worker package inventory, when present, is checked separately"
} else {
  Write-Host ("ffmpeg check: replaceable DLLs in the artifact: " + (($ffmpegDlls | Sort-Object -Unique) -join ', '))
}

# Last check on the exact directory the existing upload step receives.
$packagedCodecDlls = @(Get-ChildItem -LiteralPath $StageDir -File -Recurse | Where-Object { $_.Name -match '^(av(codec|format|util|filter|device)|sw(scale|resample))-[0-9]+\.dll$' })
if ($packagedCodecDlls.Count -ne 0) {
  throw 'FFmpeg DLL unexpectedly reached the upload root; see docs/LICENCE-NOTES.md section 4'
}
Write-Host "artifact contents:"
Get-ChildItem $StageDir -Recurse -File |
  Sort-Object FullName |
  ForEach-Object { "{0,10}  {1}" -f $_.Length, $_.FullName.Substring($StageDir.Length + 1) }
