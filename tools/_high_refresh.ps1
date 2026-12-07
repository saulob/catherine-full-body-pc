# The automated high refresh rate validation of tools\test.ps1: builds the needed targets, runs the native timing and
# pacing tests, the Unicorn differential run and the session fixture regression, and prints one matrix.
# Dot-sourced after _common.ps1. Nothing here starts the game or opens a window.

$script:HrRates = 30, 60, 90, 120, 144, 165, 240
$script:HrCategories = [ordered]@{ patches = 'Native patches'; cadence = 'Gameplay cadence'; block = 'Block timing'; script = 'Script timing'; pacing = 'Pacing' }
$script:HrTargets = 'cfb-game-timing-tests', 'cfb-frame-pacing-tests', 'cfb-game-patch-tests', 'cfb-engine-probe-tests',
    'cfb-gameplay-probe-tests', 'cfb-present-tests', 'cfb-jaguar-recip-tests', 'cfb-build-compat-tests'
$script:HrNativeTests = 'cfb-game-timing-tests', 'cfb-frame-pacing-tests', 'cfb-game-patch-tests', 'cfb-engine-probe-tests',
    'cfb-present-tests', 'cfb-jaguar-recip-tests', 'cfb-build-compat-tests'
$script:HrBuilds = [ordered]@{ 'CUSA14836-1.00' = 'USA'; 'CUSA15036-1.00' = 'EU 1.00'; 'CUSA15036-1.01' = 'EU 1.01' }

function Get-UnicornPython {
    $candidates = @(Get-Python) + @(Get-Command python -CommandType Application -All -ErrorAction SilentlyContinue |
        ForEach-Object { @{ Exe = $_.Source; Args = @() } })
    foreach ($candidate in $candidates) {
        if (-not $candidate) { continue }
        try { $null = & $candidate.Exe @($candidate.Args) '-I' '-c' 'import unicorn' 2>&1 } catch { continue }
        if ($LASTEXITCODE -eq 0) { return $candidate }
    }
    return $null
}

function Get-MemoryUse {
    $os = Get-CimInstance Win32_OperatingSystem
    return [double](100 * (1 - $os.FreePhysicalMemory / $os.TotalVisibleMemorySize))
}

# ninja -n lists the restat steps (globbed directory check, CMake re-run) as pending even when nothing is stale.
function Get-PendingBuildSteps([string]$DryRun) {
    return @(($DryRun -split "`r?`n") | Where-Object { $_ -match '^\[\d+/\d+\] ' -and $_ -notmatch 'Re-checking globbed directories|Re-running CMake' })
}

function Invoke-Ninja([string]$BuildDir, [int]$Jobs, [string[]]$Targets, [bool]$DryRun, [int]$Seconds = 1800) {
    $arguments = @('-C', $BuildDir)
    if ($DryRun) { $arguments += '-n' } else { $arguments += @('-j', "$Jobs") }
    $job = Start-Bounded (Get-Command ninja -ErrorAction Stop).Source ($arguments + $Targets) $Seconds
    return Wait-Bounded $job
}

# A child process of this run with output captured and a hard time limit; killed, with its children, when it expires.
function Start-Bounded([string]$Exe, [string[]]$Arguments, [int]$Seconds) {
    $info = [System.Diagnostics.ProcessStartInfo]::new($Exe)
    foreach ($argument in $Arguments) { $info.ArgumentList.Add($argument) }
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    $process = [System.Diagnostics.Process]::Start($info)
    return @{ Process = $process; Out = $process.StandardOutput.ReadToEndAsync(); Err = $process.StandardError.ReadToEndAsync(); Seconds = $Seconds; Name = [IO.Path]::GetFileNameWithoutExtension($Exe) }
}

function Wait-Bounded($Job) {
    $timedOut = -not $Job.Process.WaitForExit($Job.Seconds * 1000)
    if ($timedOut) {
        try { $Job.Process.Kill($true) } catch { }
        $null = $Job.Process.WaitForExit(5000)
    }
    return @{ Name = $Job.Name; Exit = $(if ($timedOut) { -1 } else { $Job.Process.ExitCode }); TimedOut = $timedOut
              Text = $Job.Out.GetAwaiter().GetResult() + $Job.Err.GetAwaiter().GetResult() }
}

