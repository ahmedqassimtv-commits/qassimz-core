#Requires -Version 7.0
<#
.SYNOPSIS
    Runs clang-tidy in parallel on the changed files detected by detect.ps1.

.DESCRIPTION
    Reads the NUL-separated changed-files list written by detect.ps1 to
    $env:RUNNER_TEMP, matches each file against compile_commands.json in
    the build directory (paths normalised to FullPath and compared
    case-insensitively, the Windows rule), and runs clang-tidy once per
    matched file with `-p <buildDir>` and `--extra-arg=/EHsc`.

    --extra-arg=/EHsc is duplicated here on purpose: the full build sets
    the same flag through CMAKE_CXX_CLANG_TIDY in cmake/QassimzCompiler.cmake
    (see the cross-reference comment there). Both places must keep it; if
    it is dropped here, clang-tidy runs without /EHsc and reports different
    (wrong) results for this codebase.

    Behaviour:
    - compile_commands.json missing, unreadable, empty, or yielding zero
      usable file entries -> explicit failure (never a green run with
      zero files analysed).
    - Changed files with no match in the database are dropped with a
      ::warning:: listing each one; if ZERO files match, the run fails
      explicitly instead of succeeding on nothing.
    - Every matched file runs (ForEach-Object -Parallel, all cores); each
      file's output and exit code are collected inside its parallel block
      and returned as an object (a child exit code never reaches the
      parent on its own), printed per file after all runs finish, and the
      step fails at the end if any file failed (-k 0 equivalent). No exit
      code is ever swallowed.
    - Paths printed by this script go through ConvertTo-SafeDisplay, so a
      path with control characters can never inject lines into the log
      or workflow commands (detect.ps1 already keeps such paths out of
      the list file; this is defence in depth).
#>
param(
    [Parameter(Mandatory = $true)][string]$ClangTidyExe,
    [Parameter(Mandatory = $true)][string]$BuildDir,
    [Parameter(Mandatory = $true)][string]$FilesPath
)

$ErrorActionPreference = 'Stop'
if ($PSVersionTable.PSVersion.Major -lt 7) {
    throw "clang-tidy-changed requires PowerShell 7+ (found $($PSVersionTable.PSVersion))."
}

$workspace = if ($env:GITHUB_WORKSPACE) { $env:GITHUB_WORKSPACE } else { (Get-Location).Path }

# --- Helpers -----------------------------------------------------------------

function Invoke-GitRaw {
    <#
    .SYNOPSIS
        Runs git and returns its raw stdout bytes, stderr text, and exit code.
        Used only for the diagnostic repo-inventory count; a failure here
        must never fail the run (the caller guards it).
    #>
    param([string[]]$Arguments)

    $psi = [System.Diagnostics.ProcessStartInfo]::new()
    $psi.FileName = 'git'
    $psi.UseShellExecute = $false
    $psi.CreateNoWindow = $true
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    foreach ($a in $Arguments) { [void]$psi.ArgumentList.Add($a) }

    $proc = [System.Diagnostics.Process]::Start($psi)
    $ms = [System.IO.MemoryStream]::new()
    $copyTask = $proc.StandardOutput.BaseStream.CopyToAsync($ms)
    $stderr = $proc.StandardError.ReadToEnd()
    $proc.WaitForExit()
    $copyTask.Wait()
    return [pscustomobject]@{
        ExitCode    = $proc.ExitCode
        StdoutBytes = $ms.ToArray()
        Stderr      = $stderr
    }
}

function Split-NulBytes {
    param([byte[]]$Bytes)
    $paths = [System.Collections.Generic.List[string]]::new()
    $start = 0
    for ($i = 0; $i -lt $Bytes.Length; $i++) {
        if ($Bytes[$i] -eq 0) {
            if ($i -gt $start) {
                [void]$paths.Add([System.Text.Encoding]::UTF8.GetString($Bytes, $start, $i - $start))
            }
            $start = $i + 1
        }
    }
    if ($start -lt $Bytes.Length) {
        [void]$paths.Add([System.Text.Encoding]::UTF8.GetString($Bytes, $start, $Bytes.Length - $start))
    }
    return $paths
}

function ConvertTo-SafeDisplay {
    <#
    .SYNOPSIS
        Returns a path safe to print in logs and summaries: paths with
        control characters (< 0x20 or 0x7f) become a fixed placeholder,
        so they can never inject lines into the log or workflow commands.
    #>
    param([string]$Path)
    foreach ($ch in $Path.ToCharArray()) {
        $code = [int]$ch
        if ($code -lt 0x20 -or $code -eq 0x7f) { return '<path with control characters>' }
    }
    return $Path
}

