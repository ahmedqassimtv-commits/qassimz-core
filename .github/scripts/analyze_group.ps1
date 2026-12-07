# Self-contained MSVC /analyze shard: builds one deterministic group of
# executable targets (with /analyze), runs only that group's tests, and
# writes a per-group junit file. Every group job recomputes the same
# partition from the ninja graph and asserts that the groups are disjoint
# and complete and that every object target is covered, so no object or
# test can be silently skipped. The count gate runs later, aggregated
# from all groups' junit files (see merge_junit.py).
#
# Object closures come from recursive `ninja -t query` traversal:
# `ninja -t deps <exe>` only reports depfile (header) dependencies and
# `ninja -t targets <exe>` is not a valid tool mode, while `query` lists
# the real build-graph inputs of each target.
param(
    [Parameter(Mandatory = $true)][int]$Group,
    [Parameter(Mandatory = $true)][int]$GroupCount,
    [Parameter(Mandatory = $true)][string]$BuildDir
)

$ErrorActionPreference = 'Stop'
if ($PSVersionTable.PSVersion.Major -lt 7) { throw 'analyze_group.ps1 requires PowerShell 7.' }
if ($GroupCount -lt 1) { throw "GroupCount must be at least 1 (got $GroupCount)." }
if ($Group -lt 0 -or $Group -ge $GroupCount) { throw "Group $Group is outside 0..$($GroupCount - 1)." }
if (-not (Test-Path -LiteralPath $BuildDir -PathType Container)) { throw "Build directory not found: $BuildDir" }
$buildDirAbs = (Resolve-Path -LiteralPath $BuildDir).Path
$buildDirNorm = ($buildDirAbs -replace '\\', '/').TrimEnd('/')

function ConvertTo-NormalizedTarget([string]$Target) {
    $t = ($Target -replace '\\', '/').Trim()
    if ($t.StartsWith($buildDirNorm + '/', [System.StringComparison]::OrdinalIgnoreCase)) {
        $t = $t.Substring($buildDirNorm.Length + 1)
    }
    return $t
}

function Get-TargetBaseName([string]$Target) {
    $idx = $Target.LastIndexOf('/')
    if ($idx -ge 0) { return $Target.Substring($idx + 1) }
    return $Target
}

# --- Enumerate targets -------------------------------------------------------
$targetLines = & ninja -C $BuildDir -t targets all
if ($LASTEXITCODE -ne 0) { throw "ninja -t targets all failed with exit code $LASTEXITCODE." }
$targetSet = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::OrdinalIgnoreCase)
$exeTargets = [System.Collections.Generic.List[string]]::new()
$objTargets = [System.Collections.Generic.List[string]]::new()
foreach ($line in $targetLines) {
    $idx = $line.LastIndexOf(': ')
    if ($idx -lt 0) { continue }
    $target = ConvertTo-NormalizedTarget $line.Substring(0, $idx)
    if (-not $targetSet.Add($target)) { continue }
    if ($target.EndsWith('.exe', [System.StringComparison]::OrdinalIgnoreCase) -and $target -notmatch '(^|/)CMakeFiles/') {
        $exeTargets.Add($target)
    }
    if ($target.EndsWith('.obj', [System.StringComparison]::OrdinalIgnoreCase)) {
        $objTargets.Add($target)
    }
}
if ($exeTargets.Count -eq 0) { throw "No executable (.exe) targets found in $BuildDir." }
if ($objTargets.Count -eq 0) { throw "No object (.obj) targets found in $BuildDir." }
$exeArr = $exeTargets.ToArray()
[Array]::Sort($exeArr, [System.StringComparer]::Ordinal)
$objArr = $objTargets.ToArray()
[Array]::Sort($objArr, [System.StringComparer]::Ordinal)

# --- Object closures via recursive ninja query -------------------------------
$queryCache = @{}
function Get-QueryInputs([string]$Target) {
    if ($queryCache.ContainsKey($Target)) { return $queryCache[$Target] }
    $lines = & ninja -C $BuildDir -t query $Target
    if ($LASTEXITCODE -ne 0) { throw "ninja -t query $Target failed with exit code $LASTEXITCODE." }
    $inputs = [System.Collections.Generic.List[string]]::new()
    $inInputs = $false
    foreach ($line in $lines) {
        $s = $line.Trim()
        if ($s.StartsWith('input:')) { $inInputs = $true; continue }
        if ($s.StartsWith('outputs:')) { $inInputs = $false; continue }
        if (-not $inInputs -or $s.Length -eq 0) { continue }
        if ($s.StartsWith('||')) { continue }
        if ($s.StartsWith('|')) { $s = $s.Substring(1).Trim() }
        $inputs.Add((ConvertTo-NormalizedTarget $s))
    }
    $result = $inputs.ToArray()
    $queryCache[$Target] = $result
    return $result
}

