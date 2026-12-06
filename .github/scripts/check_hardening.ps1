# .github/scripts/check_hardening.ps1
#
# D-29: verify one shipped binary carries the full hardening set —
# Control Flow Guard, CET compatibility, and the expected
# /DEPENDENTLOADFLAG value (import-table DLL search restriction).
# The previous inline ci.yml steps checked CFG/CET text only, on
# host+worker only, so a dependent-load-flag regression or a
# hardening regression on qcore-crash-test shipped unnoticed.
#
# Expected flags (cmake/QassimzCompiler.cmake, THREAT_MODEL.md):
#   qassimz-host.exe        0xA00 (SYSTEM32_AND_APP_DIR: the host
#                           ships WebView2Loader.dll side-by-side)
#   qassimz-ipc-worker.exe  0x800 (SYSTEM32_ONLY)
#   qcore-crash-test.exe    0x800 (SYSTEM32_ONLY)
# ASan builds omit /DEPENDENTLOADFLAG by design (CI-04); this
# check only runs on release binaries, never ASan ones.

[CmdletBinding()]
param(
  [Parameter(Mandatory)][string]$ExePath,
  [Parameter(Mandatory)][int]$ExpectedDependentLoadFlags
)

$ErrorActionPreference = 'Stop'

$headers = & dumpbin /headers $ExePath | Out-String

if ($headers -notmatch 'Control Flow Guard|Guard CF') {
  throw "CFG markers missing in $ExePath"
}

if ($headers -notmatch 'CET compatible|CETCOMPAT') {
  throw "CETCOMPAT missing in $ExePath"
}

$loadconfig = & dumpbin /loadconfig $ExePath | Out-String

$match = [regex]::Match($loadconfig, '(?m)^\s*([0-9A-Fa-f]+)\s+Dependent Load Flags?')
if (-not $match.Success) {
    $match = [regex]::Match($loadconfig, 'Dependent Load Flags?:\s*([0-9A-Fa-f]+)')
}

if (-not $match.Success) {
  throw "Dependent Load Flags missing in $ExePath (no /DEPENDENTLOADFLAG?)"
}

$actual = [Convert]::ToInt32($match.Groups[1].Value, 16)

if ($actual -ne $ExpectedDependentLoadFlags) {
  throw ("Dependent Load Flags mismatch in {0}: actual 0x{1:X}, expected 0x{2:X}" -f $ExePath, $actual, $ExpectedDependentLoadFlags)
}

Write-Output ("hardening verified (CFG+CET+DependentLoadFlags 0x{0:X}): {1}" -f $actual, $ExePath)
