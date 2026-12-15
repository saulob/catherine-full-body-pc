<#
.SYNOPSIS
  Checks tools\_test_process.ps1 with synthetic child processes: a suite that passes, fails, crashes with a Windows
  exception code, hangs past its limit (the process and its child are stopped), never starts, and the summary that must
  name every failure and never report success for a suite that did not complete. Also the isolation of the temporary
  folders. No game, no window; files only in temporary folders of this run.
#>
$ErrorActionPreference = 'Stop'
$Root = Split-Path $PSScriptRoot -Parent
. (Join-Path $Root 'tools\_test_process.ps1')
$PowerShell = (Get-Process -Id $PID).Path
$failures = 0
$checks = 0
function Check([bool]$Condition, [string]$Text) {
    $script:checks++
    if (-not $Condition) { $script:failures++; Write-Host "FAIL $Text" -ForegroundColor Red }
}
function Run-Quiet([string]$Name, [string]$Script, [int]$Seconds = 30) {
    $arguments = @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-Command', $Script)
    Invoke-TestProcess $Name $PowerShell $arguments $Seconds 6>$null | Select-Object -Last 1
}

Check ((Format-ExitCode 0) -eq 'exit code 0, 0x00000000') 'exit code 0'
Check ((Format-ExitCode -1073741819) -like '*0xC0000005*access violation*') 'access violation named'
Check ((Format-ExitCode -1073741571) -like '*0xC00000FD*stack overflow*') 'stack overflow named'
Check ((Format-ExitCode -1073740791) -like '*0xC0000409*') 'fast fail named'
Check ((Format-ExitCode 3) -eq 'exit code 3, 0x00000003') 'plain failure has no exception name'

$passed = Run-Quiet 'ok-suite' 'Write-Output "ok"; exit 0'
Check ($passed.Status -eq 'passed' -and $passed.Code -eq 0 -and $passed.Tail -contains 'ok') 'passing suite'

$failed = Run-Quiet 'failing-suite' 'Write-Output "FAIL line 12"; exit 3'
Check ($failed.Status -eq 'failed' -and $failed.Code -eq 3 -and $failed.Tail -contains 'FAIL line 12') 'failing suite keeps its exit code and output'

$crash = Run-Quiet 'crashing-suite' 'Write-Output "real image: sites verified"; exit -1073741819'
Check ($crash.Status -eq 'crashed' -and $crash.Code -eq -1073741819 -and $crash.Detail -like '*0xC0000005*') 'a Windows exception is a crash with its code'
Check ($crash.Tail -contains 'real image: sites verified') 'the output before a crash is kept'

$silent = Run-Quiet 'silent-crash' 'exit -1073740791'
Check ($silent.Status -eq 'crashed' -and $silent.Tail.Count -eq 0) 'a crash without output is still named'

$stderr = Run-Quiet 'stderr-suite' '[Console]::Error.WriteLine("from stderr"); exit 1'
Check ($stderr.Status -eq 'failed' -and $stderr.Tail -contains 'from stderr') 'standard error is kept'

$many = Run-Quiet 'long-output' '1..200 | ForEach-Object { Write-Output "line $_" }; exit 0'
Check ($many.Status -eq 'passed' -and $many.Tail.Count -le 40 -and $many.Tail[-1] -eq 'line 200') 'the output tail is bounded'

$marker = 'cfb-test-process-child-' + [guid]::NewGuid().ToString('N')
$hang = Run-Quiet 'hanging-suite' "Write-Output 'started'; `$child = Start-Process -FilePath '$PowerShell' -ArgumentList '-NoProfile','-NonInteractive','-Command','Start-Sleep 60 # $marker' -PassThru -NoNewWindow; Write-Output `"child `$(`$child.Id)`"; Start-Sleep 60" 4
Check ($hang.Status -eq 'timeout' -and $hang.Code -eq -1 -and $hang.Detail -like '*4 s*' -and $hang.Seconds -lt 30) 'a hang is a timeout, not a pass'
Check ($hang.Tail -contains 'started') 'the output before a timeout is kept'
$childLine = @($hang.Tail | Where-Object { $_ -like 'child *' })
if ($childLine.Count -eq 1) {
    $childId = [int]($childLine[0] -replace '^child ', '')
    Start-Sleep -Milliseconds 500
    Check (-not (Get-Process -Id $childId -ErrorAction SilentlyContinue)) 'the hung suite''s child process was stopped'
} else {
    Check $false 'the hung suite printed its child'
}

$missing = Invoke-TestProcess 'missing-suite' (Join-Path ([IO.Path]::GetTempPath()) 'cfb-no-such-test.exe') @() 5 6>$null
Check ($missing.Status -eq 'not started' -and $missing.Detail -like 'the program was not found*') 'a missing executable is not started and says so'

$results = @($passed, $failed, $crash, $hang, $missing)
$summary = New-Object System.Collections.Generic.List[string]
$code = & { Write-TestSummary $results } 6>&1 | ForEach-Object { if ($_ -is [System.Management.Automation.InformationRecord]) { $summary.Add([string]$_.MessageData.Message) } else { $_ } } | Select-Object -Last 1
$text = $summary -join "`n"
Check ($code -eq 1) 'any suite that did not pass fails the result'
Check ($text -like '*1 of 5 passed*' -and $text -like '*failing-suite*' -and $text -like '*crashing-suite*' -and $text -like '*hanging-suite*' -and
    $text -like '*missing-suite*' -and $text -like '*TEST RESULT: FAILED*') 'the summary names every failed, crashed, hung and unstarted suite'
