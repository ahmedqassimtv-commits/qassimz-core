# Stage the worker's packaged FFmpeg runtime, never a system- or PATH-sourced
# FFmpeg. The host artifact's existing entry point calls this once per package.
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

function Stage-WorkerFfmpeg {
  param([string]$Worker, [string]$VcpkgBin, [string]$StageDir, [string[]]$RedistRoots)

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
  New-Item -ItemType Directory -Path $targetDir | Out-Null
  $pending = [System.Collections.Generic.Queue[string]]::new()
  foreach ($component in @('avutil', 'swresample', 'avcodec', 'avformat', 'swscale')) {
    $matches = @(Get-ChildItem -LiteralPath $VcpkgBin -File |
      Where-Object { $_.Name -match ('^' + $component + '-[0-9]+\.dll$') })
    if ($matches.Count -ne 1) {
      throw "expected one pinned vcpkg DLL for $component, found $($matches.Count) in $VcpkgBin"
    }
    $pending.Enqueue($matches[0].Name.ToLowerInvariant())
  }
  $inventory = @{}
  $systemDir = [Environment]::SystemDirectory
  while ($pending.Count -ne 0) {
    $name = $pending.Dequeue()
    if ($inventory.ContainsKey($name)) { continue }
    if ($name -match '^(api-ms-win-|ext-ms-)') { continue }
    $source = Join-Path $VcpkgBin $name
    if (-not (Test-Path -LiteralPath $source -PathType Leaf)) {
      $source = $null
      # The redistributable is staged explicitly if a codec dependency needs it.
      if ($name -match '^(vcruntime|msvcp|concrt)\d+[a-z0-9_]*\.dll$') {
        foreach ($root in $RedistRoots) {
          $candidate = Join-Path $root $name
          if (Test-Path -LiteralPath $candidate -PathType Leaf) { $source = $candidate; break }
        }
      }
      if (-not $source) {
        if ($systemDir -and
            $name -notmatch '^(av(codec|format|util|filter|device)|sw(scale|resample))-' -and
            (Test-Path -LiteralPath (Join-Path $systemDir $name) -PathType Leaf)) { continue }
        throw "worker FFmpeg dependency missing from permitted runtime roots: $name"
      }
    }
    $inventory[$name] = Copy-VerifiedRuntimeFile $source (Join-Path $targetDir $name)
    foreach ($dependency in (Get-BinaryDependencies $source)) { $pending.Enqueue($dependency) }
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
  $process = Start-Process -FilePath (Join-Path $StageDir 'qassimz-host.exe') `
    -ArgumentList '--selftest-first-frame' -WorkingDirectory ([System.IO.Path]::GetTempPath()) -PassThru
  try {
    if (-not $process.WaitForExit(135000)) {
      throw 'staged first-frame host did not exit within its smoke budget'
    }
    $marker = Join-Path $StageDir 'first-frame-result.txt'
    if ($process.ExitCode -ne 0 -or -not (Test-Path -LiteralPath $marker -PathType Leaf) -or
        (Get-Content -LiteralPath $marker -Raw).Trim() -cne 'PASS') {
      throw "staged first-frame host failed to prove its result (exit $($process.ExitCode))"
    }
    Write-Host 'first-frame smoke: packaged host and worker, seven event fields, real WebView2 result fetch, four RGB pixels and empty 404 passed'
  } finally {
    if (-not $process.HasExited) {
      $process.Kill()
      $null = $process.WaitForExit(10000)
    }
    $process.Dispose()
  }
}
