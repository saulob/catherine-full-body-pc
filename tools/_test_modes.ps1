# The focused modes of tools\test.ps1 (-GameplayProbe, -Updater, -BugReport, -Localization, -Gpu, -Packaging, -Controllers, -NoClothes, -Install, -Rapunzel, -Cutscenes, -SaveData, -Parity): each builds only its own targets with the shared
# dependency preparation and CMake configuration, runs its suites through the test supervisor, and always ends with the
# TEST RESULT summary; -Linux runs tools/build.sh in WSL instead. Dot-sourced after _common.ps1, _high_refresh.ps1 and _test_process.ps1. Starts no game or window.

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
    Localization = @{
        Targets = @('cfb-localization-tests')
        Scripts = @()
        Suites = @('cfb-localization-tests')
        NeedsPreparedImage = $true
        NeedsNode = $false
    }
    Gpu = @{
        Targets = @('cfb-abi-probe-tests', 'cfb-pipeline-cache-tests', 'cfb-vertex-input-tests', 'cfb-vertex-input-gpu-tests', 'cfb-color-blend-tests', 'cfb-color-blend-gpu-tests', 'cfb-device-lost-tests', 'cfb-present-tests', 'cfb-shader-interface-tests', 'cfb-render-lifetime-tests', 'cfb-crash-tests')
        Scripts = @()
        Suites = @('cfb-abi-probe-tests', 'cfb-pipeline-cache-tests', 'cfb-vertex-input-tests', 'cfb-vertex-input-gpu-tests', 'cfb-color-blend-tests', 'cfb-color-blend-gpu-tests', 'cfb-device-lost-tests', 'cfb-present-tests', 'cfb-shader-interface-tests', 'cfb-render-lifetime-tests', 'cfb-crash-tests')
        NeedsPreparedImage = $false
        NeedsNode = $false
    }
    Controllers = @{
        Targets = @('cfb-tests', 'cfb-pad-logic-tests', 'cfb-pad-tests', 'cfb-launcher-ui-tests', 'cfb-localization-tests')
        Scripts = @('focused_test_modes_tests.ps1')
        Suites = @('cfb-tests', 'cfb-pad-logic-tests', 'cfb-pad-tests', 'cfb-launcher-ui-tests', 'cfb-localization-tests')
        NeedsPreparedImage = $true
        NeedsNode = $false
    }
    NoClothes = @{
        Targets = @('cfb-no-clothes-tests', 'cfb-tests', 'cfb-localization-tests')
        Scripts = @('focused_test_modes_tests.ps1')
        Suites = @('cfb-no-clothes-tests', 'cfb-tests', 'cfb-localization-tests')
        NeedsPreparedImage = $false
        NeedsNode = $false
    }
    Install = @{
        Targets = @('cfb-build-diagnostics-tests', 'cfb-launcher-install-tests', 'cfb-tests', 'cfb-launcher-ui-tests', 'cfb-localization-tests')
        Scripts = @('focused_test_modes_tests.ps1')
        Suites = @('cfb-build-diagnostics-tests', 'cfb-launcher-install-tests', 'cfb-tests', 'cfb-launcher-ui-tests', 'cfb-localization-tests')
        NeedsPreparedImage = $false
        NeedsNode = $false
    }
    Rapunzel = @{
        Targets = @('cfb-rapunzel-font-tests')
        Scripts = @()
        Suites = @('cfb-rapunzel-font-tests')
        NeedsPreparedImage = $true
        NeedsNode = $false
    }
    Cutscenes = @{
        Targets = @('cfb-game-patch-tests', 'cfb-build-compat-tests', 'cfb-build-diagnostics-tests', 'cfb-launcher-ui-tests', 'cfb-localization-tests')
        Scripts = @()
        Suites = @('cfb-game-patch-tests', 'cfb-build-compat-tests', 'cfb-build-diagnostics-tests', 'cfb-launcher-ui-tests', 'cfb-localization-tests')
        NeedsPreparedImage = $true
        NeedsNode = $false
    }
    SaveData = @{
        Targets = @('cfb-savedata-tests', 'cfb-save-progress-tests', 'cfb-file-overlay-tests', 'cfb-exit-game-tests')
        Scripts = @()
        Suites = @('cfb-savedata-tests', 'cfb-save-progress-tests', 'cfb-file-overlay-tests', 'cfb-exit-game-tests')
        NeedsPreparedImage = $false
        NeedsNode = $false
    }
    Parity = @{
        Targets = @('cfb-build-compat-tests', 'cfb-game-patch-tests', 'cfb-game-timing-tests', 'cfb-frame-pacing-tests',
            'cfb-exit-game-tests', 'cfb-online-menu-tests', 'cfb-online-view-tests', 'cfb-tests',
            'cfb-pad-logic-tests', 'cfb-pad-tests', 'cfb-savedata-tests', 'cfb-save-progress-tests',
            'cfb-file-overlay-tests', 'cfb-build-diagnostics-tests', 'cfb-launcher-install-tests',
            'cfb-launcher-ui-tests', 'cfb-localization-tests', 'cfb-rapunzel-font-tests', 'cfb-native-text-tests',
            'cfb-movie-subtitles-tests', 'cfb-vertex-input-tests', 'cfb-color-blend-tests',
            'cfb-pipeline-cache-tests', 'cfb-addcont-tests', 'cfb-trophy-tests', 'cfb-jaguar-recip-tests',
            'cfb-update-tests', 'cfb-crash-tests', 'cfb-controller-prompts-tests')
        Scripts = @('focused_test_modes_tests.ps1', 'release_check_tests.ps1')
        Suites = @('cfb-build-compat-tests', 'cfb-game-patch-tests', 'cfb-game-timing-tests', 'cfb-frame-pacing-tests',
            'cfb-exit-game-tests', 'cfb-online-menu-tests', 'cfb-online-view-tests', 'cfb-tests',
            'cfb-pad-logic-tests', 'cfb-pad-tests', 'cfb-savedata-tests', 'cfb-save-progress-tests',
            'cfb-file-overlay-tests', 'cfb-build-diagnostics-tests', 'cfb-launcher-install-tests',
            'cfb-launcher-ui-tests', 'cfb-localization-tests', 'cfb-rapunzel-font-tests', 'cfb-native-text-tests',
            'cfb-movie-subtitles-tests', 'cfb-vertex-input-tests', 'cfb-color-blend-tests',
            'cfb-pipeline-cache-tests', 'cfb-addcont-tests', 'cfb-trophy-tests', 'cfb-jaguar-recip-tests',
            'cfb-update-tests', 'cfb-crash-tests', 'cfb-controller-prompts-tests')
        NeedsPreparedImage = $true
        NeedsNode = $false
    }
    Packaging = @{
        Targets = @('cfb-build-diagnostics-tests', 'cfb-windows-hardening-tests', 'cfb-abi-probe-tests')
        Scripts = @('test_process_tests.ps1', 'release_check_tests.ps1', 'release_publish_tests.ps1', 'focused_test_modes_tests.ps1')
        Suites = @('cfb-build-diagnostics-tests', 'cfb-windows-hardening-tests', 'cfb-abi-probe-tests')
        NeedsPreparedImage = $false
        NeedsNode = $false
    }
}