function Get-ObjectClosure([string]$Exe) {
    $closure = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::OrdinalIgnoreCase)
    $visited = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::OrdinalIgnoreCase)
    $stack = [System.Collections.Generic.Stack[string]]::new()
    $stack.Push($Exe)
    while ($stack.Count -gt 0) {
        $current = $stack.Pop()
        if (-not $visited.Add($current)) { continue }
        foreach ($input in (Get-QueryInputs $current)) {
            if ($input.EndsWith('.obj', [System.StringComparison]::OrdinalIgnoreCase)) {
                [void]$closure.Add($input)
            } elseif ($targetSet.Contains($input)) {
                $stack.Push($input)
            }
        }
    }
    return $closure
}

$closures = @{}
foreach ($exe in $exeArr) { $closures[$exe] = Get-ObjectClosure $exe }

# --- Deterministic LPT partition ---------------------------------------------
$ordered = @($exeArr | ForEach-Object { [PSCustomObject]@{ Name = $_; Count = $closures[$_].Count } } |
    Sort-Object -Property @{ Expression = 'Count'; Descending = $true }, @{ Expression = 'Name'; Descending = $false })
$groups = @()
$weights = @()
for ($g = 0; $g -lt $GroupCount; $g++) { $groups += , ([System.Collections.Generic.List[string]]::new()); $weights += 0 }
foreach ($item in $ordered) {
    $best = 0
    for ($g = 1; $g -lt $GroupCount; $g++) { if ($weights[$g] -lt $weights[$best]) { $best = $g } }
    $groups[$best].Add($item.Name)
    $weights[$best] += $item.Count
}
$flat = @($groups | ForEach-Object { $_ })
$flatSet = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::OrdinalIgnoreCase)
foreach ($exe in $flat) { [void]$flatSet.Add($exe) }
if ($flat.Count -ne $exeArr.Count -or $flatSet.Count -ne $exeArr.Count) {
    throw "Partition is not disjoint and complete: $($flat.Count) assignments, $($flatSet.Count) unique, $($exeArr.Count) exe targets."
}
foreach ($exe in $exeArr) { if (-not $flatSet.Contains($exe)) { throw "Partition is missing exe target: $exe" } }
for ($g = 0; $g -lt $GroupCount; $g++) {
    $names = $groups[$g].ToArray()
    [Array]::Sort($names, [System.StringComparer]::Ordinal)
    Write-Output "analyze group ${g}: $($names.Count) exe targets, $($weights[$g]) closure objects"
    foreach ($name in $names) { Write-Output "  $name ($($closures[$name].Count) objects)" }
}
$groupOf = @{}
for ($g = 0; $g -lt $GroupCount; $g++) { foreach ($exe in $groups[$g]) { $groupOf[$exe] = $g } }

# --- Object coverage: closures plus orphans must cover every .obj ------------
$union = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::OrdinalIgnoreCase)
foreach ($exe in $exeArr) { foreach ($obj in $closures[$exe]) { [void]$union.Add($obj) } }
$orphans = @($objArr | Where-Object { -not $union.Contains($_) })
$covered = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::OrdinalIgnoreCase)
foreach ($obj in $union) { [void]$covered.Add($obj) }
foreach ($obj in $orphans) { [void]$covered.Add($obj) }
foreach ($obj in $objArr) { if (-not $covered.Contains($obj)) { throw "Object coverage gap: $obj is in no exe closure and not an orphan." } }
if ($covered.Count -ne $objArr.Count) { throw "Object coverage mismatch: covered $($covered.Count) of $($objArr.Count) objects." }
Write-Output "analyze coverage OK: $($covered.Count)/$($objArr.Count) objects across $GroupCount groups"
Write-Output "orphan objects assigned to group 0: $($orphans.Count)"
foreach ($obj in $orphans) { Write-Output "  orphan: $obj" }

# --- Build this group ----------------------------------------------------------
$buildTargets = [System.Collections.Generic.List[string]]::new()
foreach ($exe in $groups[$Group]) { $buildTargets.Add($exe) }
if ($Group -eq 0) { foreach ($obj in $orphans) { $buildTargets.Add($obj) } }
if ($buildTargets.Count -eq 0) {
    Write-Output "analyze group ${Group}: no targets to build."
} else {
    $buildArr = $buildTargets.ToArray()
    [Array]::Sort($buildArr, [System.StringComparer]::Ordinal)
    Write-Output "analyze group ${Group}: building $($buildArr.Count) targets with ninja -k 0"
    & ninja -C $BuildDir -k 0 @buildArr
    if ($LASTEXITCODE -ne 0) { throw "ninja build for analyze group $Group failed with exit code $LASTEXITCODE." }
}

# --- Assign every ctest test to exactly one group ------------------------------
$showText = & ctest --test-dir $BuildDir --show-only=json-v1 | Out-String
if ($LASTEXITCODE -ne 0) { throw "ctest --show-only=json-v1 failed with exit code $LASTEXITCODE." }
$show = $showText | ConvertFrom-Json
$tests = @($show.tests)
if ($tests.Count -eq 0) { throw 'ctest reported no tests.' }

