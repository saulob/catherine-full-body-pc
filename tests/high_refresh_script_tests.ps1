$ErrorActionPreference = 'Stop'

. (Join-Path $PSScriptRoot '..\tools\_common.ps1')
. (Join-Path $PSScriptRoot '..\tools\_high_refresh.ps1')
$tc = Resolve-Toolchain 'auto'
$env:PATH = "$($tc.Bin);$env:PATH"

$checks = 0
function Assert([bool]$Condition, [string]$Message) {
    $script:checks++
    if (-not $Condition) { throw "FAILED: $Message" }
}

$restatOnly = "ninja: Entering directory ``b'`n[0/2] Re-checking globbed directories...`n[1/2] Re-running CMake...`n"
Assert (@(Get-PendingBuildSteps $restatOnly).Count -eq 0) 'the globbed directory check and the CMake re-run are not stale binaries'
Assert (@(Get-PendingBuildSteps ($restatOnly + "[2/3] Building CXX object a.obj`n[3/3] Linking CXX executable bin\a.exe`n")).Count -eq 2) 'compile and link steps are stale'
Assert (@(Get-PendingBuildSteps "ninja: no work to do.`n").Count -eq 0) 'no work is not stale'


$pwsh = (Get-Process -Id $PID).Path
$started = Get-Date
$slow = Wait-Bounded (Start-Bounded $pwsh @('-NoProfile', '-NonInteractive', '-Command', 'Start-Sleep -Seconds 60') 2)
Assert ($slow.TimedOut -and $slow.Exit -eq -1 -and ((Get-Date) - $started).TotalSeconds -lt 20) 'a process over its limit is stopped'
$failing = Wait-Bounded (Start-Bounded $pwsh @('-NoProfile', '-NonInteractive', '-Command', "'visible compiler error'; exit 7") 30)
Assert (-not $failing.TimedOut -and $failing.Exit -eq 7 -and $failing.Text -match 'visible compiler error') 'the exit code and output of a failing process are kept'

