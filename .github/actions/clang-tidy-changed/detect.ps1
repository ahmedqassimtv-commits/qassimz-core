#Requires -Version 7.0
<#
.SYNOPSIS
    Decides the clang-tidy mode for this run: full | changed | skip.

.DESCRIPTION
    - Non-PR events always run the full check.
    - On a pull_request event the diff is taken against the PR base commit
      (github.event.pull_request.base.sha, passed via -BaseSha). The base
      SHA must match ^[0-9a-f]{40}$ and is never embedded in script text.
      The tidy job checks out with fetch-depth: 0 (full history, no
      submodule), so the base commit must be present locally: the script
      verifies it with git cat-file -e and falls back to full mode with a
      ::warning:: when it is missing (e.g. a shallow checkout, where
      merge-base cannot work).
    - The diff is read NUL-safely (git diff -z, raw bytes via .NET,
      split on 0x00) so file names with spaces or unusual characters
      cannot break parsing. The filter is ACMRDT: type changes (T) are
      included and force full mode. Any changed path containing a
      control character (< 0x20 or 0x7f, e.g. a newline) also forces
      full mode with a fixed reason — the raw path is never printed, so
      it cannot inject lines into GITHUB_OUTPUT or workflow commands.
      Output values are additionally stripped of CR/LF before writing.
    - Any changed or deleted header / build file / workflow file forces
      full mode, as does any changed file under engine/ or apps/ whose
      extension is not one of the known inert types (fail-safe default:
      unknown means full).
    - Changed C++ sources (.c/.cc/.cpp/.cxx) that still exist on disk are
      written, NUL-separated, to a file in $env:RUNNER_TEMP; run.ps1 reads
      that file. No multiline step outputs are used. Deleted files appear
      in the diff (--diff-filter=ACMRDT) for fallback purposes but never
      reach run.ps1 (they fail the Test-Path check).
    - Any failure to find the base commit, compute the merge-base, or
      compute the diff falls back to full mode with a ::warning::, never
      to a silent skip.
    - Every run writes one line to the job summary and sets the
      mode / count / reason / files-path step outputs.

    This script needs git only. It must run right after checkout, before
    submodule init / setup-msvc / LLVM / vcpkg, so that skip mode
    finishes in under a minute. It never needs clang-tidy.exe.
#>
param(
    [string]$BaseSha = ''
)

$ErrorActionPreference = 'Stop'
if ($PSVersionTable.PSVersion.Major -lt 7) {
    throw "clang-tidy-changed requires PowerShell 7+ (found $($PSVersionTable.PSVersion))."
}

$tempDir = if ($env:RUNNER_TEMP) { $env:RUNNER_TEMP } else { [System.IO.Path]::GetTempPath() }

# --- Classification tables (all comparisons case-insensitive) ---------------

# Extensions that force full mode wherever they appear (headers).
$script:HeaderExtensions = @('.h', '.hpp', '.hxx', '.hh', '.inl', '.ipp', '.inc')

# File names that force full mode at any depth.
$script:BuildFileNames = @(
    'CMakeLists.txt', 'CMakePresets.json', 'vcpkg.json',
    'vcpkg-configuration.json', '.gitmodules', '.clang-tidy', '_clang-tidy'
)

# C++ source extensions analysed in changed mode.
$script:CppExtensions = @('.c', '.cc', '.cpp', '.cxx')

# Extensions that are inert under engine/ and apps/ (docs, text, images,
# UI assets). Anything else under engine/ or apps/ forces full mode.
$script:InertExtensions = @(
    '.md', '.txt',
    '.png', '.jpg', '.jpeg', '.gif', '.svg', '.webp', '.ico', '.bmp',
    '.html', '.htm', '.css', '.js', '.mjs'
)

# --- TEMPORARY PROOF OVERRIDE (revert after Instinct reviews the proof log) ---
# Forces changed mode on exactly these two files AFTER the natural diff
# path has run and printed its diagnostics, so the proof run shows the
# natural full-mode decision first and the override second.
$script:ProofOverrideFiles = @(
    'engine/qcore-base/src/config.cpp',
    'engine/qcore-base/src/version.cpp'
)

# --- Helpers -----------------------------------------------------------------