# Numbered like the session logs (three digits, one more than the highest), in a folder of their own so the game's
# previous-session lookup never sees them.
function New-HighRefreshLogDir([string]$Root = (Join-Path $script:RepoRoot 'build\logs\high-refresh')) {
    $null = New-Item -ItemType Directory -Force -Path $Root
    $last = Get-ChildItem -LiteralPath $Root -Directory -Filter 'run_*' | ForEach-Object {
        if ($_.Name -match '^run_(\d{3,})$') { [int]$Matches[1] }
    } | Measure-Object -Maximum
    $dir = Join-Path $Root ('run_{0:D3}' -f ([int]$last.Maximum + 1))
    $null = New-Item -ItemType Directory -Path $dir
    return $dir
}

function Get-FailureReason($Result) {
    if ($Result.TimedOut) { return 'timed out and was stopped' }
    $code = [int]$Result.Exit
    $known = @{ 0xC0000005 = 'access violation'; 0xC00000FD = 'stack overflow'; 0xC0000409 = 'stack buffer overrun'
                0xC000001D = 'illegal instruction'; 0xC0000135 = 'a DLL was not found'; 0x80000003 = 'breakpoint' }
    $reason = if ($known.ContainsKey($code)) { 'crashed: 0x{0:X8} {1}' -f $code, $known[$code] } else { "failed (exit $code)" }
    $lines = $Result.Text -split "`r?`n"
    $first = $lines | Where-Object { $_ -match '^FAIL ' } | Select-Object -First 1
    $exception = $lines | Where-Object { $_ -match '^\w+(Error|Exception)\b' } | Select-Object -Last 1
    $last = $lines | Where-Object { $_.Trim() } | Select-Object -Last 1
    if ($first) { $reason += "; first failure: $first" }
    elseif ($exception) { $reason += "; $exception" }
    elseif ($last) { $reason += "; last output: $last" }
    return $reason
}

