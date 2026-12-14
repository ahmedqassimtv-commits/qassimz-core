# Portable test of packaging decisions. Binary dependency records are supplied
# by a data fixture; Windows release CI exercises real dumpbin and the worker.
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'stage_worker_ffmpeg.ps1')
function Get-BinaryDependencies {
  param([string]$Path)
  switch ([System.IO.Path]::GetFileName($Path)) {
    'avcodec-62.dll' { return @('avutil-60.dll', 'permissive-dependency.dll') }
    'avformat-62.dll' { return @('avcodec-62.dll') }
    default { return @() }
  }
}
function Assert-Refuses {
  param([scriptblock]$Action, [string]$Expected)
  try { & $Action } catch {
    if ($_.Exception.Message -like "*$Expected*") { return }
    throw
  }
  throw "expected failure matching: $Expected"
}
$root = Join-Path ([System.IO.Path]::GetTempPath()) ([guid]::NewGuid().ToString('N'))
try {
  $bin = Join-Path $root 'vcpkg'
  $stage = Join-Path $root 'stage'
  New-Item -ItemType Directory -Path $bin,$stage | Out-Null
  $worker = Join-Path $root 'qassimz-ipc-worker.exe'
  $runtimeNames = @('avutil-60.dll','avcodec-62.dll','avformat-62.dll',
    'swscale-9.dll','swresample-6.dll','permissive-dependency.dll')
  foreach ($name in $runtimeNames) {
    $name | Set-Content -LiteralPath (Join-Path $bin $name) -Encoding ascii
  }
  Assert-Refuses { Stage-WorkerFfmpeg $worker $bin $stage @() } 'requires the production worker'
  'worker contents' | Set-Content -LiteralPath $worker -Encoding ascii
  # REG-267: a staged worker that cannot print its codec pin is refused, and a
  # pin that disagrees with the staged set is refused. This worker is a text
  # file, so the first case proves the guard fires before any packaging.
  Assert-Refuses { Stage-WorkerFfmpeg $worker $bin $stage @() } 'could not print its codec pin'
  Remove-Item -LiteralPath (Join-Path $stage 'worker-codecs') -Recurse -Force
  Stage-WorkerFfmpeg $worker $bin $stage @() -SkipPinCheck
  $inventory = @(Get-Content -LiteralPath (Join-Path $stage 'worker-codecs.sha256'))
  if ($inventory.Count -ne 7) { throw "expected 7 inventory entries, got $($inventory.Count)" }
  foreach ($name in (@('qassimz-ipc-worker.exe') + @($runtimeNames | ForEach-Object { "worker-codecs/$_" }))) {
    $hash = (Get-FileHash -LiteralPath (Join-Path $stage $name) -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($inventory -cnotcontains "$hash  $name") { throw "inventory did not prove $name" }
  }
  Remove-Item -LiteralPath (Join-Path $bin 'permissive-dependency.dll')
  Remove-Item -LiteralPath (Join-Path $stage 'worker-codecs') -Recurse
  Assert-Refuses { Stage-WorkerFfmpeg $worker $bin $stage @() -SkipPinCheck } 'worker FFmpeg dependency missing'
  Remove-Item -LiteralPath (Join-Path $stage 'worker-codecs') -Recurse
  Remove-Item -LiteralPath (Join-Path $bin 'avutil-60.dll')
  Assert-Refuses { Stage-WorkerFfmpeg $worker $bin $stage @() -SkipPinCheck } 'expected one pinned vcpkg DLL for avutil'
  Write-Host 'worker package self-test: complete inventory, unpinnable worker, missing worker, missing root, missing transitive dependency passed'
} finally {
  if (Test-Path -LiteralPath $root) { Remove-Item -LiteralPath $root -Recurse -Force }
}