function Invoke-GitRaw {
    <#
    .SYNOPSIS
        Runs git and returns its raw stdout bytes, stderr text, and exit code.
        NUL bytes in stdout survive (the PowerShell pipeline would strip them).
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

function Join-NulBytes {
    param([string[]]$Paths)
    $chunks = [System.Collections.Generic.List[byte]]::new()
    foreach ($p in $Paths) {
        $chunks.AddRange([System.Text.Encoding]::UTF8.GetBytes($p))
        $chunks.Add(0)
    }
    return $chunks.ToArray()
}

function Test-HasControlChar {
    <#
    .SYNOPSIS
        True when a path contains a control character (< 0x20 or 0x7f).
        Such a path must never be printed raw: a newline in it could
        inject lines into GITHUB_OUTPUT or workflow commands.
    #>
    param([string]$Path)
    foreach ($ch in $Path.ToCharArray()) {
        $code = [int]$ch
        if ($code -lt 0x20 -or $code -eq 0x7f) { return $true }
    }
    return $false
}

function ConvertTo-SafeDisplay {
    <#
    .SYNOPSIS
        Returns a path safe to print in logs, outputs, and summaries:
        paths with control characters become a fixed placeholder.
    #>
    param([string]$Path)
    if (Test-HasControlChar $Path) { return '<path with control characters>' }
    return $Path
}

function Write-StepOutput {
    param([string]$Name, [string]$Value)
    # GITHUB_OUTPUT is a line-based key=value file: strip CR/LF so a
    # value can never span lines or inject extra outputs.
    $clean = $Value.Replace("`r", '').Replace("`n", '')
    if ($env:GITHUB_OUTPUT) {
        Add-Content -Path $env:GITHUB_OUTPUT -Value "$Name=$clean" -Encoding utf8NoBOM
    } else {
        Write-Output "::output::$Name=$clean"
    }
}

function Write-JobSummary {
    param([string]$Text)
    if ($env:GITHUB_STEP_SUMMARY) {
        Add-Content -Path $env:GITHUB_STEP_SUMMARY -Value $Text -Encoding utf8NoBOM
    } else {
        Write-Output $Text
    }
}

function Test-FileExists {
    <#
    .SYNOPSIS
        True when a repo-relative path exists as a file. Uses
        [System.IO.File]::Exists instead of Test-Path: Test-Path parses
        "::" in a path as provider-qualified syntax and returns False
        for a real file whose name contains "::".
    #>
    param([string]$Path)
    $full = if ([System.IO.Path]::IsPathRooted($Path)) { $Path } else {
        [System.IO.Path]::Combine((Get-Location).Path, $Path)
    }
    return [System.IO.File]::Exists($full)
}

function Test-IsFallbackTrigger {
    param([string]$Path)
    $fileName = [System.IO.Path]::GetFileName($Path)
    $ext = [System.IO.Path]::GetExtension($Path)
    # Headers (any depth).
    if ($script:HeaderExtensions -contains $ext) { return $true }
    # Build files (any depth, by name).
    if ($script:BuildFileNames -contains $fileName) { return $true }
    # CMake scripts.
    if ($ext -eq '.cmake') { return $true }
    if ($Path.StartsWith('cmake/', [System.StringComparison]::OrdinalIgnoreCase)) { return $true }
    # Anything under .github/.
    if ($Path.StartsWith('.github/', [System.StringComparison]::OrdinalIgnoreCase)) { return $true }
    # The vcpkg submodule pointer (a change to third_party/vcpkg itself).
    if ($Path -eq 'third_party/vcpkg' -or
        $Path.StartsWith('third_party/vcpkg/', [System.StringComparison]::OrdinalIgnoreCase)) {
        return $true
    }
    # Fail-safe default under engine/ and apps/: only known inert types
    # and C++ sources may change without forcing full. (C++ sources are
    # exempt on purpose: they are what changed mode analyses. Without
    # the exemption every .cpp change under engine/ would force full and
    # changed mode could never trigger. The exemption covers only files
    # that still exist: a DELETED C++ source under engine/ or apps/
    # still forces full — removing a translation unit is a structural
    # change the full check must verify.)
    if ($Path.StartsWith('engine/', [System.StringComparison]::OrdinalIgnoreCase) -or
        $Path.StartsWith('apps/', [System.StringComparison]::OrdinalIgnoreCase)) {
        $isCpp = $script:CppExtensions -contains $ext
        $exists = Test-FileExists $Path
        if (($script:InertExtensions -notcontains $ext) -and
            (-not ($isCpp -and $exists))) { return $true }
    }
    return $false
}

function Test-IsCppSource {
    param([string]$Path)
    return $script:CppExtensions -contains [System.IO.Path]::GetExtension($Path)
}

# --- Decision ----------------------------------------------------------------

$mode = 'full'
$count = 0
$reason = ''
$filesPath = ''
$changedCpp = @()
$triggers = @()
$displayTriggers = @()
$eventName = $env:GITHUB_EVENT_NAME

if ($eventName -ne 'pull_request') {
    $reason = "Event '$eventName' always runs the full check."
} elseif ($BaseSha -notmatch '^[0-9a-f]{40}$') {
    Write-Output '::warning::clang-tidy: base SHA is missing or not a 40-char lowercase hex SHA; falling back to full mode.'
    $reason = 'Base SHA missing or invalid; fell back to full mode.'
} else {
    # The tidy job checks out with fetch-depth: 0 (full history), so the
    # base commit must already be present locally. A shallow checkout
    # (depth 1) cannot compute merge-base and lands here: cat-file fails
    # and the run falls back to full instead of analysing a wrong diff.
    $cat = Invoke-GitRaw @('cat-file', '-e', "${BaseSha}^{commit}")
    if ($cat.ExitCode -ne 0) {
        Write-Output "::warning::clang-tidy: base commit $BaseSha is not present in this checkout (shallow clone?); falling back to full mode."
        $reason = 'Base commit not present in the checkout; fell back to full mode.'
    } else {
        $mb = Invoke-GitRaw @('merge-base', $BaseSha, 'HEAD')
        if ($mb.ExitCode -ne 0) {
            Write-Output '::warning::clang-tidy: git merge-base failed; falling back to full mode.'
            $reason = 'Could not compute merge-base; fell back to full mode.'
        } else {
            $mergeBase = [System.Text.Encoding]::UTF8.GetString($mb.StdoutBytes).Trim()
            # --no-renames: a rename shows as delete + add, so the added
            # path is analysed as a changed file and the deleted path
            # stays visible to the fallback check below. ACMRDT includes
            # type changes (T), which are identified by the second diff.
            $diff = Invoke-GitRaw @(
                'diff', '--no-renames', '--name-only', '--diff-filter=ACMRDT',
                '-z', $mergeBase, 'HEAD'
            )
            if ($diff.ExitCode -ne 0) {
                Write-Output '::warning::clang-tidy: git diff failed; falling back to full mode.'
                $reason = 'Could not compute the changed-files diff; fell back to full mode.'
            } else {
                $changed = Split-NulBytes $diff.StdoutBytes
                # Filename safety: a path containing a control character
                # (e.g. a newline) could inject lines into GITHUB_OUTPUT
                # or workflow commands. Any such path forces full mode
                # with a fixed reason; the raw path is never printed.
                $hasControl = @($changed | Where-Object { Test-HasControlChar $_ }).Count -gt 0
                if ($hasControl) {
                    $reason = 'Full fallback triggered by a changed path containing control characters.'
                    $displayTriggers = @('<path with control characters>')
                } else {
                    # Type changes (file <-> symlink <-> submodule) are
                    # structural: force full. The ACMRDT diff above makes
                    # them visible; this second diff identifies them.
                    $tdiff = Invoke-GitRaw @(
                        'diff', '--no-renames', '--name-only', '--diff-filter=T',
                        '-z', $mergeBase, 'HEAD'
                    )
                    if ($tdiff.ExitCode -ne 0) {
                        Write-Output '::warning::clang-tidy: git diff for type changes failed; falling back to full mode.'
                        $reason = 'Could not check for type changes; fell back to full mode.'
                    } else {
                        $typeChanged = @(Split-NulBytes $tdiff.StdoutBytes)
                        if ($typeChanged.Count -gt 0) {
                            $shown = ConvertTo-SafeDisplay $typeChanged[0]
                            if ($typeChanged.Count -gt 1) { $shown += " (+$($typeChanged.Count - 1) more)" }
                            $reason = "Full fallback triggered by a type change: $shown"
                            $displayTriggers = @($typeChanged | ForEach-Object { ConvertTo-SafeDisplay $_ })
                        } else {
                            $triggers = @($changed | Where-Object { Test-IsFallbackTrigger $_ })
                            if ($triggers.Count -gt 0) {
                                $shown = ConvertTo-SafeDisplay $triggers[0]
                                if ($triggers.Count -gt 1) { $shown += " (+$($triggers.Count - 1) more)" }
                                $reason = "Full fallback triggered by: $shown"
                                $displayTriggers = @($triggers | ForEach-Object { ConvertTo-SafeDisplay $_ })
                            } else {
                                # Deleted files are in the ACMRDT list but do
                                # not exist on disk; they must never reach
                                # run.ps1.
                                $changedCpp = @(
                                    $changed |
                                        Where-Object { Test-IsCppSource $_ } |
                                        Where-Object { Test-FileExists $_ }
                                )
                                if ($changedCpp.Count -gt 0) {
                                    $mode = 'changed'
                                    $count = $changedCpp.Count
                                    $reason = "$count C++ source file(s) changed; no fallback trigger."
                                    $filesPath = Join-Path $tempDir 'qassimz-tidy-changed-files.bin'
                                    [System.IO.File]::WriteAllBytes($filesPath, (Join-NulBytes $changedCpp))
                                } else {
                                    $mode = 'skip'
                                    $reason = 'No C++ sources changed and no fallback trigger.'
                                    Write-Output '::notice::clang-tidy: no C++ files changed and no fallback trigger; the job succeeds without analysing anything.'
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}

# --- TEMPORARY PROOF OVERRIDE (revert after Instinct reviews the proof log) ---
# The natural decision above is printed first, exactly as computed; only
# then does the override force changed mode on the two proof files.
$shallowResult = Invoke-GitRaw @('rev-parse', '--is-shallow-repository')
$isShallow = if ($shallowResult.ExitCode -eq 0) {
    [System.Text.Encoding]::UTF8.GetString($shallowResult.StdoutBytes).Trim()
} else { '<unavailable>' }
Write-Output "PROOF: is-shallow=$isShallow"
$proofMergeBase = if ($mergeBase) { $mergeBase } else { '<unavailable>' }
Write-Output "PROOF: merge-base=$proofMergeBase"
Write-Output 'PROOF: changed files (natural diff):'
if ($changed) {
    foreach ($p in $changed) { Write-Output "PROOF:   $(ConvertTo-SafeDisplay $p)" }
} else {
    Write-Output 'PROOF:   <none computed>'
}
Write-Output "PROOF: natural mode=$mode reason=$reason"
$changedCpp = @($script:ProofOverrideFiles)
$count = $changedCpp.Count
$mode = 'changed'
$filesPath = Join-Path $tempDir 'qassimz-tidy-changed-files.bin'
[System.IO.File]::WriteAllBytes($filesPath, (Join-NulBytes $changedCpp))
$reason = 'PROOF override: forced changed mode on config.cpp + version.cpp (temporary; reverted after review).'
Write-Output "PROOF: override applied: mode=changed count=$count files=$($changedCpp -join ', ')"

# --- Outputs and summary (every run) -----------------------------------------

Write-StepOutput 'mode' $mode
Write-StepOutput 'count' "$count"
Write-StepOutput 'reason' $reason
Write-StepOutput 'files-path' $filesPath

$summary = "### clang-tidy mode: ``$mode```n`n$reason"
if ($mode -eq 'changed') {
    $summary += "`n`nChanged C++ files ($count):`n"
    $summary += ($changedCpp | ForEach-Object { "- ``$(ConvertTo-SafeDisplay $_)``" }) -join "`n"
} elseif ($mode -eq 'full' -and $displayTriggers.Count -gt 0) {
    $summary += "`n`nFallback triggers:`n"
    $summary += ($displayTriggers | ForEach-Object { "- ``$_``" }) -join "`n"
}
Write-JobSummary $summary
Write-Output "clang-tidy mode=$mode count=$count reason=$reason"