function ConvertTo-RelativeDisplay {
    <#
    .SYNOPSIS
        Returns a database file path relative to the workspace when it
        lives under it (absolute otherwise), safe to print.
    #>
    param([string]$FullPath)
    $rel = $FullPath
    if ($FullPath.StartsWith($workspace, [System.StringComparison]::OrdinalIgnoreCase)) {
        $rel = $FullPath.Substring($workspace.Length).TrimStart('\', '/')
    }
    return ConvertTo-SafeDisplay $rel
}

function Resolve-WorkspacePath {
    param([string]$Path)
    if ([System.IO.Path]::IsPathRooted($Path)) { return $Path }
    return (Join-Path $workspace $Path)
}

function Write-JobSummary {
    param([string]$Text)
    if ($env:GITHUB_STEP_SUMMARY) {
        Add-Content -Path $env:GITHUB_STEP_SUMMARY -Value $Text -Encoding utf8NoBOM
    } else {
        Write-Output $Text
    }
}

# --- Inputs ------------------------------------------------------------------

$clangTidyExe = Resolve-WorkspacePath $ClangTidyExe
$buildDir = Resolve-WorkspacePath $BuildDir
$filesPath = Resolve-WorkspacePath $FilesPath

if (-not (Test-Path -LiteralPath $clangTidyExe -PathType Leaf)) {
    throw "clang-tidy executable not found: $clangTidyExe"
}
if (-not (Test-Path -LiteralPath $filesPath -PathType Leaf)) {
    throw "Changed-files list not found: $filesPath (detect.ps1 should have written it)."
}
$changedFiles = Split-NulBytes ([System.IO.File]::ReadAllBytes($filesPath))
if ($changedFiles.Count -eq 0) {
    throw 'Changed-files list is empty; refusing a green run with zero files analysed.'
}

# --- Compilation database ----------------------------------------------------

$dbPath = Join-Path $buildDir 'compile_commands.json'
try {
    $dbJson = Get-Content -LiteralPath $dbPath -Raw -Encoding utf8 | ConvertFrom-Json
} catch {
    throw "compile_commands.json is missing or unreadable at $dbPath; cannot run changed mode (re-run as full if the configure failed). Error: $($_.Exception.Message)"
}
$dbEntries = @($dbJson)
if ($dbEntries.Count -eq 0) {
    throw "compile_commands.json at $dbPath is empty; refusing a green run with zero files analysed."
}

$dbFiles = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::OrdinalIgnoreCase)
foreach ($entry in $dbEntries) {
    if (-not $entry.file) { continue }
    $raw = $entry.file
    # A relative 'file' with a missing/null 'directory' cannot be resolved
    # against the entry; fall back to the workspace so the entry simply
    # fails to match (and is reported) instead of crashing the run.
    $dir = if ([string]::IsNullOrEmpty($entry.directory)) { $workspace } else { $entry.directory }
    $full = if ([System.IO.Path]::IsPathRooted($raw)) { $raw } else { Join-Path $dir $raw }
    [void]$dbFiles.Add([System.IO.Path]::GetFullPath($full))
}
if ($dbFiles.Count -eq 0) {
    throw "compile_commands.json at $dbPath yielded zero usable file entries; refusing a green run with zero files analysed."
}
# --- Diagnostics -------------------------------------------------------------
# Permanent log diagnostics: which clang-tidy/pwsh/compiler this run uses
# and what the compilation database holds, so a changed-mode log explains
# itself without opening the configure step.

try {
    # clang-tidy --version prints "LLVM (http://llvm.org/):" first and
    # the version number on the next line, so print every line and
    # headline the one carrying the version.
    $tidyVersionLines = @(& $clangTidyExe --version 2>&1 | ForEach-Object { "$_" })
    $tidyVersionLine = $tidyVersionLines |
        Where-Object { $_ -match 'version' } | Select-Object -First 1
    if (-not $tidyVersionLine) {
        $tidyVersionLine = $tidyVersionLines |
            Where-Object { $_.Trim() } | Select-Object -First 1
    }
    Write-Output "clang-tidy version: $tidyVersionLine"
    foreach ($l in $tidyVersionLines) {
        Write-Output "  version| $l"
    }
} catch {
    Write-Output "clang-tidy version: <unavailable: $($_.Exception.Message)>"
}
Write-Output "pwsh version: $($PSVersionTable.PSVersion)"