# tools\test.ps1 -Linux: the same suites through tools/build.sh in a WSL distribution, one mode per run. DISPLAY and
# WAYLAND_DISPLAY are cleared so nothing can open a WSLg window, except for the manual -UpdaterUI.
$script:LinuxModeOptions = [ordered]@{
    '' = '--test'; All = '--validate-all'; GameplayProbe = '--gameplay-probe'; Updater = '--updater'; BugReport = '--bug-report'; Localization = '--localization'; Gpu = '--gpu';Packaging = '--packaging'; Controllers = '--controllers'; NoClothes = '--no-clothes'; Install = '--install'; Rapunzel = '--rapunzel'; Cutscenes = '--cutscenes'; SaveData = '--save-data'; Parity = '--parity'
    TimingValidation = '--timing-validation'; HighRefresh = '--high-refresh'; Unicorn = '--unicorn'
    UpdaterUI = '--updater-ui'
}
$script:LinuxTestSeconds = 5400

function Get-LinuxTestArguments([string[]]$Modes, [int]$Jobs, [string]$Distro, [string]$RepoWsl, [bool]$ShowVerbose = $false) {
    $Modes = @($Modes | Where-Object { $_ })
    if ($Modes.Count -gt 1) { throw "-Linux runs one mode at a time (given: -$($Modes -join ', -'))." }
    $mode = if ($Modes.Count) { $Modes[0] } else { '' }
    if (-not $script:LinuxModeOptions.Contains($mode)) { throw "-Linux has no -$mode mode." }
    if (-not $RepoWsl.StartsWith('/')) { throw "The repository has no Linux path in $Distro ($RepoWsl)." }
    $headless = if ($mode -eq 'UpdaterUI') { @() } else { @('/usr/bin/env', '-u', 'DISPLAY', '-u', 'WAYLAND_DISPLAY') }
    return @('-d', $Distro, '--exec') + $headless + @('/bin/bash', "$RepoWsl/tools/build.sh",
        $script:LinuxModeOptions[$mode], '--jobs', "$Jobs") + @(if ($ShowVerbose) { '--verbose' })
}

