#Requires -Version 7.0
<#
.SYNOPSIS
    Builds this shard's half of the /analyze object files (Order 39
    item 2).

.DESCRIPTION
    Lists every .obj target from ninja, sorts the list, and builds
    the entries where index % ShardCount == Shard. /analyze runs as
    part of each compile, so every TU is analyzed exactly once
    across the shards. Prints and records the object count; the
    link job verifies both shards reported and their counts sum to
    the full object list.

    The link job downloads both shards' objects, touches them newer
    than the fresh checkout's sources, and runs the full build:
    ninja links from the downloaded objects and recompiles anything
    it considers dirty, so correctness never depends on reuse.
#>
param(
    [Parameter(Mandatory = $true)][int]$Shard,
    [Parameter(Mandatory = $true)][int]$ShardCount,
    [Parameter(Mandatory = $true)][string]$BuildDir
)

$ErrorActionPreference = 'Stop'
if ($PSVersionTable.PSVersion.Major -lt 7) {
    throw "analyze_shard requires PowerShell 7+ (found $($PSVersionTable.PSVersion))."
}
if ($Shard -lt 0 -or $Shard -ge $ShardCount) {
    throw "analyze_shard: shard $Shard out of range for $ShardCount shards."
}

$tempDir = if ($env:RUNNER_TEMP) { $env:RUNNER_TEMP } else { [System.IO.Path]::GetTempPath() }
$countsPath = Join-Path $tempDir "analyze-shard-$Shard-counts.txt"

$targetLines = & ninja -C $BuildDir -t targets all
if ($LASTEXITCODE -ne 0) { throw "analyze_shard: ninja -t targets failed ($LASTEXITCODE)." }
$objects = @($targetLines |
    ForEach-Object { ($_ -split ':', 2)[0].Trim() } |
    Where-Object { $_ -like '*.obj' } |
    Sort-Object)
if ($objects.Count -eq 0) { throw "analyze_shard: ninja reported no .obj targets." }

$mine = @()
for ($i = 0; $i -lt $objects.Count; $i++) {
    if (($i % $ShardCount) -eq $Shard) { $mine += $objects[$i] }
}
if ($mine.Count -eq 0) { throw "analyze_shard: shard $Shard selected zero objects." }

Write-Output "analyze shard $Shard/$ShardCount building $($mine.Count) of $($objects.Count) objects"
& ninja -C $BuildDir -k 0 @mine
if ($LASTEXITCODE -ne 0) { throw "analyze_shard: ninja build failed ($LASTEXITCODE)." }

$lines = @(
    "shard=$Shard",
    "shard_count=$ShardCount",
    "analyzed=$($mine.Count)",
    "total=$($objects.Count)"
)
[System.IO.File]::WriteAllLines($countsPath, $lines)
Write-Output "analyze shard $Shard done: $($mine.Count)/$($objects.Count) objects"
if ($env:GITHUB_OUTPUT) {
    Add-Content -Path $env:GITHUB_OUTPUT -Value "counts-path=$countsPath" -Encoding utf8NoBOM
}
