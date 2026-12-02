# verify_crash.ps1 — verifies the qcore-crash-test output (Phase 2).
#
# Hard gates (ALL must pass or the script exits 1):
#   (a) at least one *.dmp in -DumpDir, size > 1024 bytes (a real minidump
#       is tens of KB; the floor catches a truncated write that happens to
#       start with the right magic), first 4 bytes are "MDMP";
#   (b) at least one *.json report in -DumpDir with version == -ExpectedVersion,
#       git_commit == -ExpectedCommit, exception_code containing "C0000005",
#       exception_address and module_base present and non-zero (both are
#       required for offline symbolization), a non-empty stack_trace
#       containing "deliberate_null_crash", breadcrumbs containing ALL THREE
#       markers "crash-test-start", "crash-test-armed" and
#       "crash-test-crashing", a non-empty timestamp, and
#       memory.working_set_bytes > 0 (a zero snapshot means the memory
#       capture failed inside the crash handler);
#   (c) the PDB next to -ExePath exists and is non-empty.
# A warning (never a failure) is printed when more than one *.dmp or *.json
# is present: the script verifies the newest, and stale artifacts from an
# earlier run could mask a fresh failure — CI should use a fresh DumpDir.
#
# Soft check (attempted, printed, NEVER fails the job): cross-check the top
# frames with llvm-symbolizer (only when -SymbolizerPath and -ReadobjPath are
# both supplied and exist). Reads exception_address and module_base from the
# JSON, gets the exe's preferred ImageBase via llvm-readobj, computes
# symbolizer addresses = ImageBase + (frame_address - module_base), and
# reports whether "deliberate_null_crash" appears in llvm-symbolizer output.
#
# Always writes manifest.txt into -DumpDir and prints all evidence to stdout.
# Exit code: 0 = all hard gates passed, 1 = any hard gate failed.
# Stock PowerShell only (5.1-compatible); no modules required.
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$DumpDir,
    [Parameter(Mandatory = $true)][string]$ExePath,
    [Parameter(Mandatory = $true)][string]$ExpectedVersion,
    [Parameter(Mandatory = $true)][string]$ExpectedCommit,
    [Parameter(Mandatory = $false)][string]$SymbolizerPath = "",
    [Parameter(Mandatory = $false)][string]$ReadobjPath = ""
)

$ErrorActionPreference = "Stop"

$failures = New-Object System.Collections.Generic.List[string]
$dumpFile = $null
$dumpSize = 0
$reportFile = $null
$reportJson = $null
$pdbFile = $null
$pdbSize = 0
$symbolizerResult = "not attempted (symbolizer/readobj not supplied)"

function Fail([string]$message) {
    $failures.Add($message)
    Write-Output "FAIL: $message"
}

function Convert-Hex([string]$value) {
    # "0x..." -> UInt64. [Convert]::ToUInt64 rejects the 0x prefix, so strip it.
    return [Convert]::ToUInt64(($value -replace '^0x', '').Trim(), 16)
}

Write-Output "verify_crash.ps1"
Write-Output "  DumpDir         = $DumpDir"
Write-Output "  ExePath         = $ExePath"
Write-Output "  ExpectedVersion = $ExpectedVersion"
Write-Output "  ExpectedCommit  = $ExpectedCommit"
Write-Output "  SymbolizerPath  = $SymbolizerPath"
Write-Output "  ReadobjPath     = $ReadobjPath"

if (-not (Test-Path -LiteralPath $DumpDir -PathType Container)) {
    Fail "DumpDir does not exist or is not a directory: $DumpDir"
}
if (-not (Test-Path -LiteralPath $ExePath -PathType Leaf)) {
    Fail "ExePath does not exist: $ExePath"
}

# --- Gate (a): minidump ------------------------------------------------------
Write-Output "--- gate (a): minidump ---"
$dumps = @()
if (Test-Path -LiteralPath $DumpDir -PathType Container) {
    $dumps = @(Get-ChildItem -LiteralPath $DumpDir -Filter "*.dmp" -File |
        Sort-Object LastWriteTime -Descending)
}
if ($dumps.Count -eq 0) {
    Fail "no *.dmp file found in $DumpDir"
} else {
    if ($dumps.Count -gt 1) {
        Write-Output "WARNING: $($dumps.Count) *.dmp files in $DumpDir; verifying newest only (use a fresh DumpDir in CI)"
    }
    $dumpFile = $dumps[0]
    $dumpSize = $dumpFile.Length
    Write-Output "dump: $($dumpFile.Name) size=$dumpSize bytes"
    if ($dumpSize -le 0) {
        Fail "dump file is empty: $($dumpFile.FullName)"
    } elseif ($dumpSize -le 1024) {
        Fail "dump file is suspiciously small ($dumpSize bytes, expected a real minidump of tens of KB+): $($dumpFile.FullName)"
    } else {
        $stream = [System.IO.File]::OpenRead($dumpFile.FullName)
        try {
            $header = New-Object byte[] 4
            $read = $stream.Read($header, 0, 4)
            if ($read -lt 4) {
                Fail "dump file is shorter than 4 bytes: $($dumpFile.FullName)"
            } else {
                $magic = [System.Text.Encoding]::ASCII.GetString($header)
                Write-Output "dump magic: '$magic'"
                if ($magic -ne "MDMP") {
                    Fail "dump does not start with MDMP magic (got '$magic')"
                }
            }
        } finally {
            $stream.Close()
        }
    }
}