# Hooks replace the WSL probe, the path conversion and the run in the script tests; the defaults are the production steps.
function Invoke-LinuxTests([string[]]$Modes, [int]$Jobs, [string]$Distro, [hashtable]$Hooks = @{}, [bool]$ShowVerbose = $false) {
    $probe = if ($Hooks.ContainsKey('Probe')) { $Hooks['Probe'] } else {
        { param($distro)
            if (-not (Get-Command wsl.exe -ErrorAction SilentlyContinue)) { return 'wsl.exe was not found' }
            $answer = & wsl.exe -d $distro --exec /bin/uname -sm 2>&1
            if ($LASTEXITCODE -ne 0 -or "$answer" -notmatch 'Linux x86_64') { return "WSL distribution $distro is not usable" }
            return $null }
    }
    $toWsl = if ($Hooks.ContainsKey('Path')) { $Hooks['Path'] } else {
        { param($distro, $path) (& wsl.exe -d $distro --exec /usr/bin/wslpath -a -u $path | Out-String).Trim() }
    }
    $run = if ($Hooks.ContainsKey('Run')) { $Hooks['Run'] } else {
        { param($name, $arguments) Invoke-TestProcess $name 'wsl.exe' $arguments $script:LinuxTestSeconds }
    }
    $results = New-Object System.Collections.Generic.List[object]
    $label = if (@($Modes | Where-Object { $_ }).Count) { "Linux -$($Modes -join ', -')" } else { 'Linux suites' }
    try {
        $problem = if ($Distro) { & $probe $Distro } else { 'No WSL distribution is the Ubuntu 20.04 build environment' }
        if ($problem) {
            $results.Add((New-FocusedResult $label 'not started' 3 "$problem; UbuntuBuild is provisioned once for all projects (ubuntu-build/docs/MIGRATION.md; check it with ub-doctor; docs/LINUX.md) or name another with -WslDistro"))
        } else {
            $arguments = Get-LinuxTestArguments $Modes $Jobs $Distro (& $toWsl $Distro $script:RepoRoot) $ShowVerbose
            Write-Step "$label in WSL ${Distro}: tools/build.sh $($script:LinuxModeOptions["$(@($Modes | Where-Object { $_ })[0])"]) --jobs $Jobs (bounded to $script:LinuxTestSeconds s)"
            $result = & $run $label $arguments
            $results.Add($result)
            if ($result.Status -ne 'passed') { Write-TestFailure $result }
        }
    } catch {
        $results.Add((New-FocusedResult $label 'failed' 1 $_.Exception.Message))
        Write-TestFailure $results[$results.Count - 1]
    }
    return (Write-TestSummary $results)
}

