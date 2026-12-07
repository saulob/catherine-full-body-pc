# The focused modes of tools\test.ps1 (-GameplayProbe, -Updater, -BugReport): each builds only its own targets with the shared
# dependency preparation and CMake configuration, runs its suites through the test supervisor, and always ends with the
# TEST RESULT summary. Dot-sourced after _common.ps1, _high_refresh.ps1 and _test_process.ps1. Starts no game or window.

$script:FocusedModes = [ordered]@{
    GameplayProbe = @{
        Targets = @('cfb-gameplay-probe-tests')
        Scripts = @('test_process_tests.ps1', 'focused_test_modes_tests.ps1')
        Suites = @('cfb-gameplay-probe-tests')
        NeedsPreparedImage = $true
        NeedsNode = $false
    }
    Updater = @{
        Targets = @('trg-updater', 'cfb-updater-ui', 'cfb-update-restart-marker', 'cfb-update-tests', 'cfb-update-network-tests', 'cfb-update-helper-tests', 'cfb-download-tests')
        Scripts = @('release_check_tests.ps1', 'focused_test_modes_tests.ps1', 'updater_ui_prepare_tests.ps1')
        Suites = @('cfb-update-tests', 'cfb-update-network-tests', 'cfb-update-helper-tests', 'cfb-download-tests')
        NeedsPreparedImage = $false
        NeedsNode = $false
    }
    BugReport = @{
        Targets = @('cfb-report-tests', 'cfb-report-page-tests')
        Scripts = @()
        Suites = @('cfb-report-tests', 'cfb-report-page-tests')
        NeedsPreparedImage = $false
        NeedsNode = $true
    }
}

# The report Worker's tests and the launcher's end-to-end tests run its code under Node; without Node they cannot pass.
function Get-TestNode {
    $node = Get-Command node -ErrorAction SilentlyContinue
    if (-not $node) { Stop-Tool 'Node.js 22.15 or later is needed for the report Worker tests: install it from https://nodejs.org.' }
    $version = (& $node.Source --version) -replace '^v', ''
    if ([version]$version -lt [version]'22.15') { Stop-Tool "Node.js $version is too old for the report Worker tests: 22.15 or later is needed." }
    return [pscustomobject]@{ Source = $node.Source; Version = $version }
}

function Save-TestEnvironment {
    $saved = @{}
    foreach ($entry in Get-ChildItem Env:) { if (-not $entry.Name.StartsWith('=')) { $saved[$entry.Name] = $entry.Value } }
    return $saved
}

function Restore-TestEnvironment([hashtable]$Saved) {
    foreach ($entry in @(Get-ChildItem Env:)) {
        if (-not $entry.Name.StartsWith('=') -and -not $Saved.ContainsKey($entry.Name)) {
            # Not SetEnvironmentVariable($null): PowerShell 7 passes "" and the variable stays defined.
            Remove-Item -LiteralPath "Env:$($entry.Name)"
        }
    }
    foreach ($name in $Saved.Keys) {
        if ([Environment]::GetEnvironmentVariable($name, 'Process') -ne $Saved[$name]) {
            [Environment]::SetEnvironmentVariable($name, $Saved[$name], 'Process')
        }
    }
}

function New-FocusedResult([string]$Name, [string]$Status, [int]$Code, [string]$Detail, [string[]]$Tail = @()) {
    [pscustomobject]@{ Name = $Name; Code = $Code; Status = $Status; Seconds = 0.0; Tail = $Tail; Detail = $Detail }
}

function Get-FocusedPlan([string[]]$Modes) {
    $plan = @{ Targets = @(); Scripts = @(); Suites = @(); NeedsPreparedImage = $false; NeedsNode = $false }
    foreach ($mode in $Modes) {
        if (-not $script:FocusedModes.Contains($mode)) { throw "Unknown focused test mode '$mode'." }
        $entry = $script:FocusedModes[$mode]
        $plan.Targets = @($plan.Targets + $entry.Targets | Select-Object -Unique)
        $plan.Scripts = @($plan.Scripts + $entry.Scripts | Select-Object -Unique)
        $plan.Suites = @($plan.Suites + $entry.Suites | Select-Object -Unique)
        $plan.NeedsPreparedImage = $plan.NeedsPreparedImage -or $entry.NeedsPreparedImage
        $plan.NeedsNode = $plan.NeedsNode -or $entry.NeedsNode
    }
    return $plan
}

