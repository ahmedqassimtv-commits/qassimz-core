# .github/scripts/run_as_standard_user.ps1
#
# Phase 06 Step 4 items 4.1/4.2: run a gtest binary as a real local standard
# (non-admin) user on a hosted Windows runner.
#
# Hosted Windows runners are administrators with UAC disabled, so the only way
# to exercise the standard-user suites is a throwaway local account and a
# process started under its token.
#
# Start-Process -Credential calls CreateProcessWithLogonW: it needs the
# Secondary Logon service (seclogon) and the account's "Log on locally" right
# (granted to Users by default). -LoadUserProfile maps to LOGON_WITH_PROFILE:
# without a loaded profile the account has no credential vault and CredWriteW
# fails with 1312 (ERROR_NO_SUCH_LOGON_SESSION). That is the difference
# between this and a scheduled-task run under the same account.
#
# The suites assert they are not elevated, so a silent fallback to the
# runner's own admin token fails the run instead of passing it.
#
# The account name is fixed (qcorestd), so this step must run in exactly
# one matrix leg (ci.yml gates it to windows-msvc-release); two legs on
# one runner would collide on the account.
[CmdletBinding()]
param(
  [Parameter(Mandatory)][string]$ExePath,
  [Parameter(Mandatory)][string]$GTestFilter,
  [Parameter(Mandatory)][int]$ExpectedPassed,
  [string]$LogDir = (Join-Path $env:RUNNER_TEMP 'standard-user'),
  [int]$TimeoutSeconds = 240
)

$ErrorActionPreference = 'Stop'

$account = 'qcorestd'
# Alphanumeric plus symbols that need no cmd.exe quoting. The password is
# never printed to the log and never written to disk by this script, but it
# IS passed to net.exe on its command line (briefly visible in the process
# list); the account is deleted in the finally block either way.
#
# Exactly 14 characters: above 14, net.exe asks an interactive
# "password longer than 14 characters, continue?" question, and with no
# stdin to answer it the add aborts ("No valid response was provided.").
# One character from each class first, so a password-complexity policy
# cannot reject the throwaway account for a missing class; the rest are
# random from the same alphabet, then the whole set is shuffled.
$digits  = 48..57
$upper   = 65..90
$lower   = 97..122
$symbols = 35, 42, 43, 45, 61, 63, 64
$alphabet = $digits + $upper + $lower + $symbols
$picked = @(
  ($digits  | Get-Random)
  ($upper   | Get-Random)
  ($lower   | Get-Random)
  ($symbols | Get-Random)
)
$picked += $alphabet | Get-Random -Count (14 - $picked.Count)
$password = -join ($picked | Get-Random -Count $picked.Count | ForEach-Object { [char]$_ })

function Remove-StandardUser {
  # net.exe writes "The user name could not be found" to stderr when the
  # account does not exist (the normal case on a fresh runner), and under
  # $ErrorActionPreference = 'Stop' a redirected stderr line becomes a
  # terminating NativeCommandError. Only delete when the account exists,
  # discard stderr, and ignore the exit code: a missing account is not a
  # failure.
  if (Get-LocalUser -Name $account -ErrorAction SilentlyContinue) {
    & net.exe user $account /delete 2>$null | Out-Null
    $global:LASTEXITCODE = 0
  }
}

New-Item -ItemType Directory -Force -Path $LogDir | Out-Null
$outFile = Join-Path $LogDir 'gtest.out'
$errFile = Join-Path $LogDir 'gtest.err'