# --- Gate (b): JSON crash report ---------------------------------------------
Write-Output "--- gate (b): JSON crash report ---"
$reports = @()
if (Test-Path -LiteralPath $DumpDir -PathType Container) {
    $reports = @(Get-ChildItem -LiteralPath $DumpDir -Filter "*.json" -File |
        Sort-Object LastWriteTime -Descending)
}
if ($reports.Count -eq 0) {
    Fail "no *.json report found in $DumpDir"
} else {
    if ($reports.Count -gt 1) {
        Write-Output "WARNING: $($reports.Count) *.json reports in $DumpDir; verifying newest only (use a fresh DumpDir in CI)"
    }
    $reportFile = $reports[0]
    Write-Output "report: $($reportFile.Name) size=$($reportFile.Length) bytes"
    try {
        $reportText = [System.IO.File]::ReadAllText($reportFile.FullName)
        $reportJson = $reportText | ConvertFrom-Json
    } catch {
        Fail "report is not valid JSON: $($_.Exception.Message)"
    }
    if ($null -ne $reportJson) {
        if ($reportJson.version -ne $ExpectedVersion) {
            Fail "version mismatch: expected '$ExpectedVersion', got '$($reportJson.version)'"
        } else {
            Write-Output "version OK: $($reportJson.version)"
        }
        if ($reportJson.git_commit -ne $ExpectedCommit) {
            Fail "git_commit mismatch: expected '$ExpectedCommit', got '$($reportJson.git_commit)'"
        } else {
            Write-Output "git_commit OK: $($reportJson.git_commit)"
        }
        if ($null -eq $reportJson.exception_code -or "$($reportJson.exception_code)" -notmatch "C0000005") {
            Fail "exception_code does not contain C0000005 (got '$($reportJson.exception_code)')"
        } else {
            Write-Output "exception_code OK: $($reportJson.exception_code)"
        }
        # dump_written is recorded only after MiniDumpWriteDump's real
        # outcome; a passing run must report true (v0.2.1).
        if ($reportJson.dump_written -ne $true) {
            Fail "dump_written is not true (got '$($reportJson.dump_written)'); the dump write failed inside the handler"
        } else {
            Write-Output "dump_written OK: true"
        }
        # Offline symbolization needs both addresses, and neither may be
        # the all-zero fallback the handler emits when resolution fails.
        foreach ($field in @("exception_address", "module_base")) {
            $value = "$($reportJson.$field)"
            if ([string]::IsNullOrWhiteSpace($value) -or $value -match "^0x0+$") {
                Fail "$field is missing or all-zero (got '$value'); offline symbolization is impossible"
            } else {
                Write-Output "$field OK: $value"
            }
        }
        if ([string]::IsNullOrWhiteSpace("$($reportJson.timestamp)")) {
            Fail "timestamp is missing or empty"
        } else {
            Write-Output "timestamp OK: $($reportJson.timestamp)"
        }
        if ($null -eq $reportJson.memory -or $null -eq $reportJson.memory.working_set_bytes -or
            [UInt64]$reportJson.memory.working_set_bytes -le 0) {
            Fail "memory.working_set_bytes is missing or zero; the memory snapshot failed inside the crash handler"
        } else {
            Write-Output "memory OK: working_set_bytes=$($reportJson.memory.working_set_bytes)"
        }
        $stackText = ""
        if ($null -ne $reportJson.stack_trace) {
            $stackText = ($reportJson.stack_trace | ForEach-Object { "$($_.address) $($_.function) $($_.file):$($_.line)" }) -join "`n"
        }
        if ([string]::IsNullOrWhiteSpace($stackText) -or $stackText -notmatch "deliberate_null_crash") {
            Fail "stack_trace is empty or does not contain deliberate_null_crash"
        } else {
            Write-Output "stack_trace OK: contains deliberate_null_crash"
            Write-Output "--- stack_trace (top 10 frames) ---"
            $reportJson.stack_trace | Select-Object -First 10 | ForEach-Object {
                Write-Output "  $($_.address) $($_.function) $($_.file):$($_.line)"
            }
        }
        $crumbText = ""
        if ($null -ne $reportJson.breadcrumbs) {
            $crumbText = ($reportJson.breadcrumbs | ForEach-Object { "$($_.source) $($_.message)" }) -join "`n"
        }
        # All three markers: the harness logs start, armed and crashing in
        # order, so all three must have reached the ring buffer.
        foreach ($marker in @("crash-test-start", "crash-test-armed", "crash-test-crashing")) {
            if ($crumbText -notmatch $marker) {
                Fail "breadcrumbs do not contain $marker"
            } else {
                Write-Output "breadcrumbs OK: contains $marker"
            }
        }
    }
}