function Invoke-HighRefresh([string]$BuildDir, [int]$Jobs, [bool]$Build) {
    $rows = [System.Collections.Generic.List[object]]::new()
    $problems = [System.Collections.Generic.List[string]]::new()
    $incomplete = [System.Collections.Generic.List[string]]::new()
    $notes = [System.Collections.Generic.List[string]]::new()
    $coverage = [System.Collections.Generic.List[string]]::new()

    $logDir = New-HighRefreshLogDir
    Write-Step "High refresh logs: $logDir"
    $memory = Get-MemoryUse
    Write-Step ('High refresh validation: -Jobs {0} (RAM {1:N1}% in use, for information only)' -f $Jobs, $memory)

    $python = Get-UnicornPython
    if (-not $python) { $incomplete.Add('Python with the Unicorn bindings is unavailable: the Unicorn differential run did NOT execute') }
    $present = [ordered]@{}
    foreach ($id in $script:HrBuilds.Keys) {
        $image = Join-Path $script:RepoRoot "game\prepared\$id\eboot.bin"
        $present[$id] = Test-Path -LiteralPath $image -PathType Leaf
    }
    $eboot = Join-Path $script:RepoRoot 'game\prepared\CUSA14836-1.00\eboot.bin'
    if (-not $present['CUSA14836-1.00']) { $incomplete.Add('the USA 1.00 eboot.bin is unavailable: the Unicorn and real-image checks did NOT execute') }

    if ($Build) {
        Write-Step "Building the high refresh test targets (ninja -j ${Jobs}: only what is out of date)"
        $built = Invoke-Ninja $BuildDir $Jobs $script:HrTargets $false
        Write-Host $built.Text
        if ($built.TimedOut) { Write-Warn 'The test build timed out and was stopped.'; return 1 }
        if ($built.Exit -ne 0) { Write-Warn "The test build failed (ninja exit $($built.Exit)); the compiler output is above."; return 1 }
    }
    $check = Invoke-Ninja $BuildDir $Jobs $script:HrTargets $true 120
    $pending = @(Get-PendingBuildSteps $check.Text)
    if ($check.TimedOut -or $check.Exit -ne 0 -or $pending.Count) {
        Write-Warn "The test binaries are stale (ninja -n exit $($check.Exit), $($pending.Count) steps pending). Nothing was run."
        foreach ($step in $pending | Select-Object -First 8) { Write-Host "  $step" }
        return 3
    }

    $prepared = Join-Path $script:RepoRoot 'game\prepared\CUSA14836-1.00'
    if (Test-Path -LiteralPath (Join-Path $prepared 'data\Base.cpk')) { $env:CFB_GAME_ROOT = $prepared }

    $pattern = '^MATRIX (\d+) (\S+) (PASS|FAIL|SKIP) (\S+) (.*)$'
    $take = {
        param($result, $label)
        $log = Join-Path $logDir "$label.log"
        [IO.File]::WriteAllText($log, $result.Text)
        foreach ($line in ($result.Text -split "`r?`n")) {
            if ($line -match $pattern) {
                $rows.Add([pscustomobject]@{ Fps = [int]$Matches[1]; Category = $Matches[2]; Status = $Matches[3]; Kind = $Matches[4]; Detail = $Matches[5]; Source = $label })
            } elseif ($line -match '^(COVERAGE|LIMIT|BUILD) ') {
                $coverage.Add("$($Matches[1]) [$label] " + $line.Substring($Matches[0].Length))
            }
        }
        if ($result.Exit -eq 0 -and -not $result.TimedOut) {
            $rows.Add([pscustomobject]@{ Fps = -1; Category = 'run'; Status = 'PASS'; Kind = 'native'; Detail = "$label exit 0"; Source = $label })
            return
        }
        if ($result.Exit -eq 77 -and -not $result.TimedOut) { $incomplete.Add("$label reported its inputs unavailable (log: $log)"); return }
        $reason = Get-FailureReason $result
        $problems.Add("$label $reason (log: $log)")
        Write-Warn "$label $reason. Its complete output:"
        Write-Host $result.Text
    }

    $exporter = Join-Path $BuildDir 'bin\cfb-gameplay-probe-tests.exe'
    $unicorn = $null
    if ($python -and $present['CUSA14836-1.00']) {
        Write-Step 'Starting the Unicorn differential run (bounded to 10 minutes)'
        $unicorn = Start-Bounded $python.Exe (@($python.Args) + @('-I', '-B', '-u', (Join-Path $script:RepoRoot 'tests\unicorn_gameplay_probe.py'), $eboot, $exporter)) 600
        if ($Jobs -lt 2) { & $take (Wait-Bounded $unicorn) 'unicorn_gameplay_probe'; $unicorn = $null }
    }
    foreach ($test in $script:HrNativeTests) {
        Write-Step "Running $test (bounded to 10 minutes)"
        $job = Start-Bounded (Join-Path $BuildDir "bin\$test.exe") @() 600
        & $take (Wait-Bounded $job) $test
    }
    if ($unicorn) { Write-Step 'Waiting for the Unicorn differential run'; & $take (Wait-Bounded $unicorn) 'unicorn_gameplay_probe' }
    if ($python) {
        Write-Step 'Running the session fixture regression (sessions 067, 068, 069 and 071)'
        $logs = Join-Path $script:RepoRoot 'build\logs'
        $arguments = @('-I', '-B', (Join-Path $script:RepoRoot 'scripts\timing_session_regression.py'))
        if (Test-Path -LiteralPath $logs -PathType Container) { $arguments += @('--logs', $logs) }
        & $take (Wait-Bounded (Start-Bounded $python.Exe (@($python.Args) + $arguments) 120)) 'timing_session_regression'
        Write-Step 'Running the timing baseline importer self-test'
        & $take (Wait-Bounded (Start-Bounded $python.Exe (@($python.Args) + @('-I', '-B', (Join-Path $script:RepoRoot 'scripts\timing_baseline_import.py'), '--self-test')) 120)) 'timing_baseline_import'
    } else {
        $incomplete.Add('Python is unavailable: the session fixture regression and the importer self-test did NOT execute')
    }

    # The matrix: a cell passes only with at least one passing row and no failed or skipped one.
    $cell = {
        param($fps, $category)
        $found = @($rows | Where-Object { $_.Fps -eq $fps -and $_.Category -eq $category })
        if (-not $found) { return 'MISSING' }
        if ($found | Where-Object Status -eq 'FAIL') { return 'FAIL' }
        if ($found | Where-Object Status -eq 'SKIP') { return 'SKIP' }
        return 'PASS'
    }
    Write-Host ''
    Write-Host ('{0,-5} | {1,-14} | {2,-16} | {3,-12} | {4,-13} | {5,-8} | {6}' -f 'FPS', 'Native patches', 'Gameplay cadence', 'Block timing', 'Script timing', 'Pacing', 'Result')
    foreach ($fps in $script:HrRates) {
        $values = foreach ($category in $script:HrCategories.Keys) { & $cell $fps $category }
        $result = if ($values -contains 'FAIL') { 'FAIL' } elseif (@($values | Where-Object { $_ -ne 'PASS' }).Count) { 'INCOMPLETE' } else { 'PASS' }
        $native = foreach ($category in 'patches', 'cadence', 'block', 'script') {
            if (-not ($rows | Where-Object { $_.Fps -eq $fps -and $_.Category -eq $category -and $_.Kind -eq 'unicorn' })) { $category }
        }
        if ($native -and $result -eq 'PASS') { $result = 'INCOMPLETE' }
        if ($native) { $incomplete.Add("$fps FPS has no Unicorn differential row for $($native -join ', ')") }
        if ($result -eq 'INCOMPLETE') { $incomplete.Add("$fps FPS has a missing or skipped check ($($values -join '/'))") }
        Write-Host ('{0,-5} | {1,-14} | {2,-16} | {3,-12} | {4,-13} | {5,-8} | {6}' -f $fps, $values[0], $values[1], $values[2], $values[3], $values[4], $result)
    }
    $unlimited = @($rows | Where-Object { $_.Fps -eq 0 -and $_.Category -eq 'refused' })
    $unlimitedState = if (-not $unlimited) { 'MISSING' } elseif ($unlimited.Status -contains 'FAIL') { 'FAIL' } else { 'refused safely' }
    Write-Host ('{0,-5} | Unlimited is unsupported: {1}' -f 'Unl.', $unlimitedState)
    if ($unlimitedState -notin 'refused safely') { $incomplete.Add("the Unlimited refusal check is $unlimitedState") }

    $section = {
        param($title, $filter)
        $found = @($rows | Where-Object $filter)
        Write-Host ''
        Write-Host "$title ($($found.Count))"
        foreach ($row in $found | Where-Object { $_.Fps -ge 0 -or $_.Status -ne 'PASS' }) {
            $shown = if ($row.Detail.Length -gt 100) { $row.Detail.Substring(0, 97) + '...' } else { $row.Detail }
            Write-Host ('  {0,-4} {1,-7} {2,-4} {3}' -f $row.Fps, $row.Category, $row.Status, $shown)
        }
    }
    & $section 'Native execution checks' { $_.Kind -eq 'native' }
    & $section 'Unicorn differential checks (original and production instructions executed)' { $_.Kind -eq 'unicorn' }
    & $section 'Synthetic checks' { $_.Kind -eq 'synthetic' }
    & $section 'Fixture comparisons (captured sessions 067, 068, 069, 071)' { $_.Kind -eq 'fixture' }
    $failed = @($rows | Where-Object Status -eq 'FAIL')
    $skipped = @($rows | Where-Object Status -eq 'SKIP')
    Write-Host ''
    Write-Host "Failed checks ($($failed.Count + $problems.Count))"
    foreach ($row in $failed) { Write-Host "  $($row.Fps) $($row.Category) [$($row.Source)] $($row.Detail)" }
    foreach ($problem in $problems) { Write-Host "  $problem" }
    Write-Host "Skipped checks ($($skipped.Count + $incomplete.Count))"
    foreach ($row in $skipped) { Write-Host "  $($row.Fps) $($row.Category) [$($row.Source)] $($row.Detail)" }
    foreach ($item in $incomplete) { Write-Host "  $item" }
    Write-Host 'Unsupported platforms and builds'
    foreach ($id in $script:HrBuilds.Keys) {
        $state = if ($id -eq 'CUSA14836-1.00') { 'timing sites verified' } else { 'no timing sites: above 30 FPS refused, the game runs at 30 FPS' }
        Write-Host ("  {0} {1}: image {2}; {3}" -f $script:HrBuilds[$id], $id, $(if ($present[$id]) { 'present' } else { 'NOT available here' }), $state)
    }
    Write-Host '  Linux above 30 FPS: the executable thunk page is Windows-only, the game falls back to 30 FPS'
    Write-Host '  Unlimited: unsupported, not offered; an older setting holding it is refused'
    Write-Host 'Coverage notes'
    foreach ($line in ($coverage | Select-Object -Unique)) { Write-Host "  $line" }
    Write-Host 'Runtime-only limitations (NOT proven by this automated validation)'
    Write-Host '  real GPU throughput, monitor output and visuals; audio; controller feel; the guest scheduler under load;'
    Write-Host '  a native run of the Linux build; EU timing behavior; manual Autoplay at 120, 144, 165 and 240 FPS'
    Write-Host ''
    if ($failed.Count -or $problems.Count) { Write-Host 'HIGH REFRESH VALIDATION: FAIL'; return 1 }
    if ($incomplete.Count -or $skipped.Count) { Write-Host 'HIGH REFRESH VALIDATION: INCOMPLETE (a skipped or missing check is never a pass)'; return 2 }
    Write-Host 'HIGH REFRESH VALIDATION: PASS (automated only; manual gameplay validation is separate)'
    return 0
}
