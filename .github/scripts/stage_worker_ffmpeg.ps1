# Stage the worker's packaged FFmpeg runtime, never a system- or PATH-sourced
# FFmpeg. The host artifact's existing entry point calls this once per package.
#
# REG-267: this file also owns the codec pin. Run with -EmitPinList it prints
# one "<name> <sha256>" line per DLL the package stages, and the build compiles
# that list into the worker; Stage-WorkerFfmpeg resolves the same closure and
# then proves the staged worker's pin against what it staged. One rule, so the
# pin and the shipped set cannot drift.
param(
  [switch]$EmitPinList,
  [string]$VcpkgBin,
  [string]$Output,
  [string[]]$RedistRoots
)

function Get-BinaryDependencies {
  param([Parameter(Mandatory)][string]$Path)
  $output = & dumpbin /dependents $Path
  if ($LASTEXITCODE -ne 0) { throw "dumpbin failed for $Path ($LASTEXITCODE)" }
  return @($output | Select-String -Pattern '^\s+([A-Za-z0-9_.\-]+\.dll)\s*$' |
    ForEach-Object { $_.Matches[0].Groups[1].Value.ToLowerInvariant() } |
    Sort-Object -Unique)
}

function Copy-VerifiedRuntimeFile {
  param([string]$Source, [string]$Destination)
  $digest = (Get-FileHash -LiteralPath $Source -Algorithm SHA256).Hash
  Copy-Item -LiteralPath $Source -Destination $Destination
  if ((Get-FileHash -LiteralPath $Destination -Algorithm SHA256).Hash -cne $digest) {
    throw "staged file hash does not match build input: $Destination"
  }
  return $digest.ToLowerInvariant()
}

# The redistributable roots a codec dependency may legitimately come from. The
# packaging step passes its own list; the build's -EmitPinList call gets these.
function Get-DefaultRedistRoots {
  # The same roots the packaging step passes explicitly: the MSVC
  # redistributable CRT folders under the newest VS install. Without them the
  # build's closure is smaller than the staged one (18 against 21, run
  # 49389562065), because a vcruntime dependency falls through to System32.
  $roots = @()
  $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
  if (Test-Path $vswhere) {
    $vs = & $vswhere -latest -products * -property installationPath
    if ($vs) {
      $redist = Join-Path $vs 'VC\Redist\MSVC'
      if (Test-Path $redist) {
        $roots = @(Get-ChildItem $redist -Directory |
          Sort-Object Name -Descending |
          ForEach-Object { Join-Path $_.FullName 'x64' } |
          Where-Object { Test-Path $_ } |
          ForEach-Object { Get-ChildItem $_ -Directory | ForEach-Object { $_.FullName } })
      }
    }
  }
  if ($env:VCToolsRedistDir) {
    $roots += (Join-Path $env:VCToolsRedistDir 'x64/Microsoft.VC143.CRT')
    $roots += $env:VCToolsRedistDir
  }
  return @($roots | Where-Object { $_ -and (Test-Path -LiteralPath $_ -PathType Container) })
}