try {
  # 0. The premise, recorded in the log instead of assumed.
  $principal = [Security.Principal.WindowsPrincipal]::new(
      [Security.Principal.WindowsIdentity]::GetCurrent())
  $elevated = $principal.IsInRole(
      [Security.Principal.WindowsBuiltInRole]::Administrator)
  Write-Output "runner user: $env:USERNAME (elevated=$elevated)"
  if (-not $elevated) { throw 'this step must run elevated to create the account' }

  # 1. seclogon services CreateProcessWithLogonW; it is Manual by default.
  $svc = Get-Service seclogon
  if ($svc.StartType -eq 'Disabled') {
    throw 'seclogon (Secondary Logon) is disabled on this image: Start-Process -Credential cannot work'
  }
  if ($svc.Status -ne 'Running') { Start-Service seclogon }

  # 2. Throwaway standard account. net.exe (not the LocalAccounts module,
  #    which is not on every image); `net user /add` puts it in Users only.
  Remove-StandardUser
  & net.exe user $account $password /add | Out-Null
  if ($LASTEXITCODE -ne 0) { throw "net user /add failed with $LASTEXITCODE" }
  $usersGroup = (& net.exe localgroup Users) -join "`n"
  if ($usersGroup -notmatch "\b$account\b") {
    throw "$account is not a member of the Users group"
  }

  # 3. The build tree belongs to the runner account. Grant BUILTIN\Users
  #    read+execute on the exe's own directory only, by SID (group names are
  #    localized). No write access anywhere.
  $resolvedExe = (Resolve-Path $ExePath).Path
  $exeDir = Split-Path -Parent $resolvedExe
  & icacls.exe $exeDir /grant '*S-1-5-32-545:(OI)(CI)RX' /T /Q | Out-Null
  if ($LASTEXITCODE -ne 0) { throw "icacls failed with $LASTEXITCODE" }

  # Diagnostic (read-only): the child needs traverse (execute) on every
  # ancestor of the exe path, but the grant above covers $exeDir only.
  # Print each ancestor's ACL so a traverse failure is visible in the log.
  $ancestor = $exeDir
  while ($ancestor) {
    Write-Output "ancestor ACL: $ancestor"
    & icacls.exe $ancestor
    $parent = Split-Path -Parent $ancestor
    if ($parent -eq $ancestor) { break }
    $ancestor = $parent
  }

  # 4. Start the suite as that user, with the profile loaded.
  $secure = ConvertTo-SecureString $password -AsPlainText -Force
  $cred = [System.Management.Automation.PSCredential]::new($account, $secure)
  Write-Output "running $resolvedExe as $account, filter '$GTestFilter'"
  try {
    $process = Start-Process -FilePath $resolvedExe `
      -ArgumentList "--gtest_filter=$GTestFilter", '--gtest_color=no' `
      -Credential $cred -LoadUserProfile -WorkingDirectory $exeDir `
      -RedirectStandardOutput $outFile -RedirectStandardError $errFile `
      -PassThru -WindowStyle Hidden
  } catch {
    throw ("Start-Process -Credential failed: {0}. Check seclogon, the account's " +
           "'Log on locally' right (1385) and the password policy (1326)." -f $_.Exception.Message)
  }

  if (-not $process.WaitForExit($TimeoutSeconds * 1000)) {
    try { $process.Kill() } catch { }
    $process.WaitForExit()
    throw "standard-user run did not finish within $TimeoutSeconds s"
  }
  # The timeout overload can return before ExitCode is populated; the
  # parameterless WaitForExit() flushes the async handlers and guarantees
  # ExitCode is set before it is read below.
  $process.WaitForExit()
  Get-Content $outFile -ErrorAction SilentlyContinue | Write-Output
  Get-Content $errFile -ErrorAction SilentlyContinue | Write-Output

  $childCode = $process.ExitCode

  Write-Output ("child exit code: " + $(if ($null -eq $childCode) { 'unavailable' } else { $childCode }))

  # Start-Process -PassThru with -Credential can leave ExitCode unset
  # (null) even after WaitForExit, and `$null -ne 0` is true, so an
  # unavailable code must not fail the step by itself. A real nonzero
  # code still throws; the gtest summary below is the real gate.
  if ($null -ne $childCode -and $childCode -ne 0) {

    throw "standard-user suites exited with $childCode"

  }

  # 5. This run is outside ctest: no JUnit XML, so expected_counts.json cannot
  #    see it. Pin the count here so a suite cannot silently disappear.
  $summary = Get-Content $outFile -Raw
  if ($summary -match '\[  FAILED  \]') { throw 'a standard-user test failed' }
  if ($summary -match '\[  SKIPPED \]') { throw 'a standard-user test was skipped (zero skips allowed)' }
  if ($summary -notmatch [regex]::Escape("[  PASSED  ] $ExpectedPassed tests.")) {

    throw "expected exactly $ExpectedPassed passing tests; gtest summary did not match"

  }

  if ($summary -notmatch [regex]::Escape("[==========] $ExpectedPassed tests from")) {

    throw "expected the gtest summary to report $ExpectedPassed tests run; summary did not match"

  }
  Write-Output "standard-user suites passed: $ExpectedPassed test(s) as $account (non-elevated)"
}
finally {
  # Ephemeral VM; a loaded profile can hold the account, so a failed delete is
  # a warning, never a step failure.
  try { Remove-StandardUser } catch { Write-Warning "cleanup: $_" }
}
