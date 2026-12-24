<#
.SYNOPSIS
  Checks tools\_validation.ps1 with simulated suites and a throwaway ninja project: logs written while a suite runs,
  every suite run after a failure, crash or timeout, stale programs blocked after a compile failure, interruption,
  extracted assertions, UTF-8, the progress percentage, the quiet default output and the exit code. No game is built or
  started; files only in a temporary folder of this run.
#>
$ErrorActionPreference = 'Stop'
$Root = Split-Path $PSScriptRoot -Parent
. (Join-Path $Root 'tools\_common.ps1')
. (Join-Path $Root 'tools\_high_refresh.ps1')
. (Join-Path $Root 'tools\_test_process.ps1')
$toolchain = Resolve-Toolchain 'auto'
$env:PATH = "$($toolchain.Bin);$env:PATH"

$checks = 0
$failures = 0
function Check([bool]$Condition, [string]$Text) {
    $script:checks++
    if (-not $Condition) { $script:failures++; Write-Host "FAIL $Text" }
}

$work = New-TestTempDirectory 'cfb-validation-tests' $Root
$PowerShell = (Get-Process -Id $PID).Path
$utf8 = New-Object Text.UTF8Encoding($false)

$prelude = @"
`$ErrorActionPreference = 'Stop'
foreach (`$name in '_common', '_high_refresh', '_test_process', '_validation') { . (Join-Path '$($Root -replace "'", "''")' "tools\`$name.ps1") }
`$pwsh = '$($PowerShell -replace "'", "''")'
`$logs = Join-Path '$($work.Path -replace "'", "''")' 'logs'
function Fake([string]`$name, [string]`$script, [int]`$seconds = 60) {
    `$null = Invoke-ValidationStep `$name 'Standard tests' `$pwsh @('-NoProfile', '-NonInteractive', '-Command', `$script) `$seconds
}
"@

function Start-Scenario([string]$Name, [string]$Body, [hashtable]$Environment = @{}) {
    $script = Join-Path $work.Path "$Name.ps1"
    [IO.File]::WriteAllText($script, "$prelude`r`n$Body", (New-Object Text.UTF8Encoding($true)))
    $info = New-Object System.Diagnostics.ProcessStartInfo
    $info.FileName = $PowerShell
    $info.Arguments = ConvertTo-TestArgumentString @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', $script)
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    $info.StandardOutputEncoding = $utf8
    foreach ($key in $Environment.Keys) { $info.EnvironmentVariables[$key] = $Environment[$key] }
    $process = [System.Diagnostics.Process]::Start($info)
    return @{ Process = $process; Out = $process.StandardOutput.ReadToEndAsync(); Err = $process.StandardError.ReadToEndAsync() }
}

function Invoke-Scenario([string]$Name, [string]$Body, [hashtable]$Environment = @{}) {
    $scenario = Start-Scenario $Name $Body $Environment
    if (-not $scenario.Process.WaitForExit(120000)) { Stop-TestProcessTree $scenario.Process }
    $text = $scenario.Out.Result + $scenario.Err.Result
    $directory = if ($text -match 'logs: (.+?run_\d+)') { $Matches[1] } else { '' }
    $read = { param($file) if ($directory -and (Test-Path -LiteralPath (Join-Path $directory $file))) { [IO.File]::ReadAllText((Join-Path $directory $file)) } else { '' } }.GetNewClosure()
    return @{ Code = $scenario.Process.ExitCode; Text = $text; Directory = $directory; Read = $read
              Summary = (& $read 'summary.txt'); Json = (& $read 'summary.json')
              Inventory = (& $read 'suite_inventory.txt'); Listed = ((& $read 'suite_inventory.json') | ConvertFrom-Json) }
}

try {
    $r = Invoke-Scenario 'success' @'
Start-Validation 'Tests' @('Standard tests') 2 $false $logs
Fake 'cfb-first-tests' 'Write-Output "noise from the first suite"; exit 0'
Fake 'cfb-second-tests' 'exit 0'
exit (Complete-Validation)
'@
    Check ($r.Code -eq 0 -and $r.Text -like '*VALIDATION PASSED*' -and $r.Summary -like '*Passed: 2 | Failed: 0*') "a successful run passes ($($r.Code): $($r.Text))"
    Check ($r.Text -notlike '*noise from the first suite*' -and $r.Text -notmatch [string][char]27) 'the default output without a terminal has no suite output and no ANSI codes'
    Check ($r.Text -like '*`[1/2`] PASSED*cfb-first-tests*' -and $r.Text -like '*`[2/2`] PASSED*') 'each finished step is one line without a terminal'
    Check ((& $r.Read 'suites\cfb-first-tests.log') -like '*noise from the first suite*' -and (& $r.Read 'validation.log') -like '*`[cfb-first-tests`] noise*' -and
        (& $r.Read 'tests.log') -like '*noise from the first suite*') 'the suite, stage and full logs hold the output with its origin'
    $latest = Join-Path $work.Path 'logs\latest\summary.txt'
    Check ([IO.File]::ReadAllText($latest) -eq $r.Summary -and (Test-Path -LiteralPath (Join-Path $work.Path 'logs\latest\validation.log'))) 'latest holds the run''s summary and log'
    $first = $r
    Check ($r.Listed.totals.suites -eq 2 -and $r.Listed.totals.passed -eq 2 -and $r.Listed.matchesExecutor -and $r.Inventory -like '*cfb-first-tests*cfb-second-tests*') 'an approved run writes the inventory as text and JSON'
    Check ($r.Text -clike '*SUMMARY*Test suites: 2*Passed: 2 | Failed: 0*Checks: 0 *Duration: *validation.log*Inventory: *suite_inventory.txt*' -and
        $r.Text -cnotlike '*SUITE INVENTORY*' -and $r.Text -notlike '*Full log: *' -and $r.Summary -like '*Full log: *' -and $r.Summary -like '*Test suites: 2*') 'the terminal ends with the short summary and summary.txt stays whole'

    $r = Invoke-Scenario 'failures' @'
Start-Validation 'Tests' @('Build', 'Standard tests') 6 $false $logs
Fake 'cfb-exit-game-tests' '1..3 | ForEach-Object { "FAIL line 679: found" }; "FAIL line 635: count == 46"; "  expected 46, observed 44"; "278561 checks, 4 failures"; exit 1'
Fake 'cfb-crash-suite' 'Write-Output "last words"; [Console]::Error.WriteLine("from stderr"); exit -1073741819'
Fake 'cfb-hang-suite' 'Write-Output "started"; Start-Sleep 60' 3
Fake 'cfb-optional-inputs' 'exit 77'
Add-ValidationSkip 'cfb-dependent-suite' 'Standard tests' 'blocked' 'its build failed'
Fake 'cfb-after-everything' 'exit 0'
exit (Complete-Validation)
'@
    Check ($r.Code -eq 1 -and $r.Text -like '*VALIDATION FAILED*' -and $r.Text -like '*`[6/6`] PASSED*cfb-after-everything*') 'a failure, a crash and a timeout never stop the other suites'
    Check ($r.Summary -like '*Passed: 1 | Failed: 1 | Crashed: 1 | Timed out: 1 | Blocked: 1 | Not run: 1*') 'the report counts every outcome'
    Check ($r.Summary -like '*FAIL line 679: found  (x3)*' -and $r.Summary -like '*FAIL line 635: count == 46*expected 46, observed 44*' -and $r.Summary -like '*Failure lines: 4*') 'repeated assertions are grouped and keep their values'
    Check ($r.Summary -like '*Source: tests\exit_game_tests.cpp*' -and $r.Summary -like '*exit code 1,*' -and $r.Summary -like '*0xC0000005*access violation*' -and $r.Summary -like '*no result within 3 s*') 'source, exit code, exception and timeout are named'
    Check ($r.Summary -like '*`[blocked`] cfb-dependent-suite*' -and $r.Summary -like '*`[not run`] cfb-optional-inputs*') 'blocked and unavailable suites are listed, never passed'
    Check ((& $r.Read 'suites\cfb-crash-suite.log') -like '*last words*' -and (& $r.Read 'suites\cfb-crash-suite.log') -like '*from stderr*' -and
        (& $r.Read 'suites\cfb-hang-suite.log') -like '*started*') 'stdout and stderr are kept through a crash and a timeout'
    $json = $r.Json | ConvertFrom-Json
    Check ($json.result -eq 'FAILED' -and $json.steps.Count -eq 6 -and @($json.steps | Where-Object { $_.status -eq 'failed' })[0].failures.Count -eq 2) 'summary.json holds every step and its failures'
    $totals = $r.Listed.totals
    Check ($totals.suites -eq 6 -and $totals.passed -eq 1 -and $totals.failed -eq 1 -and $totals.crashed -eq 1 -and $totals.timedOut -eq 1 -and
        $totals.blocked -eq 1 -and $totals.notRun -eq 1 -and $r.Listed.matchesExecutor) 'the inventory counts failures, crashes, timeouts and blocked suites as the executor does'
    Check ($r.Listed.checks.total -eq 278561 -and $r.Listed.checks.suitesReporting -eq 1 -and $r.Text -like '*Checks: 278561 (reported by 1 of 6 suites)*' -and
        $r.Text -like '*FAIL line 679: found*') 'the checks the suites reported are summed and the diagnostics stay on the terminal'
    Check ($r.Directory -ne $first.Directory -and (Test-Path -LiteralPath (Join-Path $first.Directory 'summary.txt')) -and
        [IO.File]::ReadAllText($latest) -eq $r.Summary) 'earlier runs are kept and latest follows the newest'

    $broken = @'
Start-Validation 'Tests' @('Standard tests') 2 $false $logs
Fake 'cfb-first-tests' 'exit 0'
Fake 'cfb-second-tests' 'exit 1'
exit (Complete-Validation)
'@
    foreach ($python in '$null', "@{ Exe = (Join-Path `$env:SystemRoot 'System32\where.exe'); Args = @() }") {
        $without = Invoke-Scenario 'no-inventory' "function Get-Python { $python }`r`n$broken"
        Check ($without.Code -eq 1 -and $without.Text -like '*WARNING: the suite inventory was not generated*' -and $without.Text -like '*Test suites: 2*' -and
            $without.Text -like '*Full log: *' -and $without.Text -cnotlike '*SUMMARY*' -and -not $without.Inventory -and $without.Summary -like '*Passed: 1 | Failed: 1*') "an inventory that cannot be written ($python) keeps the exit code and the whole report"
    }
    $r = Invoke-Scenario 'build-only' @'
Start-Validation 'Build' @('Build') 1 $false $logs
$null = Invoke-ValidationStep 'build-game' 'Build' $pwsh @('-NoProfile', '-NonInteractive', '-Command', 'exit 0') 60
exit (Complete-Validation)
'@
    Check ($r.Code -eq 0 -and -not $r.Inventory -and $r.Text -cnotlike '*SUMMARY*' -and $r.Text -like '*Full log: *') 'a run that only builds has no inventory'

    $r = Invoke-Scenario 'skipped' @'
Start-Validation 'Tests' @('Standard tests') 2 $false $logs
Fake 'cfb-first-tests' 'exit 0'
Fake 'cfb-no-device' 'exit 78'
exit (Complete-Validation)
'@
    Check ($r.Code -eq 0 -and $r.Summary -like '*Passed: 1 | Failed: 0*Skipped: 1*' -and $r.Summary -like '*`[skipped`] cfb-no-device*') 'a suite without its device is skipped and listed, never counted as passed'
    Check ($r.Listed.totals.skipped -eq 1 -and $r.Listed.totals.passed -eq 1 -and $r.Inventory -like '*cfb-no-device*SKIPPED*') 'the inventory never counts a skipped suite as passed'

    $r = Invoke-Scenario 'volume' @'
Start-Validation 'Tests' @('Standard tests') 3 $false $logs
$a = Start-ValidationStep 'cfb-loud-a' 'Standard tests' $pwsh @('-NoProfile', '-NonInteractive', '-Command', '1..3000 | ForEach-Object { "MATRIX PASS a $_" }') 60
$b = Start-ValidationStep 'cfb-loud-b' 'Standard tests' $pwsh @('-NoProfile', '-NonInteractive', '-Command', '1..3000 | ForEach-Object { "MATRIX PASS b $_" }') 60
$null = Wait-ValidationStep $a
$null = Wait-ValidationStep $b
Fake 'cfb-utf8' '[Console]::OutputEncoding = [Text.Encoding]::UTF8; "voltar para a " + [char]0xE1 + "rea de trabalho " + [char]0xE7 + [char]0xE3 + "o"'
exit (Complete-Validation)
'@
    $a = & $r.Read 'suites\cfb-loud-a.log'
    $b = & $r.Read 'suites\cfb-loud-b.log'
    Check ($r.Code -eq 0 -and $a -like '*MATRIX PASS a 3000*' -and $b -like '*MATRIX PASS b 3000*' -and $a -notlike '*MATRIX PASS b *' -and $b -notlike '*MATRIX PASS a *') 'concurrent suites write large outputs to their own logs'
    Check ($r.Text -notlike '*MATRIX PASS*' -and @($r.Text -split "`n").Count -lt 40) 'the default output stays short'
    Check ((& $r.Read 'suites\cfb-utf8.log') -like "*voltar para a $([char]0xE1)rea de trabalho $([char]0xE7)$([char]0xE3)o*") 'UTF-8 text is kept'

    $project = Join-Path $work.Path 'ninja'
    $null = New-Item -ItemType Directory -Path $project
    [IO.File]::WriteAllText((Join-Path $project 'build.ninja'), "rule make`n  command = cmd /c echo built> `$out`nrule broken`n  command = cmd /c echo main.cpp:3:1: error: simulated compile failure & exit 1`nbuild good.exe: make`nbuild bad.exe: broken`n")
    [IO.File]::WriteAllText((Join-Path $project 'bad.exe'), 'an old program')
    $r = Invoke-Scenario 'build' @"
Start-Validation 'Tests' @('Build', 'Standard tests') 3 `$false `$logs
`$null = Invoke-ValidationBuild 'build-tests' 'Build' '$($project -replace "'", "''")' 1 @('good.exe', 'bad.exe')
foreach (`$name in 'good.exe', 'bad.exe') {
    if (`$script:ValidationStale -contains `$name) { Add-ValidationSkip `$name 'Standard tests' 'blocked' 'its build failed' }
    else { Fake `$name 'exit 0' }
}
exit (Complete-Validation)
"@
    Check ($r.Code -eq 1 -and $r.Summary -like '*Build: FAIL*' -and $r.Summary -like '*error: simulated compile failure*') 'a compile failure fails the build and is quoted'
    Check ($r.Summary -like '*`[blocked`] bad.exe*' -and $r.Summary -notlike '*`[blocked`] good.exe*' -and $r.Summary -like '*Passed: 1 |*') 'only the stale program is blocked, the built one runs'

    # The CMake globbed-directory check and re-run are the only steps a dry run lists, whatever failed to compile: only a
    # real run of the target confirms it.
    $blind = Join-Path $work.Path 'blind'
    $null = New-Item -ItemType Directory -Path (Join-Path $blind 'bin') -Force
    $program = Join-Path $env:SystemRoot 'System32\hostname.exe'
    $manifest = @"
rule verify
  command = cmd /c echo checking
  description = Re-checking globbed directories...
  restat = 1
rule regen
  command = cmd /c echo regenerating
  description = Re-running CMake...
  generator = 1
rule make
  command = cmd /c copy /y "$program" "`$out" >nul
rule broken
  command = cmd /c echo main.cpp:3:1: error: simulated compile failure 1>&2 & exit 1
build globs.stamp: verify
build build.ninja: regen globs.stamp
build bin/good.exe: make
build bin/bad.exe: broken
build good: phony bin/good.exe
build bad: phony bin/bad.exe
"@
    [IO.File]::WriteAllText((Join-Path $blind 'build.ninja'), ($manifest -replace "`r", '') + "`n")
    Copy-Item -LiteralPath $program -Destination (Join-Path $blind 'bin\bad.exe')
    $dry = Wait-Bounded (Start-Bounded (Get-Command ninja).Source @('-C', $blind, '-n', 'bad') 60)
    Check (@(Get-PendingBuildSteps $dry.Text).Count -eq 0) 'the blind manifest hides the failed object from a dry run, as CMake does'
    $stale = @(Get-StaleTargets $blind 1 @('good', 'bad') 120)
    Check ($stale.Count -eq 1 -and $stale[0] -eq 'bad') 'a target is confirmed by a real run: the failed one is stale, the built one is not'

    $blindPath = $blind -replace "'", "''"
    $r = Invoke-Scenario 'blind' @"
Start-Validation 'Tests' @('Build', 'Standard tests') 4 `$false `$logs
`$null = Invoke-ValidationBuild 'build-tests' 'Build' '$blindPath' 1 @('good', 'bad')
foreach (`$name in 'good', 'bad') {
    if (`$script:ValidationStale -contains `$name) { Add-ValidationSkip `$name 'Standard tests' 'blocked' 'its build failed (see build.log), so the old program was not run' }
    else { `$null = Invoke-ValidationStep `$name 'Standard tests' (Join-Path '$blindPath' "bin\`$name.exe") @() 60 }
}
exit (Complete-Validation)
"@
    Check ($r.Code -eq 1 -and $r.Summary -like '*VALIDATION FAILED*' -and $r.Summary -like '*Build: FAIL*') 'a failed target build ends FAILED with a nonzero exit code'
    Check ($r.Summary -like '*`[blocked`] bad:*' -and $r.Summary -notlike '*`[blocked`] good*' -and $r.Summary -like '*Passed: 1 |*' -and $r.Summary -like '*Blocked: 1*') 'the old program is blocked and the independent suite runs and passes'
    Check ($r.Summary -like '*main.cpp:3:1: error: simulated compile failure*' -and $r.Summary -like '*Log: *build-tests.log*' -and $r.Summary -like '*Log: *bad.log*') 'the summary keeps the compile error with file and line, and the log paths'
    Check ((& $r.Read 'build.log') -like '*`[build-tests`] bad: NOT BUILT*' -and (& $r.Read 'build.log') -like '*`[build-tests`] good: built*') 'the build log says which targets were confirmed'
    Check ((& $r.Read 'suites\bad.log') -notlike '*bin\bad.exe*') 'the old program was never started'

    $r = Invoke-Scenario 'blind-focused' @"
. (Join-Path '$($Root -replace "'", "''")' 'tools\_test_modes.ps1')
`$prepareBuild = { 'prepared' }
`$script:FocusedModes['Blind'] = @{ Targets = @('good', 'bad'); Suites = @('good', 'bad'); Scripts = @(); NeedsPreparedImage = `$false; NeedsNode = `$false }
Start-Validation 'Focused' @('Build', 'Standard tests') 5 `$false `$logs
`$hooks = Get-ValidationFocusedHooks
`$hooks.PreparedRoot = { `$null }
`$code = 1
Invoke-FocusedTests @('Blind') 1 '$blindPath' `$hooks 6>&1 | ForEach-Object {
    if (`$_ -is [System.Management.Automation.InformationRecord]) { Add-ValidationStageLine 'Standard tests' "`$_" } else { `$code = [int]`$_ }
}
Add-ValidationBlockedPlan (Get-FocusedPlan @('Blind'))
exit (Complete-Validation)
"@
    Check ($r.Code -eq 1 -and $r.Summary -like '*VALIDATION FAILED*' -and $r.Summary -like '*`[blocked`] bad:*' -and $r.Summary -like '*Passed: 1 |*') 'the focused modes block the target that failed and still run the other'
    Check ($r.Listed.build -eq 'FAIL' -and $r.Listed.totals.blocked -eq 1 -and $r.Listed.totals.passed -eq 1 -and $r.Text -like '*Build: FAIL*Blocked: 1*') 'a failed build is in the inventory summary with its blocked suite'
    Check ($r.Text -notlike '*the suite printed nothing*' -and $r.Text -like '*main.cpp:3:1: error: simulated compile failure*') 'the console shows the failure lines of the build, not that nothing was printed'

    $r = Invoke-Scenario 'interrupted' @'
Start-Validation 'Tests' @('Standard tests') 3 $false $logs
try {
    Fake 'cfb-done' 'exit 0'
    $null = Start-ValidationStep 'cfb-running' 'Standard tests' $pwsh @('-NoProfile', '-NonInteractive', '-Command', 'Start-Sleep 60') 60
    throw 'stopped by the user'
} finally {
    if (-not $script:Validation.Closed) { $null = Complete-Validation -Interrupted }
}
'@
    Check ($r.Code -ne 0 -and $r.Summary -like '*VALIDATION INTERRUPTED*' -and $r.Summary -like '*cfb-running  (INTERRUPTED*' -and
        $r.Summary -like '*Pending (never started): 1 of 3 steps*' -and $r.Summary -notlike '*VALIDATION PASSED*') 'an interrupted run records what ran, what was stopped and what is pending'
    Check ($r.Listed.totals.interrupted -eq 1 -and $r.Listed.totals.passed -eq 1 -and $r.Listed.pendingSteps -eq 1 -and $r.Listed.matchesExecutor -and
        $r.Text -like '*Interrupted: 1*Pending (never recorded): 1 steps*') 'an interrupted run still writes the inventory of what it recorded'

    $scenario = Start-Scenario 'killed' @'
Start-Validation 'Tests' @('Standard tests') 2 $false $logs
Fake 'cfb-done' 'exit 0'
Fake 'cfb-live' 'Write-Output "written while running"; Start-Sleep 60'
'@
    $live = $null
    $deadline = [DateTime]::UtcNow.AddSeconds(60)
    while (-not $live -and [DateTime]::UtcNow -lt $deadline) {
        Start-Sleep -Milliseconds 200
        $live = Get-ChildItem -LiteralPath (Join-Path $work.Path 'logs') -Recurse -Filter 'cfb-live.log' -ErrorAction SilentlyContinue |
            Where-Object { (Get-Content -LiteralPath $_.FullName -Raw) -like '*written while running*' } | Select-Object -First 1
    }
    Stop-TestProcessTree $scenario.Process
    $null = $scenario.Process.WaitForExit(10000)
    Check ($null -ne $live) 'a suite log grows while the suite runs'
    if ($live) {
        $partial = [IO.File]::ReadAllText((Join-Path (Split-Path (Split-Path $live.FullName -Parent) -Parent) 'summary.txt'))
        Check ($partial -like '*VALIDATION RUNNING*' -and $partial -like '*Passed: 1*' -and (Get-Content -LiteralPath $live.FullName -Raw) -like '*written while running*') 'a killed run keeps its logs and a partial summary that is not a pass'
    }

    $r = Invoke-Scenario 'terminal' @'
Start-Validation 'Tests' @('Standard tests') 4 $false $logs
Fake 'cfb-one' 'exit 0'
Fake 'cfb-two' 'exit 1'
"half=$((Get-ValidationProgressLines)[0])"
Fake 'cfb-three' 'exit 0'
Fake 'cfb-four' 'exit 0'
"all=$((Get-ValidationProgressLines)[0])"
exit (Complete-Validation)
'@ @{ CFB_PROGRESS = '1' }
    Check ($r.Text -match [regex]::Escape("$([char]27)[6A") -and $r.Text -like '*Completed: 4/4*' -and $r.Text -like '*Passed: 3 | Failed: 1*' -and $r.Text -like '*Elapsed: *') 'a terminal redraws one progress area in place'
    Check ($r.Text -like '*half=`[===============---------------`] 50%*' -and $r.Text -like '*all=*99%*' -and $r.Text -like '*`[==============================`] 100%*') 'the percentage counts finished steps and reaches 100 only at the end'

    $r = Invoke-Scenario 'verbose' @'
Start-Validation 'Tests' @('Standard tests') 1 $true $logs
Fake 'cfb-chatty' 'Write-Output "detail line"'
exit (Complete-Validation)
'@
    Check ($r.Text -like '*`[cfb-chatty`] detail line*' -and (& $r.Read 'validation.log') -like '*detail line*') 'verbose prints every line and keeps the logs'
} finally {
    Remove-TestTempDirectory $work
}

"validation tests: $checks checks, $failures failures"
if ($failures) { exit 1 }