# The closure rule: the five FFmpeg components from the vcpkg tree, then their
# imports, resolved from the same tree, the redistributable roots or System32.
# Returns an ordered map of staged file name -> source path.
function Resolve-WorkerCodecClosure {
  param([string]$VcpkgBin, [string[]]$RedistRoots, [string]$SystemDir)
  if (-not (Test-Path -LiteralPath $VcpkgBin -PathType Container)) {
    throw "FFmpeg dependency directory missing: $VcpkgBin"
  }
  # REG-267: the build's pin and the packaging step have to resolve the same
  # closure, so the root set is the union of what the caller passed and what
  # this machine offers, in both callers. Run 49398867426 measured what happens
  # without that: the pin named vcruntime140_1.dll (21 files, resolved from the
  # redistributable folder at configure time) and the package staged 18, because
  # the packaging call's own root list was empty in that session.
  $roots = @(@($RedistRoots) + @(Get-DefaultRedistRoots) |
    Where-Object { $_ -and (Test-Path -LiteralPath $_ -PathType Container) } |
    Select-Object -Unique)
  Write-Host "codec closure: $($roots.Count) redistributable root(s) available"
  $pending = [System.Collections.Generic.Queue[string]]::new()
  foreach ($component in @('avutil', 'swresample', 'avcodec', 'avformat', 'swscale')) {
    $matches = @(Get-ChildItem -LiteralPath $VcpkgBin -File |
      Where-Object { $_.Name -match ('^' + $component + '-[0-9]+\.dll$') })
    if ($matches.Count -ne 1) {
      throw "expected one pinned vcpkg DLL for $component, found $($matches.Count) in $VcpkgBin"
    }
    $pending.Enqueue($matches[0].Name.ToLowerInvariant())
  }
  $closure = [ordered]@{}
  while ($pending.Count -ne 0) {
    $name = $pending.Dequeue()
    if ($closure.Contains($name)) { continue }
    if ($name -match '^(api-ms-win-|ext-ms-)') { continue }
    $source = Join-Path $VcpkgBin $name
    if (-not (Test-Path -LiteralPath $source -PathType Leaf)) {
      $source = $null
      # The redistributable is staged explicitly if a codec dependency needs it.
      if ($name -match '^(vcruntime|msvcp|concrt)\d+[a-z0-9_]*\.dll$') {
        foreach ($root in $roots) {
          $candidate = Join-Path $root $name
          if (Test-Path -LiteralPath $candidate -PathType Leaf) { $source = $candidate; break }
        }
      }
      if (-not $source) {
        if ($SystemDir -and
            $name -notmatch '^(av(codec|format|util|filter|device)|sw(scale|resample))-' -and
            (Test-Path -LiteralPath (Join-Path $SystemDir $name) -PathType Leaf)) { continue }
        throw "worker FFmpeg dependency missing from permitted runtime roots: $name"
      }
    }
    $closure[$name] = $source
    foreach ($dependency in (Get-BinaryDependencies $source)) { $pending.Enqueue($dependency) }
  }
  return $closure
}

# REG-267: the staged worker has to carry a pin, and that pin has to be exactly
# the set this step staged. An artifact that ships an unpinned or a disagreeing
# codec runtime is refused here rather than at the user's first decode.
function Test-StagedWorkerCodecPin {
  param([string]$StageDir, $Inventory)
  $worker = Join-Path $StageDir 'qassimz-ipc-worker.exe'
  $lines = @()
  try {
    $lines = @(& $worker '--print-codec-pin' 2>&1)
  } catch {
    throw "staged worker could not print its codec pin: $($_.Exception.Message)"
  }
  if ($LASTEXITCODE -ne 0) {
    throw "staged worker could not print its codec pin (exit $LASTEXITCODE): $($lines -join ' ')"
  }
  $pinned = @{}
  foreach ($line in $lines) {
    if ($line -match '^([a-z0-9_.-]+) ([0-9a-f]{64})$') {
      $pinned[$Matches[1]] = $Matches[2]
    } else {
      throw "unexpected codec pin line from the staged worker: $line"
    }
  }
  if ($pinned.Count -eq 0) {
    throw 'staged worker carries no codec pin: the artifact would ship an unverified codec runtime'
  }
  foreach ($name in $Inventory.Keys) {
    if (-not $pinned.ContainsKey($name)) { throw "staged codec file is not in the worker's pin: $name" }
    if ($pinned[$name] -cne $Inventory[$name]) { throw "staged codec file does not match the worker's pin: $name" }
  }
  foreach ($name in $pinned.Keys) {
    if (-not $Inventory.ContainsKey($name)) { throw "worker pins a codec file the package does not stage: $name" }
  }
  Write-Host "worker codec pin: $($pinned.Count) staged DLLs match the compiled pin"
}