$root = Join-Path ([IO.Path]::GetTempPath()) ("cfb-high-refresh-tests-" + [guid]::NewGuid().ToString('N'))
$tempRoot = [IO.Path]::GetFullPath([IO.Path]::GetTempPath())
$dir = [IO.Path]::GetFullPath($root)
if (-not $dir.StartsWith($tempRoot, [StringComparison]::OrdinalIgnoreCase) -or $dir.TrimEnd('\') -eq $tempRoot.TrimEnd('\')) { throw "Unsafe test folder $dir" }
New-Item -ItemType Directory -Path $dir | Out-Null
try {
    $ninja = @"
rule make
  command = cmd /c echo built> `$out
rule broken
  command = cmd /c echo error: simulated compile failure 1>&2 & exit 1
build good.out: make
build bad.out: broken
"@
    [IO.File]::WriteAllText((Join-Path $dir 'build.ninja'), ($ninja -replace "`r", '') + "`n")

    $dry = Invoke-Ninja $dir 1 @('good.out') $true 60
    Assert ($dry.Exit -eq 0 -and @(Get-PendingBuildSteps $dry.Text).Count -eq 1) 'an out-of-date target is pending before the build'
    $built = Invoke-Ninja $dir 1 @('good.out') $false 60
    Assert ($built.Exit -eq 0 -and (Test-Path -LiteralPath (Join-Path $dir 'good.out'))) 'the incremental build produces the target'
    $after = Invoke-Ninja $dir 1 @('good.out') $true 60
    Assert (@(Get-PendingBuildSteps $after.Text).Count -eq 0) 'nothing is pending after the build'
    $bad = Invoke-Ninja $dir 1 @('bad.out') $false 60
    Assert ($bad.Exit -ne 0 -and $bad.Text -match 'simulated compile failure') 'a failed build keeps the compiler error'

    $logRoot = Join-Path $dir 'logs'
    $first = New-HighRefreshLogDir $logRoot
    $second = New-HighRefreshLogDir $logRoot
    Assert ((Split-Path -Leaf $first) -eq 'run_001' -and (Split-Path -Leaf $second) -eq 'run_002') 'run logs are numbered one more than the highest'

    Assert ((Get-FailureReason @{ Exit = -1073741819; TimedOut = $false; Text = "MATRIX 30 patches PASS native x`n" }) -match '0xC0000005 access violation') 'an access violation is named'
    Assert ((Get-FailureReason @{ Exit = 1; TimedOut = $false; Text = "ok`nFAIL line 633: probe`nFAIL line 700: other`n" }) -match 'first failure: FAIL line 633') 'the first failing assertion is named'
    Assert ((Get-FailureReason @{ Exit = 1; TimedOut = $false; Text = "Traceback (most recent call last):`n  File x`nAssertionError: 90 Hz play counter`n" }) -match 'AssertionError: 90 Hz play counter') 'a Python exception is named'
    Assert ((Get-FailureReason @{ Exit = -1; TimedOut = $true; Text = '' }) -match 'timed out') 'a timeout is named'

$script:HrNativeTests = @()
function Get-UnicornPython { return $null }
function Get-MemoryUse { return $script:memory }
function Invoke-Ninja([string]$BuildDir, [int]$Jobs, [string[]]$Targets, [bool]$DryRun, [int]$Seconds = 1800) {
    $script:ninjaCalls += , @{ DryRun = $DryRun; Jobs = $Jobs; Targets = $Targets }
    $scenario = if ($DryRun) { $script:dryRun } else { $script:build }
    return $scenario
}
function New-HighRefreshLogDir { return $script:runLogs }
$script:runLogs = Join-Path $dir 'run-logs'
$null = New-Item -ItemType Directory -Path $script:runLogs
function Run([double]$Memory, $Build, $DryRun) {
    $script:memory = $Memory
    $script:build = $Build
    $script:dryRun = $DryRun
    $script:ninjaCalls = @()
    return (Invoke-HighRefresh 'unused' 2 $true 6>$null)
}
$clean = @{ Exit = 0; TimedOut = $false; Text = $restatOnly }
$goodBuild = @{ Exit = 0; TimedOut = $false; Text = 'built' }

foreach ($memory in 50, 85, 90.4, 99.9) {
    $code = Run $memory $goodBuild $clean
    Assert ($script:ninjaCalls.Count -eq 2 -and $script:ninjaCalls[0].Jobs -eq 2 -and -not $script:ninjaCalls[0].DryRun -and
            $script:ninjaCalls[0].Targets -contains 'cfb-game-timing-tests') "at $memory% RAM the build runs with the requested jobs"
    Assert ($script:ninjaCalls[1].DryRun) 'the build is followed by the staleness check'
    Assert ($code -eq 2) 'a validation that ran nothing is incomplete, never a pass, and RAM never sets the exit code'
}
$code = Run 50 @{ Exit = 1; TimedOut = $false; Text = 'error: undefined reference' } $clean
Assert ($code -eq 1 -and $script:ninjaCalls.Count -eq 1) 'a build failure stops the validation with exit 1'
$code = Run 50 @{ Exit = -1; TimedOut = $true; Text = '' } $clean
Assert ($code -eq 1) 'a build timeout is a failure'
$code = Run 50 $goodBuild @{ Exit = 0; TimedOut = $false; Text = ($restatOnly + "[2/3] Building CXX object a.obj`n") }
Assert ($code -eq 3) 'binaries still stale after the build are never run'
$code = Run 50 $goodBuild @{ Exit = 1; TimedOut = $false; Text = '' }
Assert ($code -eq 3) 'a failed staleness check is not a pass'

# A failed suite without rows of its own, such as the telemetry checks, never leaves a rate shown as passing.
$script:HrNativeTests = 'cfb-game-timing-tests', 'cfb-gameplay-probe-tests'
function Start-Bounded([string]$Exe, [string[]]$Arguments, [int]$Seconds) { return @{ Name = [IO.Path]::GetFileNameWithoutExtension($Exe) } }
function Wait-Bounded($Job) { return $script:suites[$Job.Name] }
function Matrix([string]$TimingFailure, [int]$ProbeExit) {
    $rows = foreach ($fps in $script:HrRates) {
        foreach ($category in $script:HrCategories.Keys) {
            $status = if ("$fps $category" -eq $TimingFailure) { 'FAIL' } else { 'PASS' }
            "MATRIX $fps $category $status unicorn check"
        }
    }
    $script:suites = @{
        'cfb-game-timing-tests' = @{ Exit = [int][bool]$TimingFailure; TimedOut = $false; Text = (@($rows) + 'MATRIX 0 refused PASS native x') -join "`n" }
        'cfb-gameplay-probe-tests' = @{ Exit = $ProbeExit; TimedOut = $false; Text = $(if ($ProbeExit) { 'FAIL line 1987: probe' } else { 'ok' }) }
    }
    $script:dryRun = $clean
    $script:build = $goodBuild
    $output = @(Invoke-HighRefresh 'unused' 2 $true 6>&1 3>$null)
    $text = @($output | ForEach-Object { "$_" })
    $table = @{}
    foreach ($entry in $text) {
        if ($entry -match '^(\d+)\s+\| ') { $table[[int]$Matches[1]] = @($entry -split '\|' | ForEach-Object { $_.Trim() }) }
    }
    return @{ Code = $output[-1]; Text = $text -join "`n"; Table = $table }
}
$telemetry = 1 + [array]::IndexOf(@($script:HrCategories.Keys), 'telemetry')
$dialog = 1 + [array]::IndexOf(@($script:HrCategories.Keys), 'dialog')

$passing = Matrix '' 0
Assert ($passing.Table.Count -eq $script:HrRates.Count -and $passing.Text -notmatch 'FAIL\*') 'passing suites leave no shared failure mark'
Assert (@($script:HrRates | Where-Object { $passing.Table[$_][$telemetry] -ne 'PASS' -or $passing.Table[$_][-1] -ne 'PASS' }).Count -eq 0) 'passing rates pass'

$broken = Matrix '' 1
Assert ($broken.Code -eq 1) 'a failed shared suite fails the validation'
foreach ($fps in $script:HrRates) {
    $cells = $broken.Table[$fps]
    Assert ($cells[$telemetry] -eq 'FAIL*' -and $cells[-1] -eq 'FAIL*') "$fps FPS does not pass while the telemetry suite fails"
    Assert (@($cells | Select-Object -Skip 1 | Where-Object { $_ -eq 'PASS' }).Count -eq $script:HrCategories.Count - 1) "$fps FPS keeps its other results"
}
Assert ($broken.Text -match 'FAIL\* shared by every FPS, not specific to one: cfb-gameplay-probe-tests failed \(exit 1\); first failure: FAIL line 1987') 'the shared suite and its cause are named'

$both = Matrix '90 dialog' 1
Assert ($both.Table[90][$dialog] -eq 'FAIL' -and $both.Table[90][-1] -eq 'FAIL' -and $both.Table[60][$dialog] -eq 'PASS' -and
        $both.Table[60][-1] -eq 'FAIL*') 'a failure of one rate stays on that rate'
Assert ($both.Text -notmatch 'not specific to one: cfb-game-timing-tests') 'a suite with a failing row of its own is not shared'

Write-Host "High refresh script: $checks checks, 0 failures"
} finally {
    if ($dir.StartsWith($tempRoot, [StringComparison]::OrdinalIgnoreCase) -and $dir.TrimEnd('\') -ne $tempRoot.TrimEnd('\') -and
        (Split-Path -Leaf $dir) -like 'cfb-high-refresh-tests-*' -and (Test-Path -LiteralPath $dir)) {
        Remove-Item -LiteralPath $dir -Recurse -Force
    }
}