Check ($text -notlike '*ok-suite*') 'a passing suite is not listed as a problem'

$allPassed = @($passed, (Run-Quiet 'second-ok' 'exit 0'))
$summary.Clear()
$code = & { Write-TestSummary $allPassed } 6>&1 | ForEach-Object { if ($_ -is [System.Management.Automation.InformationRecord]) { $summary.Add([string]$_.MessageData.Message) } else { $_ } } | Select-Object -Last 1
Check ($code -eq 0 -and ($summary -join "`n") -like '*TEST RESULT: ALL 2 SUITES PASSED*') 'all suites passing reports success'
$summary.Clear()
$code = & { Write-TestSummary @() } 6>&1 | ForEach-Object { if ($_ -is [System.Management.Automation.InformationRecord]) { $summary.Add([string]$_.MessageData.Message) } else { $_ } } | Select-Object -Last 1
Check ($code -eq 0) 'an empty list is the caller''s concern, not a failure here'

$flow = Join-Path ([IO.Path]::GetTempPath()) ('cfb-supervisor-flow-' + [guid]::NewGuid().ToString('N') + '.ps1')
try {
    $supervisor = Join-Path $Root 'tools\_test_process.ps1'
    $flowLines = @(
        "`$ErrorActionPreference = 'Stop'",
        ". '$($supervisor -replace "'", "''")'",
        '$suiteResults = New-Object System.Collections.Generic.List[object]',
        "foreach (`$case in @(@('first-ok', 'exit 0'), @('second-ok', 'exit 0'), @('crashing-suite', 'Write-Output ""last words""; exit -1073741819'), @('never-run', 'exit 0'))) {",
        "    `$suite = Invoke-TestProcess `$case[0] '$($PowerShell -replace "'", "''")' @('-NoProfile', '-NonInteractive', '-Command', `$case[1]) 30",
        '    $suiteResults.Add($suite)',
        "    if (`$suite.Status -ne 'passed') { Write-TestFailure `$suite; `$null = Write-TestSummary `$suiteResults; exit 1 }",
        '}',
        'exit (Write-TestSummary $suiteResults)')
    Set-Content -LiteralPath $flow -Value $flowLines -Encoding UTF8
    $flowOutput = (& $PowerShell -NoProfile -NonInteractive -ExecutionPolicy Bypass -File $flow 2>&1 | ForEach-Object { "$_" }) -join "`n"
    Check ($LASTEXITCODE -eq 1) 'a crash after passing suites ends the supervisor flow with exit 1'
    Check ($flowOutput -like '*TEST SUITE CRASHED: crashing-suite*0xC0000005*access violation*' -and $flowOutput -like '*last words*') 'the crashed suite, its exception code and its output are reported'
    Check ($flowOutput -like '*2 of 3 passed*' -and $flowOutput -like '*TEST RESULT: FAILED (1 of 3 suites did not pass)*') 'the summary counts the suites that ran and prints the final result'
    Check ($flowOutput -notlike '*Argument types do not match*' -and $flowOutput -notlike '*never-run*') 'no unrelated PowerShell error and no suite after the crash'
} finally {
    if (Test-Path -LiteralPath $flow -PathType Leaf) { Remove-Item -LiteralPath $flow -Force }
}

# Every program gets a fresh temporary folder of its own, removed afterwards.
$printTemp = 'Write-Output "$env:TMP|$env:TEMP|$env:TMPDIR"; Set-Content -LiteralPath (Join-Path $env:TEMP "left.txt") x; exit 0'
$before = @{ TMP = $env:TMP; TEMP = $env:TEMP; TMPDIR = $env:TMPDIR }
$seen = foreach ($name in 'temp-a', 'temp-b') { (Run-Quiet $name $printTemp).Tail[-1] }
$first, $second = $seen | ForEach-Object { , ($_ -split '\|') }
Check (@($first | Select-Object -Unique).Count -eq 1 -and (Split-Path $first[0] -Leaf) -like 'cfb-run-*') 'TMP, TEMP and TMPDIR name one folder of the run'
Check ($first[0] -ne $second[0] -and -not (Test-Path -LiteralPath $first[0]) -and -not (Test-Path -LiteralPath $second[0])) 'each program has its own folder, removed afterwards'
Check ($env:TMP -eq $before.TMP -and $env:TEMP -eq $before.TEMP -and $env:TMPDIR -eq $before.TMPDIR) 'the caller''s variables are not changed'

# A caller without temporary variables, or with the Windows folder in them, as MSYS2's timeout.exe once left a test.
$windows = [Environment]::GetFolderPath('Windows')
foreach ($case in 'removed', 'windows') {
    $info = New-Object System.Diagnostics.ProcessStartInfo
    $info.FileName = $PowerShell
    $supervisor = (Join-Path $Root 'tools\_test_process.ps1') -replace "'", "''"
    $inner = ". '$supervisor'; `$r = Invoke-TestProcess 'inner' '$($PowerShell -replace "'", "''")' @('-NoProfile','-NonInteractive','-Command','`$env:TEMP') 30 6>`$null; Write-Output `"seen=`$(`$r.Tail[-1]) status=`$(`$r.Status)`""
    $info.Arguments = ConvertTo-TestArgumentString @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-Command', $inner)
    $info.UseShellExecute = $false
    $info.RedirectStandardOutput = $true
    $info.CreateNoWindow = $true
    foreach ($variable in 'TMP', 'TEMP', 'TMPDIR') {
        if ($case -eq 'removed') { $info.EnvironmentVariables.Remove($variable) } else { $info.EnvironmentVariables[$variable] = $windows }
    }
    if ($case -eq 'removed') { $info.EnvironmentVariables.Remove('USERPROFILE') }
    $process = [System.Diagnostics.Process]::Start($info)
    $reading = $process.StandardOutput.ReadToEndAsync()
    if (-not $process.WaitForExit(60000)) { Stop-TestProcessTree $process }
    $line = @($reading.Result -split "`r?`n" | Where-Object { $_ -like 'seen=*' }) -join ''
    Check ($line -like '*cfb-run-*status=passed' -and $line -notlike "seen=$windows*") "a caller with $case temporary variables still gets a safe folder ($line)"
    $process.Dispose()
}

$driveRoot = [IO.Path]::GetPathRoot($windows)
$refused = @('', 'relative', $driveRoot, $windows, (Join-Path $windows 'Temp'), (Join-Path $windows 'System32'),
    (Join-Path $driveRoot 'Program Files'), (Join-Path $driveRoot 'Program Files (x86)\x'), (Join-Path $driveRoot 'ProgramData'),
    (Join-Path $driveRoot 'Users'), [Environment]::GetFolderPath('UserProfile'), $Root, (Split-Path $Root -Parent),
    (Join-Path $Root '.git'), (Join-Path $Root '.claude'), (Join-Path $Root 'build'), (Join-Path $Root 'x\..\y'))
foreach ($path in $refused) { Check ($null -ne (Get-ForbiddenWorkFolder $path $Root)) "refused as a work folder: '$path'" }
Check ($null -eq (Get-ForbiddenWorkFolder (Get-TestTemporaryParent $Root).FullName $Root)) 'the temporary folder of this run is accepted'

# Cleanup removes only what this run created, and never through a link.
$own = New-TestTempDirectory 'cfb-own' $Root
$other = New-TestTempDirectory 'cfb-other' $Root
$kept = Join-Path $other.Path 'kept.txt'
Set-Content -LiteralPath $kept 'kept'
try {
    $foreign = [pscustomobject]@{ Path = $other.Path; Parent = $own.Path; Checkout = $own.Checkout }
    $threw = $false; try { Remove-TestTempDirectory $foreign } catch { $threw = $true }
    Check ($threw -and (Test-Path -LiteralPath $kept)) 'a folder outside the run''s parent is not removed'
    $junction = Join-Path $own.Path 'link'
    $null = New-Item -ItemType Junction -Path $junction -Target $other.Path
    $threw = $false; try { Remove-TestTempDirectory $own } catch { $threw = $true }
    Check ($threw -and (Test-Path -LiteralPath $kept)) 'cleanup refuses a folder holding a junction and its target stays'
    [IO.Directory]::Delete($junction)
} finally {
    Remove-TestTempDirectory $own
    Remove-TestTempDirectory $other
}

foreach ($script in 'tools\test.ps1', 'tools\_test_process.ps1') {
    Check ((Get-Content -LiteralPath (Join-Path $Root $script) -Raw) -notmatch 'timeout\.exe|usr[\\/]bin') "$script does not supervise with MSYS2 tools"
}

$wiring = Get-Content -LiteralPath (Join-Path $Root 'tools\test.ps1') -Raw
Check ($wiring.Contains("_test_process.ps1") -and $wiring.Contains('Invoke-ValidationStep $Name ''Standard tests'' (Join-Path $buildDir "bin\$Name.exe")') -and
    $wiring.Contains('exit (Complete-Validation)')) 'tools\test.ps1 runs every suite through the supervisor and ends with the report'
Check (-not ($wiring -match '(?m)^\s*& \(Join-Path \$buildDir "bin\\\$(test|Name|target)\.exe"\)')) 'no suite is run bare again'

"test process tests: $checks checks, $failures failures"
if ($failures) { exit 1 }