function Stage-WorkerFfmpeg {
  param([string]$Worker, [string]$VcpkgBin, [string]$StageDir, [string[]]$RedistRoots,
    [switch]$SkipPinCheck)

  if (-not (Test-Path -LiteralPath $Worker -PathType Leaf)) {
    throw "host artifact requires the production worker: $Worker"
  }
  if (-not (Test-Path -LiteralPath $VcpkgBin -PathType Container)) {
    throw "FFmpeg dependency directory missing: $VcpkgBin"
  }
  $workerImports = @(Get-BinaryDependencies $Worker)
  if ($workerImports | Where-Object { $_ -match '^(av(codec|format|util|filter|device)|sw(scale|resample))-[0-9]+\.dll$' }) {
    throw 'worker must load FFmpeg at first use, not through its normal import table'
  }
  $targetDir = Join-Path $StageDir 'worker-codecs'
  New-Item -ItemType Directory -Path $targetDir -Force | Out-Null
  $closure = Resolve-WorkerCodecClosure -VcpkgBin $VcpkgBin -RedistRoots $RedistRoots -SystemDir ([Environment]::SystemDirectory)
  $inventory = @{}
  foreach ($name in $closure.Keys) {
    $inventory[$name] = Copy-VerifiedRuntimeFile $closure[$name] (Join-Path $targetDir $name)
  }
  $workerName = 'qassimz-ipc-worker.exe'
  $stagedWorker = Join-Path $StageDir $workerName
  $workerDigest = Copy-VerifiedRuntimeFile $Worker $stagedWorker
  # Evidence about the staged build inputs. This is not a runtime trust anchor
  # and it is not read from the install directory as a security policy.
  $entries = @("$workerDigest  $workerName")
  foreach ($name in ($inventory.Keys | Sort-Object)) {
    $entries += "$($inventory[$name])  worker-codecs/$name"
  }
  $entries | Set-Content -LiteralPath (Join-Path $StageDir 'worker-codecs.sha256') -Encoding ascii
  Write-Host "worker package: verified byte-for-byte worker and $($inventory.Count) separate codec runtime DLLs"
  if (-not $SkipPinCheck) {
    Test-StagedWorkerCodecPin -StageDir $StageDir -Inventory $inventory
  }
}

function Test-StagedWorkerCodecRuntime {
  param([string]$StageDir)
  $worker = Join-Path $StageDir 'qassimz-ipc-worker.exe'
  $codecDir = Join-Path $StageDir 'worker-codecs'
  $hidden = Join-Path $StageDir 'worker-codecs-unavailable'
  Push-Location ([System.IO.Path]::GetTempPath())
  try {
    $output = & $worker '--check-codec-runtime'
    if ($LASTEXITCODE -ne 0) { throw "staged worker codec runtime check failed ($LASTEXITCODE)" }
    if (-not ($output | Select-String -Pattern '^worker codec runtime: loaded 5 packaged DLLs \(LGPL')) {
      throw 'staged worker did not prove that its five packaged codec roots loaded'
    }
    $output | Write-Host
    Rename-Item -LiteralPath $codecDir -NewName ([System.IO.Path]::GetFileName($hidden))
    try {
      # The same build host has vcpkg DLLs outside the package. They must not
      # substitute for the missing directory. Capture stderr as data.
      $previous = $ErrorActionPreference
      $ErrorActionPreference = 'Continue'
      try {
        $refusal = & $worker '--check-codec-runtime' 2>&1
        $exitCode = $LASTEXITCODE
      } finally {
        $ErrorActionPreference = $previous
      }
      if ($exitCode -ne 1 -or -not ($refusal | Select-String -Pattern 'qassimz-ipc-worker:')) {
        throw "staged worker did not refuse missing packaged codec directory (exit $exitCode)"
      }
      Write-Host 'worker codec runtime: missing package directory refused (no fallback)'
    } finally {
      Rename-Item -LiteralPath $hidden -NewName ([System.IO.Path]::GetFileName($codecDir))
    }
  } finally {
    Pop-Location
  }
}

