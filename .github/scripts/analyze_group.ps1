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

# --- Test discovery helpers ----------------------------------------------------
# ctest --show-only can report an empty command for tests whose target
# file does not exist yet (unbuilt in this shard), while the generated
# CTestTestfile.cmake files always carry the full registered command.
# Matching therefore falls back to those files, and tests that match no
# exe target at all are assigned deterministically with their build
# prerequisites built first (never skipped).
function Get-CtestTests {
    $showText = & ctest --test-dir $BuildDir --show-only=json-v1 | Out-String
    if ($LASTEXITCODE -ne 0) { throw "ctest --show-only=json-v1 failed with exit code $LASTEXITCODE." }
    $show = $showText | ConvertFrom-Json
    $list = @($show.tests)
    if ($list.Count -eq 0) { throw 'ctest reported no tests.' }
    return $list
}

function Get-CtestFileCommands {
    $map = @{}
    $files = @(Get-ChildItem -LiteralPath $buildDirAbs -Filter 'CTestTestfile.cmake' -Recurse -File -ErrorAction SilentlyContinue)
    $files += @(Get-ChildItem -LiteralPath $buildDirAbs -Filter '*_tests.cmake' -Recurse -File -ErrorAction SilentlyContinue)
    foreach ($file in $files) {
        foreach ($line in (Get-Content -LiteralPath $file.FullName)) {
            if ($line -notmatch 'add_test\(\s*(?:NAME\s+)?"?([^"\s\)]+)"?\s+(.*)$') { continue }
            $testName = $Matches[1]
            $rest = $Matches[2].Trim()
            if ($rest.EndsWith(')')) { $rest = $rest.Substring(0, $rest.Length - 1).Trim() }
            if ($rest.StartsWith('COMMAND ')) { $rest = $rest.Substring('COMMAND '.Length).Trim() }
            $tokens = [System.Collections.Generic.List[string]]::new()
            foreach ($m in [regex]::Matches($rest, '"((?:\\.|[^"\\])*)"|(\S+)')) {
                if ($m.Groups[1].Success) { $tokens.Add($m.Groups[1].Value.Replace('\"', '"').Replace('\\', '\')) }
                else { $tokens.Add($m.Groups[2].Value) }
            }
            if ($tokens.Count -gt 0) { $map[$testName] = $tokens.ToArray() }
        }
    }
    return $map
}

function Get-ExeForCommand([string[]]$Command, [string]$TestName) {
    $cmd0 = ''
    if ($Command.Count -gt 0) { $cmd0 = ([string]$Command[0] -replace '\\', '/') }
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
    if ($Command.Count -gt 0) {
        $joined = (($Command | ForEach-Object { [string]$_ }) -join ' ') -replace '\\', '/'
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
    if ($TestName.EndsWith('_NOT_BUILT', [System.StringComparison]::OrdinalIgnoreCase)) {
        $stem = $TestName.Substring(0, $TestName.Length - '_NOT_BUILT'.Length)
        foreach ($exe in $exeArr) {
            $base = Get-TargetBaseName $exe
            $exeStem = $base.Substring(0, $base.Length - 4)
            if ($exeStem.Equals($stem, [System.StringComparison]::OrdinalIgnoreCase)) { return $exe }
        }
    }
    return $null
}

function Get-TestCommandTokens($Test, $FileCommands) {
    $tokens = [System.Collections.Generic.List[string]]::new()
    if ($Test.PSObject.Properties['command'] -and $null -ne $Test.command) {
        foreach ($c in @($Test.command)) { $tokens.Add([string]$c) }
    }
    if ($FileCommands.ContainsKey([string]$Test.name)) {
        foreach ($c in @($FileCommands[[string]$Test.name])) { $tokens.Add([string]$c) }
    }
    return $tokens.ToArray()
}

function Get-TestExe($Test, $FileCommands) {
    $jsonCommand = @()
    if ($Test.PSObject.Properties['command'] -and $null -ne $Test.command) { $jsonCommand = @($Test.command | ForEach-Object { [string]$_ }) }
    $exe = Get-ExeForCommand $jsonCommand ([string]$Test.name)
    if ($null -ne $exe) { return $exe }
    if ($FileCommands.ContainsKey([string]$Test.name)) {
        return Get-ExeForCommand @($FileCommands[[string]$Test.name]) ([string]$Test.name)
    }
    return $null
}

function Get-TestWorkingDirectory($Test) {
    if ($Test.PSObject.Properties['properties'] -and $null -ne $Test.properties) {
        foreach ($prop in @($Test.properties)) {
            if ([string]$prop.name -eq 'WORKING_DIRECTORY') { return [string]$prop.value }
        }
    }
    return ''
}

function Get-PrerequisiteTargets([string[]]$Tokens, [string]$WorkingDirectory) {
    $found = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::OrdinalIgnoreCase)
    $candidates = [System.Collections.Generic.List[string]]::new()
    foreach ($tok in $Tokens) { $candidates.Add($tok) }
    if ($WorkingDirectory.Length -gt 0) { $candidates.Add($WorkingDirectory) }
    foreach ($raw in $candidates) {
        $value = $raw.Trim().Trim('"')
        $eq = $value.LastIndexOf('=')
        if ($eq -ge 0 -and $value.StartsWith('-')) { $value = $value.Substring($eq + 1) }
        $norm = ConvertTo-NormalizedTarget $value
        if ($targetSet.Contains($norm)) { [void]$found.Add($norm); continue }
        $base = Get-TargetBaseName $norm
        if ($base -match '\.(exe|dll|lib)$') {
            foreach ($t in $targetSet) {
                if ((Get-TargetBaseName $t).Equals($base, [System.StringComparison]::OrdinalIgnoreCase)) { [void]$found.Add($t) }
            }
        }
    }
    return @($found)
}

function Get-UnmatchedAssignment($Tests, $FileCommands) {
    $unmatched = [System.Collections.Generic.List[string]]::new()
    foreach ($test in $Tests) {
        if ($null -eq (Get-TestExe $test $FileCommands)) { $unmatched.Add([string]$test.name) }
    }
    $names = $unmatched.ToArray()
    [Array]::Sort($names, [System.StringComparer]::Ordinal)
    $assignment = @{}
    for ($i = 0; $i -lt $names.Count; $i++) { $assignment[$names[$i]] = $i % $GroupCount }
    return @{ Names = $names; Assignment = $assignment }
}

# --- Assign unmatched tests and collect their prerequisites --------------------
$fileCommands = Get-CtestFileCommands
$preTests = Get-CtestTests
$preUnmatched = Get-UnmatchedAssignment $preTests $fileCommands
Write-Output "analyze group ${Group}: parsed $($fileCommands.Count) CTestTestfile commands"
Write-Output "analyze group ${Group}: $($preUnmatched.Names.Count) tests match no exe target; assigned deterministically by sorted name index modulo $GroupCount"
foreach ($name in $preUnmatched.Names) { Write-Output "  unmatched: $name -> group $($preUnmatched.Assignment[$name])" }
$prereqTargets = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::OrdinalIgnoreCase)
foreach ($test in $preTests) {
    $name = [string]$test.name
    if (-not $preUnmatched.Assignment.ContainsKey($name)) { continue }
    $tokens = Get-TestCommandTokens $test $fileCommands
    $targets = @(Get-PrerequisiteTargets $tokens (Get-TestWorkingDirectory $test))
    $targets = @($targets | Where-Object { -not [string]::IsNullOrWhiteSpace($_) })
    if ($targets.Count -eq 0) { Write-Output "  prerequisites for ${name}: (none)" }
    else { Write-Output "  prerequisites for ${name}: $($targets -join ', ')" }
    if ($preUnmatched.Assignment[$name] -eq $Group) { foreach ($t in $targets) { [void]$prereqTargets.Add($t) } }
}

# --- Build this group ----------------------------------------------------------
$buildTargets = [System.Collections.Generic.List[string]]::new()
foreach ($exe in $groups[$Group]) { $buildTargets.Add($exe) }
if ($Group -eq 0) { foreach ($obj in $orphans) { $buildTargets.Add($obj) } }
foreach ($t in $prereqTargets) { if (-not $buildTargets.Contains($t)) { $buildTargets.Add($t) } }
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
$fileCommands = Get-CtestFileCommands
$tests = Get-CtestTests
$postUnmatched = Get-UnmatchedAssignment $tests $fileCommands
$assignedNames = [System.Collections.Generic.List[string]]::new()
$perGroupNames = @()
for ($g = 0; $g -lt $GroupCount; $g++) { $perGroupNames += , ([System.Collections.Generic.List[string]]::new()) }
foreach ($test in $tests) {
    $exe = Get-TestExe $test $fileCommands
    if ($null -ne $exe) { $testGroup = $groupOf[$exe] }
    else { $testGroup = $postUnmatched.Assignment[[string]$test.name] }
    $perGroupNames[$testGroup].Add([string]$test.name)
    if ($testGroup -eq $Group) { $assignedNames.Add([string]$test.name) }
}
$allAssigned = @($perGroupNames | ForEach-Object { $_ })
$unionSet = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::OrdinalIgnoreCase)
foreach ($n in $allAssigned) { [void]$unionSet.Add($n) }
$fullSet = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::OrdinalIgnoreCase)
foreach ($test in $tests) { [void]$fullSet.Add([string]$test.name) }
if ($allAssigned.Count -ne $tests.Count -or $unionSet.Count -ne $tests.Count) {
    throw "Test assignment is not total and disjoint: $($allAssigned.Count) assignments, $($unionSet.Count) unique, $($tests.Count) tests in full ctest list."
}
foreach ($n in $fullSet) { if (-not $unionSet.Contains($n)) { throw "Test assignment union is missing test: $n" } }
$perGroupCounts = @($perGroupNames | ForEach-Object { $_.Count })
$assignedCount = $assignedNames.Count
Write-Output "analyze assignment OK: union $($unionSet.Count) tests across $GroupCount groups; full ctest list $($tests.Count) tests (per-group totals: $($perGroupCounts -join ', '))"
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