# Hooks replace the build and process steps in the script tests; the defaults are the production steps.
function Invoke-FocusedTests([string[]]$Modes, [int]$Jobs, [string]$BuildDir, [hashtable]$Hooks = @{}) {
    # A missing dependency must end in the summary, not in the shared helper's exit.
    function Stop-Tool([string]$Text) { throw [System.InvalidOperationException]::new($Text) }
    $prepare = if ($Hooks.ContainsKey('Prepare')) { $Hooks['Prepare'] } else {
        { param($buildDir)
            $dependencies = Initialize-BuildDependencies
            $null = Initialize-CMakeBuild 'RelWithDebInfo' $buildDir $dependencies.FFmpegPrefix
            Install-FFmpegRuntime $dependencies.FFmpegPrefix (Join-Path $buildDir 'bin') }
    }
    $build = if ($Hooks.ContainsKey('Build')) { $Hooks['Build'] } else { { param($buildDir, $jobs, $targets) Invoke-Ninja $buildDir $jobs $targets $false } }
    $run = if ($Hooks.ContainsKey('Run')) { $Hooks['Run'] } else { { param($name, $file, $arguments) Invoke-TestProcess $name $file $arguments } }
    $preparedRoot = if ($Hooks.ContainsKey('PreparedRoot')) { $Hooks['PreparedRoot'] } else { { Get-PreparedGameRoot } }
    $findNode = if ($Hooks.ContainsKey('Node')) { $Hooks['Node'] } else { { (Get-TestNode).Source } }

    $results = New-Object System.Collections.Generic.List[object]
    $saved = Save-TestEnvironment
    $stage = 'setup'
    try {
        $plan = Get-FocusedPlan $Modes
        Write-Step "Focused tests: $($Modes -join ', ') (-Jobs $Jobs)"
        $stage = 'dependencies and configuration'
        & $prepare $BuildDir
        if ($plan.NeedsNode) { $env:CFB_NODE = & $findNode }
        $stage = 'build'
        Write-Step "Building $($plan.Targets -join ', ') (only what is out of date)"
        $built = & $build $BuildDir $Jobs $plan.Targets
        Write-Host $built.Text
        if ($built.TimedOut -or $built.Exit -ne 0) {
            $detail = if ($built.TimedOut) { 'the build timed out and was stopped' } else { "ninja exit $($built.Exit)" }
            $tail = @(($built.Text -split "`r?`n") | Where-Object { $_.Trim() } | Select-Object -Last 40)
            $results.Add((New-FocusedResult 'build' 'failed' ([int]$built.Exit) $detail $tail))
            Write-TestFailure $results[0]
            return (Write-TestSummary $results)
        }
        $root = & $preparedRoot
        if ($root) { $env:CFB_GAME_ROOT = $root }
        $pwsh = (Get-Process -Id $PID).Path
        $stage = 'tests'
        foreach ($name in $plan.Scripts) {
            Write-Step "Running tests\$name"
            $arguments = @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', (Join-Path $script:RepoRoot "tests\$name"))
            $results.Add((& $run $name $pwsh $arguments))
            if ($results[$results.Count - 1].Status -ne 'passed') { break }
        }
        if (-not $results.Count -or $results[$results.Count - 1].Status -eq 'passed') {
            foreach ($name in $plan.Suites) {
                Write-Step "Running $name"
                $results.Add((& $run $name ([IO.Path]::Combine($BuildDir, 'bin', "$name.exe")) @()))
                if ($results[$results.Count - 1].Status -ne 'passed') { break }
            }
        }
        $last = $results[$results.Count - 1]
        if ($last.Status -ne 'passed') { Write-TestFailure $last }
        elseif ($plan.NeedsPreparedImage -and -not $root) {
            $results.Add((New-FocusedResult 'prepared game image' 'not run' 1 'game\prepared\CUSA14836-1.00\data\Base.cpk is missing: the real-image checks did NOT execute; prepare the game first'))
        }
    } catch {
        $results.Add((New-FocusedResult $stage 'failed' 1 $_.Exception.Message))
        Write-TestFailure $results[$results.Count - 1]
    } finally {
        Restore-TestEnvironment $saved
    }
    return (Write-TestSummary $results)
}