function Get-TestExe($Test) {
    $command = @()
    if ($Test.PSObject.Properties['command'] -and $null -ne $Test.command) { $command = @($Test.command) }
    $cmd0 = ''
    if ($command.Count -gt 0) { $cmd0 = ([string]$command[0] -replace '\\', '/') }
    if ($cmd0.Length -gt 0) {
        $cmd0Base = Get-TargetBaseName $cmd0
        $best = $null
        foreach ($exe in $exeArr) {
            if ($cmd0.Equals($exe, [System.StringComparison]::OrdinalIgnoreCase) -or
                $cmd0.EndsWith('/' + $exe, [System.StringComparison]::OrdinalIgnoreCase) -or
                $cmd0Base.Equals((Get-TargetBaseName $exe), [System.StringComparison]::OrdinalIgnoreCase)) {
                if ($null -eq $best -or $exe.Length -gt $best.Length) { $best = $exe }
            }
        }
        if ($null -ne $best) { return $best }
    }
    if ($command.Count -gt 0) {
        $joined = (($command | ForEach-Object { [string]$_ }) -join ' ') -replace '\\', '/'
        $best = $null
        $bestNeedle = 0
        foreach ($exe in $exeArr) {
            $base = Get-TargetBaseName $exe
            $stem = $base.Substring(0, $base.Length - 4)
            foreach ($needle in @($base, $stem)) {
                $pattern = '(?<![A-Za-z0-9_-])' + [regex]::Escape($needle) + '(?![A-Za-z0-9_-])'
                if ($joined -match $pattern -and $needle.Length -gt $bestNeedle) { $best = $exe; $bestNeedle = $needle.Length }
            }
        }
        if ($null -ne $best) { return $best }
    }
    $name = [string]$Test.name
    if ($name.EndsWith('_NOT_BUILT', [System.StringComparison]::OrdinalIgnoreCase)) {
        $stem = $name.Substring(0, $name.Length - '_NOT_BUILT'.Length)
        foreach ($exe in $exeArr) {
            $base = Get-TargetBaseName $exe
            $exeStem = $base.Substring(0, $base.Length - 4)
            if ($exeStem.Equals($stem, [System.StringComparison]::OrdinalIgnoreCase)) { return $exe }
        }
    }
    return $null
}

$assignedNames = [System.Collections.Generic.List[string]]::new()
$perGroupCounts = @()
for ($g = 0; $g -lt $GroupCount; $g++) { $perGroupCounts += 0 }
$unassigned = [System.Collections.Generic.List[string]]::new()
foreach ($test in $tests) {
    $exe = Get-TestExe $test
    if ($null -eq $exe) {
        $cmdText = ''
        if ($test.PSObject.Properties['command'] -and $null -ne $test.command) { $cmdText = (@($test.command) -join ' ') }
        $unassigned.Add("$($test.name) [$cmdText]")
        continue
    }
    $perGroupCounts[$groupOf[$exe]]++
    if ($groupOf[$exe] -eq $Group) { $assignedNames.Add([string]$test.name) }
}
if ($unassigned.Count -gt 0) {
    throw "Tests matching no exe target (refusing to skip any test): $($unassigned -join '; ')"
}
$assignedCount = $assignedNames.Count
Write-Output "analyze group ${Group}: assigned $assignedCount of $($tests.Count) tests (per-group assigned: $($perGroupCounts -join ', '))"

# --- Run this group's tests ----------------------------------------------------
$junitName = "junit-analyze-group-$Group.xml"
$junitPath = Join-Path $buildDirAbs $junitName
$ranCount = 0
if ($assignedCount -eq 0) {
    $empty = "<?xml version=`"1.0`" encoding=`"UTF-8`"?>`n<testsuites><testsuite name=`"analyze-group-$Group`" tests=`"0`" failures=`"0`" errors=`"0`" skipped=`"0`"></testsuite></testsuites>`n"
    Set-Content -LiteralPath $junitPath -Value $empty -Encoding utf8 -NoNewline
    Write-Output "analyze group ${Group}: no assigned tests; wrote empty junit file."
} else {
    $escaped = @($assignedNames | ForEach-Object { [regex]::Escape($_) })
    $regex = '^(' + ($escaped -join '|') + ')$'
    & ctest --preset windows-msvc-analyze -R $regex --output-on-failure --output-junit $junitPath
    $ctestExit = $LASTEXITCODE
    if (-not (Test-Path -LiteralPath $junitPath -PathType Leaf)) { throw "ctest did not write junit file: $junitPath" }
    $junit = [xml](Get-Content -LiteralPath $junitPath -Raw)
    $ranCount = $junit.GetElementsByTagName('testcase').Count
    Write-Output "analyze group ${Group}: assigned $assignedCount tests, ran $ranCount tests"
    if ($ranCount -ne $assignedCount) { throw "junit testcase count $ranCount does not match assigned test count $assignedCount for group $Group." }
    if ($ctestExit -ne 0) { throw "ctest for analyze group $Group failed with exit code $ctestExit." }
}

if ($env:GITHUB_OUTPUT) {
    Add-Content -LiteralPath $env:GITHUB_OUTPUT -Value "junit-path=$junitPath" -Encoding utf8
    Add-Content -LiteralPath $env:GITHUB_OUTPUT -Value "assigned-count=$assignedCount" -Encoding utf8
}
Write-Output "analyze group ${Group}: OK (assigned $assignedCount, ran $ranCount, junit $junitPath)"