# The report Worker's tests and the launcher's end-to-end tests run its code under Node; without Node they cannot pass.
function Get-TestNode {
    $node = Get-Command node -ErrorAction SilentlyContinue
    if (-not $node) { Stop-Tool 'Node.js 22.15 or later is needed for the report Worker tests: install it from https://nodejs.org.' }
    $version = (& $node.Source --version) -replace '^v', ''
    if ([version]$version -lt [version]'22.15') { Stop-Tool "Node.js $version is too old for the report Worker tests: 22.15 or later is needed." }
    return [pscustomobject]@{ Source = $node.Source; Version = $version }
}

# The focused modes inside a validation run: the same steps, each with its own log.
function Get-ValidationFocusedHooks {
    return @{
        Prepare = {
            param($buildDir)
            if (-not (Invoke-ValidationBlock 'dependencies' 'Build' $prepareBuild)) { throw (Get-ValidationResult 'dependencies').Detail }
        }
        Build = {
            param($buildDir, $jobs, $targets)
            $step = Invoke-ValidationBuild 'build-tests' 'Build' $buildDir $jobs $targets
            $exit = if ($step.Status -eq 'passed') { 0 } elseif ($step.Code) { $step.Code } else { 1 }
            return @{ Exit = $exit; TimedOut = ($step.Status -eq 'timeout'); Text = ''; Tail = @(Get-ValidationStepTail $step 40) }
        }
        Stale = { param($buildDir, $jobs, $targets) @($script:ValidationStale) }
        Run = {
            param($name, $file, $arguments)
            $step = Invoke-ValidationStep $name 'Standard tests' $file $arguments
            $result = New-FocusedResult $name $step.Status ([int]$step.Code) $step.Detail @(Get-ValidationStepTail $step)
            $result.Seconds = $step.Seconds
            return $result
        }
    }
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

# Plan entries with no result of their own were not executed: blocked, with the reason that applies.
function Add-ValidationBlockedPlan($Plan) {
    foreach ($name in @($Plan.Scripts) + @($Plan.Suites)) {
        if (Get-ValidationResult $name) { continue }
        $reason = if ($script:ValidationStale -contains $name) { 'its build failed (see build.log), so the old program was not run' }
                  else { 'a prerequisite failed (see validation.log)' }
        Add-ValidationSkip $name 'Standard tests' 'blocked' $reason
    }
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
    $findStale = if ($Hooks.ContainsKey('Stale')) { $Hooks['Stale'] } else { { param($buildDir, $jobs, $targets) Get-StaleTargets $buildDir $jobs $targets } }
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
        $stale = @()
        if ($built.TimedOut -or $built.Exit -ne 0) {
            $detail = if ($built.TimedOut) { 'the build timed out and was stopped' } else { "ninja exit $($built.Exit)" }
            $tail = @(if ($built -is [hashtable] -and $built.ContainsKey('Tail') -and @($built.Tail).Count) { $built.Tail }
                      else { ($built.Text -split "`r?`n") | Where-Object { $_.Trim() } | Select-Object -Last 40 })
            $results.Add((New-FocusedResult 'build' 'failed' ([int]$built.Exit) $detail $tail))
            Write-TestFailure $results[0]
            $stale = @(& $findStale $BuildDir $Jobs $plan.Targets)
        }
        $root = & $preparedRoot
        if ($root) { $env:CFB_GAME_ROOT = $root }
        $pwsh = (Get-Process -Id $PID).Path
        $stage = 'tests'
        foreach ($name in $plan.Scripts) {
            Write-Step "Running tests\$name"
            $arguments = @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', (Join-Path $script:RepoRoot "tests\$name"))
            $results.Add((& $run $name $pwsh $arguments))
            if ($results[$results.Count - 1].Status -notin 'passed', 'skipped') { Write-TestFailure $results[$results.Count - 1] }
        }
        foreach ($name in $plan.Suites) {
            if ($stale -contains $name) {
                $results.Add((New-FocusedResult $name 'blocked' 1 'its build failed, so the old program was not run'))
                continue
            }
            Write-Step "Running $name"
            $results.Add((& $run $name ([IO.Path]::Combine($BuildDir, 'bin', "$name.exe")) @()))
            if ($results[$results.Count - 1].Status -notin 'passed', 'skipped') { Write-TestFailure $results[$results.Count - 1] }
        }
        if ($plan.NeedsPreparedImage -and -not $root) {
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