$compilerToken = '<unavailable>'
try {
    $firstEntry = $dbEntries[0]
    $rawToken = $null
    if ($firstEntry.arguments -and @($firstEntry.arguments).Count -gt 0) {
        $rawToken = [string]@($firstEntry.arguments)[0]
    } elseif ($firstEntry.command) {
        $commandText = [string]$firstEntry.command
        if ($commandText -match '^\s*"([^"]+)"') {
            $rawToken = $Matches[1]
        } elseif ($commandText -match '^\s*(\S+)') {
            $rawToken = $Matches[1]
        }
    }
    if ($rawToken) {
        # Split on both separators explicitly: Path.GetFileName only
        # treats '\' as a separator on Windows, so a Windows-style DB
        # path would survive whole on other hosts.
        $compilerToken = ($rawToken -split '[\\/]')[-1]
    }
} catch {
    $compilerToken = "<unavailable: $($_.Exception.Message)>"
}
Write-Output "compiler token (first compile_commands.json entry): $compilerToken"

# Database inventory. compile_commands.json can hold non-C++ compile
# commands (e.g. an .rc resource compile), which are not translation
# units clang-tidy would analyse; the tracked-source comparison below
# therefore filters the database side to C++ extensions first. Excluded
# entries are printed for the record. Diagnostic only: per-file matching
# further down is the enforced rule.
$cppExtensions = @('.c', '.cc', '.cpp', '.cxx')
$dbCppFiles = @($dbFiles | Where-Object {
    $cppExtensions -contains [System.IO.Path]::GetExtension($_).ToLowerInvariant()
})
$dbExcluded = @($dbFiles | Where-Object {
    $cppExtensions -notcontains [System.IO.Path]::GetExtension($_).ToLowerInvariant()
})
Write-Output "compile_commands.json: $($dbEntries.Count) entries, $($dbFiles.Count) distinct file(s), $($dbCppFiles.Count) C++ file(s) after filtering, $($dbExcluded.Count) excluded non-C++ database entries."
Write-Output "compile_commands.json C++ files ($($dbCppFiles.Count)):"
foreach ($f in ($dbCppFiles | Sort-Object)) {
    Write-Output "  db| $(ConvertTo-RelativeDisplay $f)"
}
if ($dbExcluded.Count -gt 0) {
    Write-Output "Excluded non-C++ database entries ($($dbExcluded.Count)):"
    foreach ($f in ($dbExcluded | Sort-Object)) {
        Write-Output "  excluded| $(ConvertTo-RelativeDisplay $f)"
    }
}

# GATE-4: load explicit documented platform-exclusion list and fail on any
# undocumented tracked or changed C++ file missing from compile_commands.json.
$exclusionsPath = Join-Path $workspace '.github/scripts/tidy_platform_exclusions.json'
if (-not [System.IO.File]::Exists($exclusionsPath)) {
    Write-Output "::error::clang-tidy: missing platform exclusion list at $exclusionsPath."
    throw "clang-tidy: missing platform exclusion list at $exclusionsPath."
}
$exclusionsDoc = Get-Content -LiteralPath $exclusionsPath -Raw | ConvertFrom-Json
$excludedSet = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::OrdinalIgnoreCase)
foreach ($item in $exclusionsDoc.exclusions) {
    if (-not $item.path -or -not $item.reason) {
        Write-Output "::error::clang-tidy: invalid entry in tidy_platform_exclusions.json (missing path or reason)."
        throw "clang-tidy: invalid entry in tidy_platform_exclusions.json."
    }
    [void]$excludedSet.Add(($item.path -replace '\\', '/'))
}

$inv = Invoke-GitRaw @('ls-files', '-z', '--', '*.c', '*.cc', '*.cpp', '*.cxx')
if ($inv.ExitCode -ne 0) {
    Write-Output "::error::clang-tidy: git ls-files failed; cannot verify compile_commands.json completeness."
    throw "clang-tidy: git ls-files failed."
}
$trackedFiles = @(Split-NulBytes $inv.StdoutBytes)
$dbRelSet = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::OrdinalIgnoreCase)
foreach ($f in $dbCppFiles) {
    [void]$dbRelSet.Add(((ConvertTo-RelativeDisplay $f) -replace '\\', '/'))
}
$missingFromDb = @($trackedFiles | Where-Object {
    $norm = ($_ -replace '\\', '/')
    (-not $dbRelSet.Contains($norm)) -and (-not $excludedSet.Contains($norm))
})
Write-Output "Tracked C++ sources in repo: $($trackedFiles.Count) ($($dbCppFiles.Count) in compile_commands.json, $($excludedSet.Count) documented platform exclusions)."
if ($missingFromDb.Count -gt 0) {
    foreach ($m in $missingFromDb) {
        Write-Output "::error file=$m::clang-tidy: tracked C++ source '$m' is missing from compile_commands.json and is not in .github/scripts/tidy_platform_exclusions.json."
    }
    throw "clang-tidy: $($missingFromDb.Count) tracked C++ source(s) missing from compile_commands.json outside tidy_platform_exclusions.json: $($missingFromDb -join ', ')"
}