# Run the real staged host and worker with a runner-only test page. The page
# receives the production bridge event and fetches the real intercepted URL.
function Test-StagedFirstFrame {
  param([string]$StageDir)
  $fixtureDir = Join-Path $PSScriptRoot '../../apps/qassimz-host/tests/first_frame'
  $clip = Join-Path $fixtureDir 'first-frame-colors.mp4'
  $expected = 'c13b6c2421017911a1eb45687f088ec5c6d8aac4aeb16125f94b20ea799f3730'
  if ((Get-FileHash -LiteralPath $clip -Algorithm SHA256).Hash.ToLowerInvariant() -cne $expected) {
    throw 'first-frame fixture hash differs from the color oracle'
  }
  & node (Join-Path $fixtureDir 'test_consumer.cjs')
  if ($LASTEXITCODE -ne 0) { throw 'first-frame consumer self-test failed' }
  $null = Copy-VerifiedRuntimeFile $clip (Join-Path $StageDir 'first-frame-colors.mp4')
  foreach ($file in @('index.html', 'consumer.js', 'smoke.js')) {
    Copy-Item -LiteralPath (Join-Path $fixtureDir $file) -Destination (Join-Path $StageDir "ui/$file") -Force
  }
  $stdout = Join-Path $StageDir 'first-frame-stdout.txt'
  $stderr = Join-Path $StageDir 'first-frame-stderr.txt'
  $process = Start-Process -FilePath (Join-Path $StageDir 'qassimz-host.exe') `
    -ArgumentList '--selftest-first-frame' -WorkingDirectory ([System.IO.Path]::GetTempPath()) `
    -RedirectStandardOutput $stdout -RedirectStandardError $stderr -PassThru
  try {
    if (-not $process.WaitForExit(135000)) {
      throw 'staged first-frame host did not exit within its smoke budget'
    }
    $code = $process.ExitCode
    $marker = Join-Path $StageDir 'first-frame-result.txt'
    $verdict = if (Test-Path -LiteralPath $marker -PathType Leaf) {
      (Get-Content -LiteralPath $marker -Raw).Trim()
    } else { '<no marker>' }
    if ($code -ne 0 -or $verdict -cne 'PASS') {
      # Diagnostics first: the host is a GUI binary, so what it wrote down is
      # the only account of a failure. Print it before failing the step.
      Write-Host "first-frame smoke: exit $code, verdict '$verdict'"
      foreach ($stream in @($stdout, $stderr)) {
        if (Test-Path -LiteralPath $stream -PathType Leaf) {
          Write-Host "--- $stream"
          Get-Content -LiteralPath $stream -Tail 40 | ForEach-Object { Write-Host $_ }
        }
      }
      # The smoke flag makes the host build its own data directory here; its
      # absence means the flag was not honoured at all.
      $stateDir = Join-Path $StageDir 'first-frame-state'
      if (Test-Path -LiteralPath $stateDir -PathType Container) {
        Write-Host "--- $stateDir"
        Get-ChildItem -LiteralPath $stateDir -Recurse -ErrorAction SilentlyContinue |
          ForEach-Object { Write-Host "  $($_.FullName)" }
      } else {
        Write-Host "--- no ${stateDir}: the smoke flag did not take effect"
      }
      Get-ChildItem -LiteralPath $StageDir -Recurse -Filter *.log -ErrorAction SilentlyContinue |
        ForEach-Object {
          Write-Host "--- $($_.FullName)"
          Get-Content -LiteralPath $_.FullName -Tail 60 | ForEach-Object { Write-Host $_ }
        }
      # The worker's own account of a failed decode. The host redirects its
      # stderr here (REG-264), and the router only ever tells the host
      # "handler_failed", so without this file a failed frame names no cause.
      $workerLog = Join-Path ([System.IO.Path]::GetTempPath()) 'qassimz-worker-stderr.log'
      if (Test-Path -LiteralPath $workerLog -PathType Leaf) {
        Write-Host "--- $workerLog"
        Get-Content -LiteralPath $workerLog -Tail 60 | ForEach-Object { Write-Host $_ }
      } else {
        Write-Host "--- no $workerLog"
      }
      throw "staged first-frame host failed to prove its result (exit $code, verdict '$verdict')"
    }
    Write-Host 'first-frame smoke: packaged host and worker, seven event fields, real WebView2 result fetch, four RGB pixels and empty 404 passed'
  } finally {
    # The renderer children outlive the host briefly and hold the profile
    # directory; kill the tree so the caller's cleanup can delete it.
    if (-not $process.HasExited) {
      & taskkill /PID $process.Id /T /F 2>&1 | Out-Null
      $null = $process.WaitForExit(10000)
    } else {
      & taskkill /IM msedgewebview2.exe /T /F 2>&1 | Out-Null
    }
    $process.Dispose()
    Start-Sleep -Milliseconds 500
  }
}

if ($EmitPinList) {
  if (-not $VcpkgBin) { throw '-EmitPinList needs -VcpkgBin' }
  if (-not $Output) { throw '-EmitPinList needs -Output' }
  $roots = @()
  if ($RedistRoots) { $roots = $RedistRoots } else { $roots = @(Get-DefaultRedistRoots) }
  $closure = Resolve-WorkerCodecClosure -VcpkgBin $VcpkgBin -RedistRoots $roots -SystemDir ([Environment]::SystemDirectory)
  $lines = @()
  foreach ($name in ($closure.Keys | Sort-Object)) {
    $digest = (Get-FileHash -LiteralPath $closure[$name] -Algorithm SHA256).Hash.ToLowerInvariant()
    $lines += "$name $digest"
  }
  $lines | Set-Content -LiteralPath $Output -Encoding ascii
  Write-Host "codec pin list: $($lines.Count) files -> $Output"
}
