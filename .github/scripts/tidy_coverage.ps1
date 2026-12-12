#Requires -Version 7.0
<#
.SYNOPSIS
    Sums the per-shard tidy counts and proves full coverage (Order 39).

.DESCRIPTION
    Reads every tidy-shard-*-counts.txt in the given directory.
    Fails unless:
      - exactly ShardCount counts files are present, one per shard;
      - every shard reports the same mode and (in full mode) the
        same total entry count;
      - full mode: the analyzed counts sum to the total number of
        compile_commands.json entries (no silent gaps);
      - changed mode: the analyzed counts sum to the detect count;
      - skip mode: every analyzed count is 0.
#>
param(
    [Parameter(Mandatory = $true)][string]$CountsDir,
    [Parameter(Mandatory = $true)][int]$ShardCount
)

$ErrorActionPreference = 'Stop'
if ($PSVersionTable.PSVersion.Major -lt 7) {
    throw "tidy_coverage requires PowerShell 7+ (found $($PSVersionTable.PSVersion))."
}

$files = @(Get-ChildItem -LiteralPath $CountsDir -Filter 'tidy-shard-*-counts.txt' -Recurse -File)
if ($files.Count -ne $ShardCount) {
    # Name the shards that produced nothing. A shard that failed writes no
    # counts, so this job reddens as a consequence of that shard's own red - and
    # without the names it reads as a second, independent defect. It is not: the
    # missing shard's log is the one to read, not this one.
    $present = @()
    foreach ($f in $files) {
        if ($f.Name -match 'tidy-shard-(\d+)-counts\.txt') {
            $present += [int]$Matches[1]
        }
    }
    $missing = @(0..($ShardCount - 1) | Where-Object { $present -notcontains $_ })
    $names = ($missing | ForEach-Object { "shard $_" }) -join ', '
    throw "tidy coverage: expected $ShardCount shard counts files, found $($files.Count); missing: $names. A missing shard failed before writing its counts, so read that shard's job log rather than this one."
}

$shards = @{}
$mode = $null
$total = $null
$excluded = $null
$sum = 0
foreach ($f in $files) {
    $kv = @{}
    foreach ($line in Get-Content -LiteralPath $f.FullName) {
        $parts = $line -split '=', 2
        if ($parts.Count -eq 2) { $kv[$parts[0]] = $parts[1] }
    }
    foreach ($key in 'mode', 'shard', 'analyzed', 'total', 'expected', 'excluded') {
        if (-not $kv.ContainsKey($key)) { throw "tidy coverage: $($f.Name) is missing '$key'." }
    }
    $shard = [int]$kv['shard']
    if ($shards.ContainsKey($shard)) { throw "tidy coverage: duplicate counts for shard $shard." }
    $shards[$shard] = $kv
    if ($null -eq $mode) { $mode = $kv['mode'] }
    elseif ($mode -ne $kv['mode']) { throw "tidy coverage: shards disagree on mode ($mode vs $($kv['mode']))." }
    if ($mode -eq 'full') {
        if ($null -eq $total) { $total = [int]$kv['total'] }
        elseif ($total -ne [int]$kv['total']) { throw "tidy coverage: shards disagree on total entries." }
        if ($null -eq $excluded) { $excluded = [int]$kv['excluded'] }
        elseif ($excluded -ne [int]$kv['excluded']) { throw "tidy coverage: shards disagree on documented platform exclusions." }
    }
    $sum += [int]$kv['analyzed']
    Write-Output "shard $shard analyzed $($kv['analyzed']) (total $($kv['total']), excluded $($kv['excluded']))"
}

for ($i = 0; $i -lt $ShardCount; $i++) {
    if (-not $shards.ContainsKey($i)) { throw "tidy coverage: shard $i never reported." }
}

switch ($mode) {
    'full' {
        if ($sum -ne $total) {
            Write-Output "::error::tidy coverage: shards analyzed $sum TUs but compile_commands.json has $total entries."
            throw "tidy coverage: shards analyzed $sum TUs but compile_commands.json has $total entries."
        }
        Write-Output "tidy coverage OK: $sum/$total TUs analyzed across $ShardCount shards ($excluded documented platform exclusions)."
    }
    'changed' {
        $expected = [int]$shards[0]['expected']
        if ($sum -ne $expected) {
            Write-Output "::error::tidy coverage: changed mode analyzed $sum but detect reported $expected."
            throw "tidy coverage: changed mode analyzed $sum but detect reported $expected."
        }
        Write-Output "tidy coverage OK: changed mode analyzed $sum file(s)."
    }
    'skip' {
        if ($sum -ne 0) { throw "tidy coverage: skip mode but shards analyzed $sum." }
        Write-Output "tidy coverage OK: skip mode, nothing to analyze."
    }
    default { throw "tidy coverage: unknown mode '$mode'." }
}