# --- Matching (FullPath, case-insensitive) -------------------------------------

$matched = [System.Collections.Generic.List[string]]::new()
$dropped = [System.Collections.Generic.List[string]]::new()
$droppedExcluded = [System.Collections.Generic.List[string]]::new()
foreach ($rel in $changedFiles) {
    $full = [System.IO.Path]::GetFullPath((Join-Path $workspace $rel))
    $norm = ($rel -replace '\\', '/')
    if ($dbFiles.Contains($full)) {
        [void]$matched.Add($rel)
    } elseif ($excludedSet.Contains($norm)) {
        [void]$droppedExcluded.Add($rel)
    } else {
        [void]$dropped.Add($rel)
    }
}

if ($dropped.Count -gt 0) {
    foreach ($d in $dropped) {
        $safe = ConvertTo-SafeDisplay $d
        Write-Output "::error file=$safe::clang-tidy: file '$safe' is missing from compile_commands.json and is not in .github/scripts/tidy_platform_exclusions.json."
    }
    $unmatched = ($dropped | ForEach-Object { ConvertTo-SafeDisplay $_ }) -join ', '
    throw "clang-tidy: $($dropped.Count) file(s) missing from compile_commands.json outside tidy_platform_exclusions.json: $unmatched"
}
if ($matched.Count -eq 0) {
    $unmatched = ($changedFiles | ForEach-Object { ConvertTo-SafeDisplay $_ }) -join ', '
    throw "0 of $($changedFiles.Count) changed C++ file(s) matched compile_commands.json; refusing a green run with zero files analysed. Unmatched: $unmatched"
}
Write-Output "Matched $($matched.Count) of $($changedFiles.Count) file(s) in compile_commands.json ($($droppedExcluded.Count) documented platform-excluded)."

# --- Parallel run --------------------------------------------------------------

$throttle = [Environment]::ProcessorCount
if ($env:NUMBER_OF_PROCESSORS -and ([int]$env:NUMBER_OF_PROCESSORS) -gt 0) {
    $throttle = [int]$env:NUMBER_OF_PROCESSORS
}
if ($throttle -lt 1) { $throttle = 1 }

$results = $matched | ForEach-Object -Parallel {
    $file = $_
    $exe = $using:clangTidyExe
    $buildDir = $using:buildDir
    $workspace = $using:workspace
    $full = [System.IO.Path]::GetFullPath((Join-Path $workspace $file))
    # One temp file per parallel block: stdout and stderr land in it as raw
    # text, so no two files' logs can interleave, and no stream-object
    # quirks can lose output.
    $tmpOut = [System.IO.Path]::GetTempFileName()
    try {
        & $exe -p $buildDir --extra-arg=/EHsc $full *> $tmpOut
        $code = $LASTEXITCODE
        $text = [System.IO.File]::ReadAllText($tmpOut)
    } catch {
        # The executable could not start at all: report it as this file's
        # failure and keep going; the step fails at the end.
        $code = -1
        $text = "Failed to start clang-tidy: $($_.Exception.Message)"
    } finally {
        Remove-Item -LiteralPath $tmpOut -Force -ErrorAction SilentlyContinue
    }
    [pscustomobject]@{ File = $file; ExitCode = $code; Output = $text }
} -ThrottleLimit $throttle

# --- Report every result, then fail at the end if any file failed -------------

$sorted = $results | Sort-Object File
foreach ($r in $sorted) {
    Write-Output "===== $(ConvertTo-SafeDisplay $r.File) (exit $($r.ExitCode)) ====="
    if ($r.Output) { Write-Output $r.Output }
}
$failed = @($sorted | Where-Object { $_.ExitCode -ne 0 })

$summaryLines = @(
    '### clang-tidy (changed files)',
    '',
    "Analysed $($matched.Count) file(s); $($failed.Count) failed; $($dropped.Count) dropped (not in compile_commands.json).",
    ''
)
foreach ($r in $sorted) {
    $summaryLines += "- ``$(ConvertTo-SafeDisplay $r.File)``: exit $($r.ExitCode)"
}
Write-JobSummary ($summaryLines -join "`n")

if ($failed.Count -gt 0) {
    foreach ($f in $failed) {
        Write-Output "::error::clang-tidy failed for $(ConvertTo-SafeDisplay $f.File) (exit $($f.ExitCode))."
    }
    throw "clang-tidy failed for $($failed.Count) of $($matched.Count) file(s)."
}
Write-Output "clang-tidy: all $($matched.Count) file(s) passed."
