#Requires -Version 7.0
<#
.SYNOPSIS
    Selects this shard's slice of compile_commands.json for full-mode
    clang-tidy (Order 39) and writes the coverage counts file.

.DESCRIPTION
    Full mode: reads compile_commands.json from the build directory,
    sorts entries by file path (stable, case-insensitive Windows
    rule), and selects entries where index % ShardCount == Shard.
    The selected files are written NUL-separated to a list file that
    run.ps1 consumes exactly like the changed-files list. The counts
    file records mode, shard, analyzed count, total entries, and the
    expected count the coverage job must see summed across shards.

    Changed mode: shard 0 copies the detect step's changed-files list
    and expects DetectCount analyzed; every other shard analyzes 0.
    Skip mode: every shard analyzes 0.

    The counts file is ALWAYS written (even in skip mode) so the
    coverage job can distinguish "shard ran and analyzed 0" from
    "shard never reported".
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
$entries = Get-Content -LiteralPath $dbPath -Raw | ConvertFrom-Json
if ($null -eq $entries -or $entries.Count -eq 0) {
    throw "tidy_shard: compile_commands.json has no entries."
}
# Stable deterministic order: sort by the file path as recorded.
$sorted = @($entries | Sort-Object -Property { $_.file.ToLowerInvariant() })
$mine = @()
for ($i = 0; $i -lt $sorted.Count; $i++) {
    if (($i % $ShardCount) -eq $Shard) { $mine += $sorted[$i].file }
}
if ($mine.Count -eq 0) {
    throw "tidy_shard: shard $Shard selected zero of $($sorted.Count) entries."
}
[System.IO.File]::WriteAllBytes($listPath, (Join-NulBytes $mine))
Write-Counts -Analyzed $mine.Count -Total $sorted.Count -Expected $sorted.Count