# --- Gate (c): PDB next to the exe -------------------------------------------
Write-Output "--- gate (c): PDB ---"
$pdbPath = [System.IO.Path]::ChangeExtension($ExePath, ".pdb")
$pdbFile = Get-Item -LiteralPath $pdbPath -ErrorAction SilentlyContinue
if ($null -eq $pdbFile) {
    Fail "PDB not found next to exe: $pdbPath"
} else {
    $pdbSize = $pdbFile.Length
    Write-Output "pdb: $($pdbFile.Name) size=$pdbSize bytes"
    if ($pdbSize -le 0) {
        Fail "PDB is empty: $pdbPath"
    }
}

# --- Soft check: llvm-symbolizer cross-check --------------------------------
Write-Output "--- soft check: llvm-symbolizer ---"
if ($SymbolizerPath -ne "" -and $ReadobjPath -ne "" -and $null -ne $reportJson) {
    try {
        if (-not (Test-Path -LiteralPath $SymbolizerPath -PathType Leaf)) {
            throw "symbolizer not found: $SymbolizerPath"
        }
        if (-not (Test-Path -LiteralPath $ReadobjPath -PathType Leaf)) {
            throw "readobj not found: $ReadobjPath"
        }
        if ([string]::IsNullOrWhiteSpace("$($reportJson.exception_address)") -or
            [string]::IsNullOrWhiteSpace("$($reportJson.module_base)")) {
            throw "report has no exception_address/module_base to symbolize"
        }
        $imageBaseMatch = & $ReadobjPath --file-headers $ExePath 2>$null |
            Select-String -Pattern "ImageBase:\s+(0x[0-9A-Fa-f]+)" |
            Select-Object -First 1
        if ($null -eq $imageBaseMatch) {
            throw "ImageBase not found in llvm-readobj output"
        }
        $imageBase = Convert-Hex $imageBaseMatch.Matches.Groups[1].Value
        $moduleBase = Convert-Hex "$($reportJson.module_base)"
        Write-Output "symbolizer: ImageBase=0x$($imageBase.ToString('X')) module_base=$($reportJson.module_base)"
        $addresses = @()
        foreach ($frame in ($reportJson.stack_trace | Select-Object -First 5)) {
            $frameAddress = Convert-Hex "$($frame.address)"
            $symbolizerAddress = $imageBase + ($frameAddress - $moduleBase)
            $addresses += ("0x{0:X}" -f $symbolizerAddress)
        }
        if ($addresses.Count -eq 0) {
            throw "no stack frames to symbolize"
        }
        Write-Output "symbolizer: querying $($addresses.Count) frame addresses: $($addresses -join ' ')"
        $symOutput = & $SymbolizerPath --obj=$ExePath $addresses 2>$null
        Write-Output "--- llvm-symbolizer output ---"
        Write-Output $symOutput
        if ($symOutput -match "deliberate_null_crash") {
            $symbolizerResult = "MATCH: deliberate_null_crash found by llvm-symbolizer"
        } else {
            $symbolizerResult = "no match: deliberate_null_crash NOT found by llvm-symbolizer"
        }
        Write-Output "symbolizer: $symbolizerResult"
    } catch {
        $symbolizerResult = "unavailable: $($_.Exception.Message)"
        Write-Output "symbolizer: $symbolizerResult"
    }
} else {
    Write-Output "symbolizer: $symbolizerResult"
}

# --- Manifest ----------------------------------------------------------------
Write-Output "--- manifest ---"
try {
    $manifestLines = @(
        "version=$($reportJson.version)",
        "git_commit=$($reportJson.git_commit)",
        "build_preset=windows-msvc-release",
        "exe=$([System.IO.Path]::GetFileName($ExePath))",
        "dump_file=$($dumpFile.Name)",
        "dump_size=$dumpSize",
        "report_file=$($reportFile.Name)",
        "pdb_file=$($pdbFile.Name)",
        "pdb_size=$pdbSize",
        "symbolizer_result=$symbolizerResult"
    )
    $manifestPath = Join-Path $DumpDir "manifest.txt"
    [System.IO.File]::WriteAllLines($manifestPath, $manifestLines)
    Write-Output "manifest written: $manifestPath"
    Write-Output ($manifestLines -join "`n")
} catch {
    Write-Output "WARNING: could not write manifest.txt: $($_.Exception.Message)"
}

# --- Summary / exit code ------------------------------------------------------
Write-Output "--- summary ---"
if ($failures.Count -eq 0) {
    Write-Output "RESULT: PASS (all hard gates passed)"
    exit 0
} else {
    Write-Output "RESULT: FAIL ($($failures.Count) hard gate(s) failed)"
    foreach ($failure in $failures) {
        Write-Output "  - $failure"
    }
    exit 1
}
