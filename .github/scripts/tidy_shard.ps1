#Requires -Version 7.0
<#
.SYNOPSIS
    Selects this shard's slice of compile_commands.json for full-mode
    clang-tidy (Order 39) and writes the coverage counts file.

.DESCRIPTION
    Full mode: reads compile_commands.json from the build directory,
    resolves every entry to a full path exactly the way run.ps1 does
    (entry.directory + entry.file, FullPath, case-insensitive), keeps
    the distinct C++ translation units (.c/.cc/.cpp/.cxx; non-C++
    database entries such as .rc compiles are skipped silently),
    writes them workspace-relative, sorted, and selects entries
    where index % ShardCount == Shard. Writing workspace-relative
    paths is load-bearing: run.ps1 interprets every list entry as
    workspace-relative and joins it to the workspace before matching
    against the database, so a raw database 'file' string (often
    relative to the build directory) would never match and every
    shard would fail with zero files analysed (run #208).

    Changed mode: shard 0 copies the detect step's changed-files list
    and expects DetectCount analyzed; every other shard analyzes 0.
    Skip mode: every shard analyzes 0.

    Changed-TU guard (full mode on every shard; changed mode on
    shard 0, the only changed-mode shard with a database): the
    changed files are computed against the real PR merge-base —
    fetch origin main, then git merge-base origin/main HEAD, then
    git diff mergeBase..HEAD — never against a stale ref. A changed
    C++ source that still exists on disk but is absent from
    compile_commands.json fails the shard: a translation unit the
    PR touched must never escape analysis silently. Changed paths
    that are not C++ sources (.hpp, .github/**, docs, ...) are
    ignored by the guard; whether they force full mode is
    detect.ps1's decision, already made. If the merge-base cannot
    be computed (fetch failure), the guard warns and is skipped —
    the analysis itself still runs; the guard never silently
    passes a computed diff.

    The counts file is ALWAYS written (even in skip mode) so the
    coverage job can distinguish "shard ran and analyzed 0" from
    "shard never reported". In full mode, total/expected are the
    distinct C++ translation-unit count, so the coverage sum
    proves every C++ TU in the database was analyzed exactly once.
#>
param(
    [Parameter(Mandatory = $true)][ValidateSet('full', 'changed', 'skip')][string]$Mode,
    [Parameter(Mandatory = $true)][int]$Shard,
    [Parameter(Mandatory = $true)][int]$ShardCount,
    [Parameter(Mandatory = $true)][string]$BuildDir,
    [int]$DetectCount = 0,
    [string]$DetectFilesPath = ''
)

$ErrorActionPreference = 'Stop'
if ($PSVersionTable.PSVersion.Major -lt 7) {
    throw "tidy_shard requires PowerShell 7+ (found $($PSVersionTable.PSVersion))."
}
if ($Shard -lt 0 -or $Shard -ge $ShardCount) {
    throw "tidy_shard: shard $Shard out of range for $ShardCount shards."
}

$tempDir = if ($env:RUNNER_TEMP) { $env:RUNNER_TEMP } else { [System.IO.Path]::GetTempPath() }
$countsPath = Join-Path $tempDir "tidy-shard-$Shard-counts.txt"
$listPath = Join-Path $tempDir "tidy-shard-$Shard-files.bin"
$workspace = if ($env:GITHUB_WORKSPACE) { $env:GITHUB_WORKSPACE } else { (Get-Location).Path }

# C++ source extensions (same table as detect.ps1 / run.ps1).
$script:CppExtensions = @('.c', '.cc', '.cpp', '.cxx')

function Write-Counts {
    param([int]$Analyzed, [int]$Total, [int]$Expected)
    $lines = @(
        "mode=$Mode",
        "shard=$Shard",
        "shard_count=$ShardCount",
        "analyzed=$Analyzed",
        "total=$Total",
        "expected=$Expected"
    )
    [System.IO.File]::WriteAllLines($countsPath, $lines)
    Write-Output "tidy shard $Shard/$ShardCount mode=$Mode analyzed=$Analyzed total=$Total expected=$Expected"
    if ($env:GITHUB_OUTPUT) {
        Add-Content -Path $env:GITHUB_OUTPUT -Value "counts-path=$countsPath" -Encoding utf8NoBOM
        Add-Content -Path $env:GITHUB_OUTPUT -Value "files-path=$listPath" -Encoding utf8NoBOM
        Add-Content -Path $env:GITHUB_OUTPUT -Value "analyzed=$Analyzed" -Encoding utf8NoBOM
    }
}

function Join-NulBytes {
    param([string[]]$Paths)
    $chunks = [System.Collections.Generic.List[byte]]::new()
    foreach ($p in $Paths) {
        $chunks.AddRange([System.Text.Encoding]::UTF8.GetBytes($p))
        $chunks.Add(0)
    }
    return $chunks.ToArray()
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

function Invoke-GitRaw {
    <#
    .SYNOPSIS
        Runs git and returns its raw stdout bytes, stderr text, and
        exit code (NUL bytes survive; the pipeline would strip them).
        Same helper shape as detect.ps1.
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

function ConvertTo-SafeDisplay {
    param([string]$Path)
    foreach ($ch in $Path.ToCharArray()) {
        $code = [int]$ch
        if ($code -lt 0x20 -or $code -eq 0x7f) { return '<path with control characters>' }
    }
    return $Path
}

function Resolve-DbEntryFullPath {
    <#
    .SYNOPSIS
        Resolves one compile_commands.json entry to a full path,
        mirroring run.ps1 exactly (directory fallback = workspace,
        rooted file wins, GetFullPath normalises separators), so
        this script and run.ps1 always agree on the database set.
    #>
    param($Entry)
    $raw = $Entry.file
    $dir = if ([string]::IsNullOrEmpty($Entry.directory)) { $workspace } else { $Entry.directory }
    $full = if ([System.IO.Path]::IsPathRooted($raw)) { $raw } else { Join-Path $dir $raw }
    return [System.IO.Path]::GetFullPath($full)
}

function ConvertTo-WorkspaceRelative {
    <#
    .SYNOPSIS
        Returns a full path relative to the workspace with forward
        slashes (the form run.ps1 joins back to the workspace), or
        the full path unchanged when it lives outside the workspace
        (a rooted child survives run.ps1's Join-Path unchanged).
    #>
    param([string]$FullPath)
    $wsFull = [System.IO.Path]::GetFullPath($workspace)
    $prefix = $wsFull.TrimEnd('\', '/') + '\'
    if ($FullPath.StartsWith($prefix, [System.StringComparison]::OrdinalIgnoreCase)) {
        $rel = $FullPath.Substring($prefix.Length)
        return $rel.Replace('\', '/')
    }
    return $FullPath
}

function Read-DatabaseTuSet {
    <#
    .SYNOPSIS
        Reads compile_commands.json and returns the distinct C++
        translation-unit full paths (case-insensitive set) plus
        entry accounting. Non-C++ entries are counted, not kept.
    #>
    param([string]$DbPath)
    $entries = Get-Content -LiteralPath $DbPath -Raw | ConvertFrom-Json
    if ($null -eq $entries -or $entries.Count -eq 0) {
        throw "tidy_shard: compile_commands.json has no entries."
    }
    $tuSet = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::OrdinalIgnoreCase)
    $nonCpp = 0
    foreach ($entry in $entries) {
        if (-not $entry.file) { continue }
        $full = Resolve-DbEntryFullPath $entry
        $ext = [System.IO.Path]::GetExtension($full).ToLowerInvariant()
        if ($script:CppExtensions -contains $ext) {
            [void]$tuSet.Add($full)
        } else {
            $nonCpp++
        }
    }
    if ($tuSet.Count -eq 0) {
        throw "tidy_shard: compile_commands.json yielded zero C++ translation units."
    }
    return [pscustomobject]@{
        TuSet      = $tuSet
        EntryCount = $entries.Count
        NonCpp     = $nonCpp
    }
}

function Invoke-ChangedTuGuard {
    <#
    .SYNOPSIS
        Fails when a C++ source changed against the PR merge-base
        exists on disk but is absent from the database set. Non-TU
        changed paths are ignored. Merge-base failure warns and
        skips the guard (analysis still runs); a computed diff is
        always enforced.
    #>
    param([System.Collections.Generic.HashSet[string]]$TuSet)

    [void](Invoke-GitRaw @('fetch', '--no-tags', 'origin', '+refs/heads/main:refs/remotes/origin/main'))
    $mb = Invoke-GitRaw @('merge-base', 'origin/main', 'HEAD')
    if ($mb.ExitCode -ne 0) {
        # Shallow or partial history: deepen once, then retry.
        [void](Invoke-GitRaw @('fetch', '--unshallow', '--no-tags', 'origin', '+refs/heads/main:refs/remotes/origin/main'))
        $mb = Invoke-GitRaw @('merge-base', 'origin/main', 'HEAD')
    }
    if ($mb.ExitCode -ne 0) {
        Write-Output '::warning::tidy_shard: could not compute merge-base with origin/main; changed-TU guard skipped for this shard.'
        return
    }
    $mergeBase = [System.Text.Encoding]::UTF8.GetString($mb.StdoutBytes).Trim()
    $diff = Invoke-GitRaw @(
        'diff', '--no-renames', '--name-only', '--diff-filter=ACMRDT',
        '-z', $mergeBase, 'HEAD'
    )
    if ($diff.ExitCode -ne 0) {
        Write-Output '::warning::tidy_shard: git diff against merge-base failed; changed-TU guard skipped for this shard.'
        return
    }
    $changed = @(Split-NulBytes $diff.StdoutBytes)
    $offenders = @()
    foreach ($rel in $changed) {
        $ext = [System.IO.Path]::GetExtension($rel).ToLowerInvariant()
        if ($script:CppExtensions -notcontains $ext) { continue }
        $full = [System.IO.Path]::GetFullPath((Join-Path $workspace $rel))
        if (-not [System.IO.File]::Exists($full)) { continue }
        if (-not $TuSet.Contains($full)) { $offenders += $rel }
    }
    if ($offenders.Count -gt 0) {
        $shown = ($offenders | ForEach-Object { ConvertTo-SafeDisplay $_ }) -join ', '
        throw "tidy_shard: $($offenders.Count) changed C++ source(s) are not in compile_commands.json and would escape analysis: $shown"
    }
    Write-Output "tidy_shard: changed-TU guard OK (merge-base $mergeBase, $($changed.Count) changed path(s) checked)."
}

if ($Mode -eq 'skip') {
    Write-Counts -Analyzed 0 -Total 0 -Expected 0
    return
}

if ($Mode -eq 'changed') {
    if ($Shard -eq 0) {
        if (-not $DetectFilesPath -or -not [System.IO.File]::Exists($DetectFilesPath)) {
            throw "tidy_shard: changed mode on shard 0 needs the detect files list."
        }
        Copy-Item -LiteralPath $DetectFilesPath -Destination $listPath -Force
        Write-Counts -Analyzed $DetectCount -Total $DetectCount -Expected $DetectCount
        # Guard runs after counts are written so the coverage job
        # still proves slicing; the guard reds this shard on its own.
        $dbPath = Join-Path $BuildDir 'compile_commands.json'
        if ([System.IO.File]::Exists($dbPath)) {
            $db = Read-DatabaseTuSet $dbPath
            Invoke-ChangedTuGuard $db.TuSet
        } else {
            Write-Output '::warning::tidy_shard: compile_commands.json missing; changed-TU guard skipped (run.ps1 will fail on the missing database).'
        }
    } else {
        Write-Counts -Analyzed 0 -Total $DetectCount -Expected 0
    }
    return
}

# Full mode.
$dbPath = Join-Path $BuildDir 'compile_commands.json'
if (-not [System.IO.File]::Exists($dbPath)) {
    throw "tidy_shard: compile_commands.json not found at $dbPath."
}
$db = Read-DatabaseTuSet $dbPath

# Stable deterministic order: workspace-relative paths, sorted
# case-insensitively (the Windows rule run.ps1 matches with).
$relative = @($db.TuSet | ForEach-Object { ConvertTo-WorkspaceRelative $_ })
$sorted = @($relative | Sort-Object -Property { $_.ToLowerInvariant() })
$mine = @()
for ($i = 0; $i -lt $sorted.Count; $i++) {
    if (($i % $ShardCount) -eq $Shard) { $mine += $sorted[$i] }
}
if ($mine.Count -eq 0) {
    throw "tidy_shard: shard $Shard selected zero of $($sorted.Count) C++ translation units."
}
[System.IO.File]::WriteAllBytes($listPath, (Join-NulBytes $mine))
Write-Output "tidy_shard: database $($db.EntryCount) entries, $($sorted.Count) distinct C++ TUs, $($db.NonCpp) non-C++ entries skipped."
Write-Counts -Analyzed $mine.Count -Total $sorted.Count -Expected $sorted.Count
# Guard runs after counts are written so the coverage job still
# proves slicing; the guard reds this shard on its own.
Invoke-ChangedTuGuard $db.TuSet
