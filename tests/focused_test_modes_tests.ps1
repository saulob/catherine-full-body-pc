<#
.SYNOPSIS
  Checks the focused modes of tools\test.ps1 (-GameplayProbe, -Updater, -BugReport, -Localization, -Packaging) with recorded build and process steps: target and
  suite selection, -Jobs, environment restoration on every path, build and dependency failures, a crashing suite, a missing
  prepared image and the final TEST RESULT summary, and the -Linux runner's WSL arguments and outcomes with recorded steps.
  Nothing is compiled, no game or window is started, WSL is not called.
#>
$ErrorActionPreference = 'Stop'
$Root = Split-Path $PSScriptRoot -Parent
. (Join-Path $Root 'tools\_common.ps1')
. (Join-Path $Root 'tools\_high_refresh.ps1')
. (Join-Path $Root 'tools\_test_process.ps1')
. (Join-Path $Root 'tools\_test_modes.ps1')

$failures = 0
$checks = 0
function Check([bool]$Condition, [string]$Text) {
    $script:checks++
    if (-not $Condition) { $script:failures++; Write-Host "FAIL $Text" -ForegroundColor Red }
}

function Invoke-Captured([scriptblock]$Block) {
    $lines = New-Object System.Collections.Generic.List[string]
    $value = $null
    & $Block 6>&1 | ForEach-Object { if ($_ -is [System.Management.Automation.InformationRecord]) { $lines.Add([string]$_.MessageData.Message) } else { $value = $_ } }
    @{ Code = $value; Text = $lines -join "`n" }
}

function New-Recorder {
    $state = @{ Builds = New-Object System.Collections.Generic.List[object]; Runs = New-Object System.Collections.Generic.List[object]; GameRoot = @() }
    $state.Hooks = @{
        Prepare = { param($buildDir) }.GetNewClosure()
        Build = { param($buildDir, $jobs, $targets) $state.Builds.Add(@{ Jobs = $jobs; Targets = @($targets) }); @{ Exit = 0; TimedOut = $false; Text = 'ninja: no work to do.' } }.GetNewClosure()
        Run = { param($name, $file, $arguments)
            $state.Runs.Add(@{ Name = $name; File = $file; Arguments = @($arguments) })
            $state.GameRoot += "$env:CFB_GAME_ROOT"
            New-FocusedResult $name 'passed' 0 'exit code 0' }.GetNewClosure()
        PreparedRoot = { 'T:\prepared' }.GetNewClosure()
    }
    $state
}

$plan = Get-FocusedPlan @('GameplayProbe')
Check (@($plan.Targets) -contains 'cfb-gameplay-probe-tests' -and @($plan.Suites) -eq @('cfb-gameplay-probe-tests') -and
    @($plan.Scripts) -contains 'test_process_tests.ps1' -and $plan.NeedsPreparedImage) 'GameplayProbe builds and runs the probe and the supervisor tests with the prepared image'
$plan = Get-FocusedPlan @('Updater')
Check (@($plan.Suites).Count -eq 4 -and @($plan.Suites) -contains 'cfb-download-tests' -and @($plan.Targets) -contains 'cfb-update-helper-tests' -and @($plan.Targets) -contains 'cfb-update-restart-marker' -and
    @($plan.Targets) -contains 'trg-updater' -and @($plan.Targets) -contains 'cfb-updater-ui' -and @($plan.Scripts) -contains 'release_check_tests.ps1' -and
    @($plan.Scripts) -contains 'updater_ui_prepare_tests.ps1' -and -not $plan.NeedsPreparedImage) 'Updater builds and runs the update, network, helper and download tests and the release check tests'
$plan = Get-FocusedPlan @('GameplayProbe', 'Updater')
Check (@($plan.Scripts | Select-Object -Unique).Count -eq @($plan.Scripts).Count -and @($plan.Suites).Count -eq 5) 'both modes together run each script and suite once'
$plan = Get-FocusedPlan @('BugReport')
Check ((@($plan.Suites) -join ',') -eq 'cfb-report-tests,cfb-report-page-tests' -and (@($plan.Targets) -join ',') -eq 'cfb-report-tests,cfb-report-page-tests' -and
    @($plan.Scripts).Count -eq 0 -and $plan.NeedsNode -and -not $plan.NeedsPreparedImage) 'BugReport builds and runs only the two Bug Report suites, with Node'
$plan = Get-FocusedPlan @('Localization')
Check ((@($plan.Suites) -join ',') -eq 'cfb-localization-tests' -and (@($plan.Targets) -join ',') -eq 'cfb-localization-tests' -and
    @($plan.Scripts).Count -eq 0 -and $plan.NeedsPreparedImage -and -not $plan.NeedsNode) 'Localization builds and runs only the localization suite, with the prepared image'
$plan = Get-FocusedPlan @('Gpu')
Check ((@($plan.Suites) -join ',') -eq 'cfb-abi-probe-tests,cfb-pipeline-cache-tests,cfb-vertex-input-tests,cfb-vertex-input-gpu-tests,cfb-color-blend-tests,cfb-color-blend-gpu-tests,cfb-device-lost-tests,cfb-present-tests,cfb-shader-interface-tests,cfb-render-lifetime-tests,cfb-crash-tests' -and
    (@($plan.Targets) -join ',') -eq (@($plan.Suites) -join ',') -and @($plan.Scripts).Count -eq 0 -and -not $plan.NeedsNode -and -not $plan.NeedsPreparedImage) 'Gpu builds and runs only the graphics suites, without a game'
$plan = Get-FocusedPlan @('Controllers')
Check ((@($plan.Suites) -join ',') -eq 'cfb-tests,cfb-pad-logic-tests,cfb-pad-tests,cfb-launcher-ui-tests,cfb-localization-tests' -and (@($plan.Targets) -join ',') -eq (@($plan.Suites) -join ',') -and
    @($plan.Scripts) -contains 'focused_test_modes_tests.ps1' -and -not $plan.NeedsNode) 'Controllers builds and runs the settings, controller, launcher page and localization suites'
$plan = Get-FocusedPlan @('NoClothes')
Check ((@($plan.Suites) -join ',') -eq 'cfb-no-clothes-tests,cfb-tests,cfb-localization-tests' -and (@($plan.Targets) -join ',') -eq (@($plan.Suites) -join ',') -and
    @($plan.Scripts) -contains 'focused_test_modes_tests.ps1' -and -not $plan.NeedsNode -and -not $plan.NeedsPreparedImage) 'NoClothes builds and runs the No Clothes, settings and keys, and localization suites without a game'
$plan = Get-FocusedPlan @('Install')
Check ((@($plan.Suites) -join ',') -eq 'cfb-build-diagnostics-tests,cfb-launcher-install-tests,cfb-tests,cfb-launcher-ui-tests,cfb-localization-tests' -and (@($plan.Targets) -join ',') -eq (@($plan.Suites) -join ',') -and
    @($plan.Scripts) -contains 'focused_test_modes_tests.ps1' -and -not $plan.NeedsNode -and -not $plan.NeedsPreparedImage) 'Install builds and runs the installation, launcher page and localization suites without a game'
$plan = Get-FocusedPlan @('Rapunzel')
Check ((@($plan.Suites) -join ',') -eq 'cfb-rapunzel-font-tests' -and (@($plan.Targets) -join ',') -eq 'cfb-rapunzel-font-tests' -and
    @($plan.Scripts).Count -eq 0 -and $plan.NeedsPreparedImage -and -not $plan.NeedsNode) 'Rapunzel builds and runs only the Rapunzel font suite, with the prepared image'
$plan = Get-FocusedPlan @('Cutscenes')
Check ((@($plan.Suites) -join ',') -eq 'cfb-game-patch-tests,cfb-build-compat-tests,cfb-build-diagnostics-tests,cfb-launcher-ui-tests,cfb-localization-tests' -and (@($plan.Targets) -join ',') -eq (@($plan.Suites) -join ',') -and
    @($plan.Scripts).Count -eq 0 -and $plan.NeedsPreparedImage -and -not $plan.NeedsNode) 'Cutscenes builds and runs the patch, compatibility, diagnostics, launcher page and localization suites'
$plan = Get-FocusedPlan @('SaveData')
Check ((@($plan.Suites) -join ',') -eq 'cfb-savedata-tests,cfb-save-progress-tests,cfb-file-overlay-tests,cfb-exit-game-tests' -and (@($plan.Targets) -join ',') -eq (@($plan.Suites) -join ',') -and
    @($plan.Scripts).Count -eq 0 -and -not $plan.NeedsPreparedImage -and -not $plan.NeedsNode) 'SaveData builds and runs only the save, file and exit suites, without a game'
$plan = Get-FocusedPlan @('Parity')
Check ((@($plan.Targets) -join ',') -eq (@($plan.Suites) -join ',') -and @($plan.Suites) -contains 'cfb-build-compat-tests' -and @($plan.Suites) -contains 'cfb-online-menu-tests' -and
    $plan.NeedsPreparedImage -and -not $plan.NeedsNode) 'Parity builds and runs the suites behind the feature matrix'
Check ($script:LinuxModeOptions['Parity'] -eq '--parity') 'Parity has its Linux mode'
$plan = Get-FocusedPlan @('Packaging')
Check ((@($plan.Suites) -join ',') -eq 'cfb-build-diagnostics-tests,cfb-windows-hardening-tests,cfb-abi-probe-tests' -and @($plan.Scripts) -contains 'release_publish_tests.ps1' -and
    @($plan.Scripts) -contains 'release_check_tests.ps1' -and @($plan.Scripts) -contains 'test_process_tests.ps1' -and -not $plan.NeedsNode -and
    -not $plan.NeedsPreparedImage) 'Packaging runs the publication, release check and isolation tests without a game'
Check ($(try { Get-FocusedPlan @('Nothing'); $false } catch { $_.Exception.Message -like '*Unknown focused test mode*' })) 'an unknown mode is refused'
foreach ($mode in $script:FocusedModes.Keys) {
    $entry = $script:FocusedModes[$mode]
    Check (@($entry.Suites | Where-Object { @($entry.Targets) -notcontains $_ }).Count -eq 0) "every $mode suite is a built target"
    Check (@($entry.Scripts | Where-Object { -not (Test-Path -LiteralPath (Join-Path $Root "tests\$_") -PathType Leaf) }).Count -eq 0) "every $mode script exists"
}

foreach ($suite in $script:FocusedModes.Updater.Suites) {
    $source = $suite.Substring(4).Replace('-', '_') + '.cpp'
    Check ((Get-Content -LiteralPath (Join-Path $Root "tests\$source") -Raw).Contains('isolation::TestTemporaryRoot temporary(')) "$suite works only inside its own temporary folder"
}

$originalPath = $env:PATH
$env:CFB_TEST_SENTINEL = 'before'
Remove-Item Env:CFB_NEW_VAR -ErrorAction SilentlyContinue
$savedRoot = $env:CFB_GAME_ROOT
Remove-Item Env:CFB_GAME_ROOT -ErrorAction SilentlyContinue
try {
    $recorder = New-Recorder
    $recorder.Hooks.Prepare = { param($buildDir) $env:PATH = "T:\fake;$env:PATH"; $env:CFB_TEST_SENTINEL = 'changed'; $env:CFB_NEW_VAR = '1' }
    $out = Invoke-Captured { Invoke-FocusedTests @('GameplayProbe') 3 'T:\build' $recorder.Hooks }
    Check ($out.Code -eq 0 -and $out.Text -like '*TEST RESULT: ALL 3 SUITES PASSED*') 'GameplayProbe passes and prints the final result'
    Check ($recorder.Builds.Count -eq 1 -and $recorder.Builds[0].Jobs -eq 3 -and $recorder.Builds[0].Targets -eq 'cfb-gameplay-probe-tests') 'one incremental build of the probe target with -Jobs 3'
    Check ($recorder.Runs.Count -eq 3 -and $recorder.Runs[0].Name -eq 'test_process_tests.ps1' -and $recorder.Runs[2].Name -eq 'cfb-gameplay-probe-tests' -and
        $recorder.Runs[2].File -eq 'T:\build\bin\cfb-gameplay-probe-tests.exe' -and $recorder.Runs[0].Arguments -contains '-File') 'the supervisor tests run first and the probe runs from the build folder through the supervisor'
    Check ($recorder.GameRoot -eq 'T:\prepared' -or @($recorder.GameRoot | Where-Object { $_ -ne 'T:\prepared' }).Count -eq 0) 'the prepared image is found and set for the suites'
    Check ($env:PATH -eq $originalPath -and $env:CFB_TEST_SENTINEL -eq 'before' -and -not $env:CFB_NEW_VAR -and -not $env:CFB_GAME_ROOT) 'the caller environment is restored after a pass'

    $recorder = New-Recorder
    $out = Invoke-Captured { Invoke-FocusedTests @('Updater') 2 'T:\build' $recorder.Hooks }
    Check ($out.Code -eq 0 -and $recorder.Builds[0].Jobs -eq 2 -and $recorder.Builds[0].Targets -contains 'cfb-update-network-tests' -and
        @($recorder.Runs | Where-Object { $_.Name -like 'cfb-update-*' -or $_.Name -eq 'cfb-download-tests' }).Count -eq 4) 'Updater builds and runs its four suites with -Jobs 2'

    $recorder = New-Recorder
    $nodes = New-Object System.Collections.Generic.List[string]
    $recorder.Hooks.Node = { 'T:\node.exe' }
    $recorder.Hooks.Run = { param($name, $file, $arguments) $nodes.Add("$name=$env:CFB_NODE"); New-FocusedResult $name 'passed' 0 'exit code 0' }.GetNewClosure()
    $nodeBefore = $env:CFB_NODE
    $out = Invoke-Captured { Invoke-FocusedTests @('BugReport') 1 'T:\build' $recorder.Hooks }
    Check ($out.Code -eq 0 -and $out.Text -like '*TEST RESULT: ALL 2 SUITES PASSED*' -and ($nodes -join ',') -eq 'cfb-report-tests=T:\node.exe,cfb-report-page-tests=T:\node.exe' -and
        $env:CFB_NODE -eq $nodeBefore) 'BugReport runs its suites with Node named and restores the environment'

    $recorder = New-Recorder
    $recorder.Hooks.Node = { Stop-Tool 'Node.js is missing' }
    $out = Invoke-Captured { Invoke-FocusedTests @('BugReport') 1 'T:\build' $recorder.Hooks }
    Check ($out.Code -eq 1 -and $out.Text -like '*Node.js is missing*' -and $recorder.Builds.Count -eq 0 -and $recorder.Runs.Count -eq 0) 'without Node nothing is built or run and it is never a pass'

    $recorder = New-Recorder
    $recorder.Hooks.PreparedRoot = { $null }
    $out = Invoke-Captured { Invoke-FocusedTests @('Updater') 1 'T:\build' $recorder.Hooks }
    Check ($out.Code -eq 0) 'Updater does not need a prepared game image'
    $out = Invoke-Captured { Invoke-FocusedTests @('GameplayProbe') 1 'T:\build' $recorder.Hooks }
    Check ($out.Code -eq 1 -and $out.Text -like '*prepared game image*did NOT execute*' -and $out.Text -like '*TEST RESULT: FAILED*') 'a missing prepared image is reported and is never a pass'

    $recorder = New-Recorder
    $recorder.Hooks.Prepare = { param($buildDir) $env:PATH = "T:\fake;$env:PATH"; $env:CFB_NEW_VAR = '1' }
    $recorder.Hooks.Build = { param($buildDir, $jobs, $targets) @{ Exit = 1; TimedOut = $false; Text = "FAILED: x.obj`nerror: simulated compile failure" } }
    $recorder.Hooks.Stale = { param($buildDir, $jobs, $targets) @($targets) }
    $out = Invoke-Captured { Invoke-FocusedTests @('GameplayProbe') 1 'T:\build' $recorder.Hooks }
    Check ($out.Code -eq 1 -and $out.Text -like '*simulated compile failure*' -and $out.Text -like '*ninja exit 1*' -and $out.Text -like '*TEST RESULT: FAILED*' -and
        @($recorder.Runs | Where-Object { $_.Name -like 'cfb-*' }).Count -eq 0 -and $recorder.Runs.Count -eq 2 -and $out.Text -like '*blocked*cfb-gameplay-probe-tests*') 'a compilation failure blocks its suites, the independent scripts still run'
    Check ($env:PATH -eq $originalPath -and -not $env:CFB_NEW_VAR) 'the environment is restored after a build failure'

    $recorder = New-Recorder
    $recorder.Hooks.Build = { param($buildDir, $jobs, $targets) @{ Exit = -1; TimedOut = $true; Text = '' } }
    $recorder.Hooks.Stale = { param($buildDir, $jobs, $targets) @($targets | Where-Object { $_ -eq 'cfb-update-tests' }) }
    $out = Invoke-Captured { Invoke-FocusedTests @('Updater') 1 'T:\build' $recorder.Hooks }
    Check ($out.Code -eq 1 -and $out.Text -like '*timed out*' -and $out.Text -like '*TEST RESULT: FAILED*') 'a build timeout is reported with the summary'
    Check (@($recorder.Runs.Name) -notcontains 'cfb-update-tests' -and @($recorder.Runs.Name) -contains 'cfb-download-tests') 'only the targets the build left stale are not run'

    $recorder = New-Recorder
    $recorder.Hooks.Prepare = { param($buildDir) $env:PATH = "T:\fake;$env:PATH"; Stop-Tool 'MSYS2 is not installed' }
    $out = Invoke-Captured { Invoke-FocusedTests @('GameplayProbe') 1 'T:\build' $recorder.Hooks }
    Check ($out.Code -eq 1 -and $out.Text -like '*MSYS2 is not installed*' -and $out.Text -like '*TEST RESULT: FAILED*' -and $recorder.Builds.Count -eq 0) 'a missing dependency ends in the summary instead of the helper''s exit'
    Check ($env:PATH -eq $originalPath) 'the environment is restored after a dependency failure'

    $recorder = New-Recorder
    $recorder.Hooks.Run = { param($name, $file, $arguments)
        $recorder.Runs.Add(@{ Name = $name })
        if ($name -eq 'cfb-update-network-tests') { return [pscustomobject]@{ Name = $name; Code = -1073741819; Status = 'crashed'; Seconds = 1.0; Tail = @('last words'); Detail = 'exit code -1073741819, 0xC0000005 (Windows exception: access violation)' } }
        New-FocusedResult $name 'passed' 0 'exit code 0' }.GetNewClosure()
    $out = Invoke-Captured { Invoke-FocusedTests @('Updater') 1 'T:\build' $recorder.Hooks }
    Check ($out.Code -eq 1 -and $out.Text -like '*TEST SUITE CRASHED: cfb-update-network-tests*0xC0000005*' -and $out.Text -like '*last words*' -and
        $out.Text -like '*TEST RESULT: FAILED (1 of 7 suites did not pass)*' -and @($recorder.Runs.Name) -contains 'cfb-download-tests') 'a crashing suite is named with its exception code and output, and the later suites still run'
} finally {
    $env:PATH = $originalPath
    Remove-Item Env:CFB_TEST_SENTINEL, Env:CFB_NEW_VAR -ErrorAction SilentlyContinue
    if ($savedRoot) { $env:CFB_GAME_ROOT = $savedRoot } else { Remove-Item Env:CFB_GAME_ROOT -ErrorAction SilentlyContinue }
}

$temp = [IO.Path]::GetFullPath([IO.Path]::GetTempPath())
$dir = [IO.Path]::GetFullPath((Join-Path $temp ('cfb-focused-modes-tests-' + [guid]::NewGuid().ToString('N'))))
if (-not $dir.StartsWith($temp, [StringComparison]::OrdinalIgnoreCase) -or $dir.TrimEnd('\') -eq $temp.TrimEnd('\')) { throw "Unsafe test folder $dir" }
$realRoot = $script:RepoRoot
New-Item -ItemType Directory -Path $dir | Out-Null
try {
    $script:RepoRoot = $dir
    Check ($null -eq (Get-PreparedGameRoot)) 'no prepared image is found in an empty tree'
    $data = Join-Path $dir 'game\prepared\CUSA14836-1.00\data'
    New-Item -ItemType Directory -Path $data -Force | Out-Null
    Check ($null -eq (Get-PreparedGameRoot)) 'a prepared folder without Base.cpk is not used'
    [IO.File]::WriteAllText((Join-Path $data 'Base.cpk'), 'x')
    Check ((Get-PreparedGameRoot) -eq (Join-Path $dir 'game\prepared\CUSA14836-1.00')) 'the prepared folder with Base.cpk is found'
} finally {
    $script:RepoRoot = $realRoot
    if ((Split-Path -Leaf $dir) -like 'cfb-focused-modes-tests-*' -and $dir.StartsWith($temp, [StringComparison]::OrdinalIgnoreCase) -and (Test-Path -LiteralPath $dir)) {
        Remove-Item -LiteralPath $dir -Recurse -Force
    }
}

$script = Get-Content -LiteralPath (Join-Path $Root 'tools\test.ps1') -Raw
Check ($script.Contains('[switch]$GameplayProbe') -and $script.Contains('[switch]$Updater') -and $script.Contains('[switch]$BugReport') -and $script.Contains('[switch]$Localization') -and $script.Contains('[switch]$Gpu') -and $script.Contains('[switch]$Packaging') -and $script.Contains('[switch]$Controllers') -and $script.Contains('[switch]$NoClothes') -and $script.Contains('[switch]$Install') -and $script.Contains('[switch]$Rapunzel') -and $script.Contains('[switch]$Cutscenes') -and $script.Contains('[switch]$SaveData') -and $script.Contains('[switch]$Parity') -and $script.Contains('Invoke-FocusedTests $focused $Jobs $buildDir') -and
    $script.Contains("_test_modes.ps1") -and $script.Contains("ContainsKey('Jobs')")) 'tools\test.ps1 exposes the modes, passes -Jobs and loads the shared helpers'
Check ($script.IndexOf('Invoke-FocusedTests') -lt $script.IndexOf("Invoke-ValidationBlock 'dependencies'")) 'the focused dispatch precedes the full suite''s own preparation'
$agentsFile = Join-Path $Root 'AGENTS.md'
if (Test-Path -LiteralPath $agentsFile -PathType Leaf) {
    $agents = Get-Content -LiteralPath $agentsFile -Raw
    Check ($agents.Contains('tools/test.ps1') -and $agents -match 'nico comando') 'AGENTS.md carries the rule that every automated test runs through tools/test.ps1'
}

# -UpdaterUI with recorded build and launch steps: synthetic programs, a private temporary folder, no launcher.
. (Join-Path $Root 'tools\_release.ps1')
. (Join-Path $Root 'tools\_updater_ui.ps1')
$uiTemp = [IO.Path]::GetFullPath((Join-Path ([IO.Path]::GetTempPath()) ('cfb-focused-ui-tests-' + [guid]::NewGuid().ToString('N'))))
New-Item -ItemType Directory -Path $uiTemp | Out-Null
$junction = $null
try {
    $uiBin = Join-Path $uiTemp 'build\bin'
    New-Item -ItemType Directory -Path $uiBin -Force | Out-Null
    foreach ($file in 'cfb-updater-ui.exe', 'trg-updater.exe', 'SDL3.dll', 'libc++.dll', 'libwinpthread-1.dll') {
        [IO.File]::WriteAllText((Join-Path $uiBin $file), "synthetic $file")
    }
    # Only llvm-objdump is replaced; the real DLL walk is covered by updater_ui_prepare_tests.ps1.
    function Get-Imports([string]$Path, [string]$Objdump) { if ($Path -like '*cfb-updater-ui.exe') { 'SDL3.dll', 'libc++.dll', 'libwinpthread-1.dll', 'KERNEL32.dll' } }
    $files = Get-UpdaterUiFiles (Join-Path $uiTemp 'build') @($uiBin) 'synthetic-objdump'
    Check (@(Get-UpdaterRequiredFiles $Root | Where-Object { -not $files.Contains($_) }).Count -eq 0) 'the UI test package holds every file an update requires'

    $folder = New-UpdaterUiFolder $uiTemp
    $package = New-UpdaterUiPackage $folder $files '0.1.1'
    # Small enough for the socket buffer: this one thread is both ends of the connection.
    $small = @{ Name = 'small.zip'; Zip = Join-Path $uiTemp 'small.zip' }
    [IO.File]::WriteAllText($small.Zip, ('x' * 4000))
    $listener = New-Object Net.Sockets.TcpListener([Net.IPAddress]::Loopback, 0)
    $listener.Start()
    try {
        $requests = @{}
        $ask = {
            param($path)
            $client = New-Object Net.Sockets.TcpClient
            $client.Connect([Net.IPAddress]::Loopback, $listener.LocalEndpoint.Port)
            $stream = $client.GetStream()
            $bytes = [Text.Encoding]::ASCII.GetBytes("GET $path HTTP/1.1`r`nHost: 127.0.0.1`r`n`r`n")
            $stream.Write($bytes, 0, $bytes.Length)
            Invoke-UpdaterUiRequest $listener $small $requests 0
            $answer = New-Object IO.MemoryStream
            $stream.CopyTo($answer)
            $client.Close()
            , $answer.ToArray()
        }
        $reply = & $ask "/$($small.Name)"
        $text = [Text.Encoding]::ASCII.GetString($reply)
        $length = 4000
        Check ($text.StartsWith('HTTP/1.1 200 OK') -and $text.Contains("Content-Length: $length`r`n") -and
            $reply.Length -eq $text.IndexOf("`r`n`r`n") + 4 + $length -and $requests["/$($small.Name)"] -eq 1) 'the local server sends the whole package with its length'
        Check ([Text.Encoding]::ASCII.GetString((& $ask '/notes')).Contains("Version $script:UpdaterUiVersion")) 'the local server shows release notes for the offered version'
        Check ([Text.Encoding]::ASCII.GetString((& $ask '/../secret')).StartsWith('HTTP/1.1 404')) 'the local server serves nothing else'
    } finally { $listener.Stop() }
    $releaseFile = Join-Path $folder 'release.json'
    Write-UpdaterUiRelease $releaseFile $package 'http://127.0.0.1:50000' '0.1.1'
    $release = Get-Content -LiteralPath $releaseFile -Raw | ConvertFrom-Json
    Check ($release.tag_name -eq 'v0.1.1' -and $release.assets[0].browser_download_url -eq "http://127.0.0.1:50000/$($package.Name)" -and
        $release.assets[0].name -eq 'CatherineFullBodyPC-v0.1.1-windows-x64.zip' -and $release.html_url -eq 'http://127.0.0.1:50000/notes') 'the synthetic release names the 0.1.1 package on this PC'
    Check (Remove-UpdaterUiFolder $folder $uiTemp) 'a prepared test folder is removed'

    $foreign = Join-Path $uiTemp 'keep'
    New-Item -ItemType Directory -Path $foreign | Out-Null
    [IO.File]::WriteAllText((Join-Path $foreign 'keep.txt'), 'keep')
    Check (-not (Remove-UpdaterUiFolder '' $uiTemp) -and -not (Remove-UpdaterUiFolder $foreign $uiTemp) -and
        -not (Remove-UpdaterUiFolder $uiTemp $uiTemp) -and -not (Remove-UpdaterUiFolder $Root $uiTemp)) 'only a folder the command made is removed'
    $linked = New-UpdaterUiFolder $uiTemp
    $junction = Join-Path $linked 'link'
    New-Item -ItemType Junction -Path $junction -Target $foreign | Out-Null
    Check (-not (Remove-UpdaterUiFolder $linked $uiTemp) -and (Test-Path -LiteralPath (Join-Path $foreign 'keep.txt'))) 'a test folder holding a link is left alone'
    [IO.Directory]::Delete($junction)
    $junction = $null
    Check (Remove-UpdaterUiFolder $linked $uiTemp) 'it is removed once the link is gone'
    Check ($(try { New-UpdaterUiFolder (Join-Path $Root 'tests'); $false } catch { $true })) 'no test folder is made inside the repository'

    $apply = {
        param($context)
        $seen.Environment = @{ Test = $env:CFB_UPDATE_TEST; Json = $env:CFB_UPDATE_TEST_RELEASE_JSON; Hash = $env:CFB_UPDATE_TEST_ASSET_SHA256
            Game = Test-Path Env:CFB_GAME_ROOT; Temp = $env:TEMP; Folder = $context.Folder }
        $seen.Context = $context
        if ($seen.Scenario -eq 'closed') { return }
        $context.Requests["/$($context.Package.Name)"] = 1
        Copy-Item -Path (Join-Path $context.Folder "package\$(Get-ReleaseName $script:UpdaterUiVersion)\*") -Destination $context.Install.Path -Recurse -Force
        Write-UpdaterUiText (Join-Path $context.Folder 'temp\work\trg-updater.log') "restart complete`nexit code: 0`n"
        if ($seen.Scenario -eq 'damaged') { [IO.File]::WriteAllText((Join-Path $context.Install.Path 'user\savedata\1\CUSA14836\SAVE0.DAT'), 'changed') }
    }
    $hooks = @{ Temp = $uiTemp; QuietSeconds = 0; Start = $apply; Processes = { param($folder) }
        Prepare = { param($buildDir) @{ DllFolders = @($uiBin); Objdump = 'synthetic-objdump' } }; Build = { param($buildDir, $jobs, $targets) $seen.Targets = $targets; @{ Exit = 0; TimedOut = $false; Text = '' } } }
    $env:CFB_GAME_ROOT = 'T:\real game'
    $before = Save-TestEnvironment
    $seen = @{ Scenario = 'updated' }
    $out = Invoke-Captured { Invoke-UpdaterUi 2 (Join-Path $uiTemp 'build') $hooks }
    Check ($out.Code -eq 0 -and $out.Text -like '*AUTOMATIC CHECKS PASSED*' -and -not (Test-Path -LiteralPath $seen.Context.Folder)) 'an installed update with kept player data passes and the test folder is removed'
    Check (($seen.Targets -join ',') -eq 'trg-updater,cfb-updater-ui') 'only the helper and the test launcher are built'
    $inside = $seen.Environment
    Check ($inside.Test -eq '1' -and $inside.Json -eq (Join-Path $inside.Folder 'release.json') -and $inside.Hash.Length -eq 64 -and
        -not $inside.Game -and $inside.Temp -eq (Join-Path $inside.Folder 'temp')) 'the launcher gets the update test variables, its own TEMP and no variable of the real game'
    $after = Save-TestEnvironment
    Check ($after.Count -eq $before.Count -and @($before.Keys | Where-Object { $after[$_] -ne $before[$_] }).Count -eq 0) 'the caller environment is restored after the UI test'
    foreach ($scenario in 'closed', 'damaged') {
        $seen = @{ Scenario = $scenario }
        $out = Invoke-Captured { Invoke-UpdaterUi 1 (Join-Path $uiTemp 'build') $hooks }
        Check ($out.Code -eq 1 -and $out.Text -like '*UPDATER UI TEST: FAILED*' -and (Test-Path -LiteralPath $seen.Context.Folder)) "a '$scenario' run fails and keeps its folder"
        Check ($out.Text -like '*settings kept*' -and $out.Text -like '*Reason: failed checks: *') "a '$scenario' run lists every check and why the folder stays"
        Check (Remove-UpdaterUiFolder $seen.Context.Folder $uiTemp) "the '$scenario' folder is then removed"
    }
    Remove-Item Env:CFB_GAME_ROOT -ErrorAction SilentlyContinue
    if ($savedRoot) { $env:CFB_GAME_ROOT = $savedRoot }

    # A stopped pipeline (Ctrl+C) skips everything but the finally block: it still reports each check and why.
    $session = [powershell]::Create()
    $state = [hashtable]::Synchronized(@{ Waiting = $false; Stopping = $false })
    try {
        [void]$session.AddScript({
            param($root, $temp, $bin, $state)
            foreach ($name in '_common', '_high_refresh', '_release', '_test_modes', '_updater_ui') { . (Join-Path $root "tools\$name.ps1") }
            function Get-Imports([string]$Path, [string]$Objdump) { if ($Path -like '*cfb-updater-ui.exe') { 'SDL3.dll', 'libc++.dll', 'libwinpthread-1.dll' } }
            Invoke-UpdaterUi 1 (Join-Path $temp 'build') @{ Temp = $temp; Start = { param($context) }
                Prepare = { param($buildDir) @{ DllFolders = @($bin); Objdump = 'synthetic-objdump' } }
                Build = { param($buildDir, $jobs, $targets) @{ Exit = 0; TimedOut = $false; Text = '' } }
                Processes = { param($folder) if (-not $state.Stopping) { $state.Waiting = $true; 'open' } } }
        }).AddArgument($Root).AddArgument($uiTemp).AddArgument($uiBin).AddArgument($state)
        $run = $session.BeginInvoke()
        $deadline = [DateTime]::UtcNow.AddSeconds(60)
        while (-not $state.Waiting -and -not $run.IsCompleted -and [DateTime]::UtcNow -lt $deadline) { Start-Sleep -Milliseconds 50 }
        $state.Stopping = $true
        $session.Stop()
        $text = ($session.Streams.Information | ForEach-Object { "$_" }) -join "`n"
        Check ($state.Waiting -and $text -like '*settings kept*' -and $text -like '*kept for inspection*' -and
            $text -like '*Reason: the run was stopped before the checks*' -and $text -notlike '*AUTOMATIC CHECKS PASSED*') 'an interrupted run reports the checks and why the folder stays'
    } finally { $session.Dispose() }

    $asked = & {
        function Get-Process([string[]]$Name) {
            $script:askedNames = $Name
            [pscustomobject]@{ Path = 'T:\cfb-updater-ui-x\install\catherine_full_body.exe' }
            [pscustomobject]@{ Path = 'T:\elsewhere\catherine_full_body.exe' }
        }
        @(Get-UpdaterUiProcesses 'T:\cfb-updater-ui-x')
    }
    Check (@($asked).Count -eq 1 -and ($script:askedNames -join ',') -eq 'catherine_full_body,trg-updater') 'only this run''s processes are looked for, by name'
    $config = Get-Content -LiteralPath (Join-Path $Root 'tests\update_ui_config.cpp') -Raw
    $cmake = Get-Content -LiteralPath (Join-Path $Root 'CMakeLists.txt') -Raw
    $shipped = Get-Content -LiteralPath (Join-Path $Root 'launcher\update_config.cpp') -Raw
    Check ($config.Contains('CFB_UPDATE_TEST_RELEASE_JSON') -and -not $shipped.Contains('CFB_UPDATE_TEST') -and -not $shipped.Contains('getenv')) 'only the test launcher reads the synthetic update variables'
    Check ($config.Contains('IsLoopbackUrl(url)') -and $config.Contains('updater-ui-test.txt') -and
        $cmake.Contains('add_executable(cfb-updater-ui EXCLUDE_FROM_ALL')) 'the test launcher takes updates from this PC only, for a prepared folder, outside the default build'
    Check (-not (Get-Content -LiteralPath (Join-Path $Root 'tools\package.ps1') -Raw).Contains('updater-ui') -and
        $script.Contains('Invoke-UpdaterUi $Jobs $buildDir')) 'the package never takes the test launcher and tools\test.ps1 exposes the mode'
} finally {
    if ($junction -and (Test-Path -LiteralPath $junction)) { [IO.Directory]::Delete($junction) }
    if ((Split-Path -Leaf $uiTemp) -like 'cfb-focused-ui-tests-*' -and (Test-Path -LiteralPath $uiTemp)) {
        Remove-Item -LiteralPath $uiTemp -Recurse -Force
    }
}

$pwsh = (Get-Process -Id $PID).Path
$ErrorActionPreference = 'Continue'

# The real tools\test.ps1 and helpers, copied to a temporary tree; only the compiler, ninja, MSYS2 and native test process
# boundaries are replaced by recorders appended to the copy.
$boundaries = @'

function Initialize-BuildDependencies {
    Add-Content -LiteralPath $env:CFB_FAKE_LOG -Value 'deps'
    if ($env:CFB_FAKE_SCENARIO -eq 'deps-fail') { Stop-Tool 'MSYS2 is not installed' }
    $env:PATH = "X:\fake;$env:PATH"
    @{ FFmpegPrefix = 'X:\ffmpeg' }
}
function Initialize-CMakeBuild { Add-Content -LiteralPath $env:CFB_FAKE_LOG -Value 'configure'; $false }
function Install-FFmpegRuntime { Add-Content -LiteralPath $env:CFB_FAKE_LOG -Value 'runtime' }
function Invoke-Ninja([string]$BuildDir, [int]$Jobs, [string[]]$Targets, [bool]$DryRun, [int]$Seconds = 1800) {
    Add-Content -LiteralPath $env:CFB_FAKE_LOG -Value "ninja jobs=$Jobs targets=$($Targets -join ',')"
    if ($env:CFB_FAKE_SCENARIO -eq 'build-fail') { return @{ Exit = 1; TimedOut = $false; Text = 'error: simulated compile failure' } }
    @{ Exit = 0; TimedOut = $false; Text = 'ninja: no work to do.' }
}
function Start-TestProcess([string]$Name, [string]$File, [string[]]$Arguments = @(), [int]$TimeoutSeconds = 600, [string]$WorkingDirectory = '',
                           [hashtable]$Environment = @{}, [switch]$SharedTemporary) {
    $result = [pscustomobject]@{ Name = $Name; Code = 0; Status = 'passed'; Seconds = 0.1; Tail = @(); Detail = 'exit code 0' }
    if ($File -eq 'ninja') {
        Add-Content -LiteralPath $env:CFB_FAKE_LOG -Value "ninja jobs=$($Arguments[5]) targets=$($Arguments[6..($Arguments.Count - 1)] -join ',')"
        if ($env:CFB_FAKE_SCENARIO -eq 'build-fail') { $result.Code = 1; $result.Status = 'failed'; $result.Detail = 'error: simulated compile failure' }
    } else {
        Add-Content -LiteralPath $env:CFB_FAKE_LOG -Value "run $Name game=$env:CFB_GAME_ROOT"
        if ($env:CFB_FAKE_SCENARIO -eq "crash:$Name") {
            $result.Code = -1073741819; $result.Status = 'crashed'; $result.Detail = 'exit code -1073741819, 0xC0000005 (Windows exception: access violation)'
        }
    }
    $lines = @()
    if ($Name -eq 'cfb-game-timing-tests') {
        $lines = @(foreach ($fps in $script:HrRates) { foreach ($category in $script:HrCategories.Keys) { "MATRIX $fps $category PASS unicorn x" } }) + 'MATRIX 0 refused PASS native x'
    }
    return @{ Process = $null; OnLine = $null; Tag = $null; Clock = [System.Diagnostics.Stopwatch]::StartNew(); Pending = @(); Result = $result; Lines = $lines }
}
function Read-TestProcess($Job) { foreach ($line in $Job.Lines) { & $Job.OnLine $line $Job }; $Job.Lines = @(); return $false }
function Complete-TestProcess($Job) { return $Job.Result }
function Get-TestNode { [pscustomobject]@{ Source = 'X:\node.exe'; Version = '22.15.0' } }
function Get-Python { @{ Exe = $env:CFB_INVENTORY_PYTHON; Args = @() } }
function Get-UnicornPython { @{ Exe = 'X:\python.exe'; Args = @() } }
function Test-LgplFFmpegDll { $true }
function npx { $global:LASTEXITCODE = 1 }
function Start-Process { @{ HasExited = $true; Id = 0 } }
'@
$entryTemp = [IO.Path]::GetFullPath([IO.Path]::GetTempPath())
$entryDir = [IO.Path]::GetFullPath((Join-Path $entryTemp ('cfb-focused-entry-tests-' + [guid]::NewGuid().ToString('N'))))
if (-not $entryDir.StartsWith($entryTemp, [StringComparison]::OrdinalIgnoreCase) -or $entryDir.TrimEnd('\') -eq $entryTemp.TrimEnd('\')) { throw "Unsafe test folder $entryDir" }
$entryPath = $env:PATH
# The copied tree and the children's temporary folder stand beside each other: no folder above a checkout is used.
$tree = Join-Path $entryDir 'tree'
$childTemp = Join-Path $entryDir 'temp'
$savedVariables = @{ TMP = $env:TMP; TEMP = $env:TEMP; TMPDIR = $env:TMPDIR }
# Only the suite inventory runs for real; every Python step stays recorded.
$realPython = Get-Python
$env:CFB_INVENTORY_PYTHON = "$(& $realPython.Exe @($realPython.Args) -c 'import sys; print(sys.executable)')"
try {
    New-Item -ItemType Directory -Path (Join-Path $tree 'tools'), (Join-Path $tree 'tests\support'), $childTemp -Force | Out-Null
    Copy-Item -Path (Join-Path $Root 'tools\*.ps1'), (Join-Path $Root 'tools\*.py') -Destination (Join-Path $tree 'tools')
    Copy-Item -LiteralPath (Join-Path $Root 'tests\support\test_temp_dir.ps1') -Destination (Join-Path $tree 'tests\support')
    Add-Content -LiteralPath (Join-Path $tree 'tools\_test_modes.ps1') -Value $boundaries
    foreach ($variable in 'TMP', 'TEMP', 'TMPDIR') { Set-Item -LiteralPath "Env:$variable" -Value $childTemp }
    $image = Join-Path $tree 'game\prepared\CUSA14836-1.00\data'
    $env:CFB_FAKE_LOG = Join-Path $entryDir 'calls.log'
    $entryScript = Join-Path $tree 'tools\test.ps1'
    $runEntry = {
        param([string]$Scenario, [string[]]$Arguments)
        $env:CFB_FAKE_SCENARIO = $Scenario
        Remove-Item -LiteralPath $env:CFB_FAKE_LOG -ErrorAction SilentlyContinue
        $text = (& $pwsh -NoProfile -NonInteractive -ExecutionPolicy Bypass -File $entryScript @Arguments 2>&1 | ForEach-Object { "$_" }) -join "`n"
        $calls = if (Test-Path -LiteralPath $env:CFB_FAKE_LOG) { @(Get-Content -LiteralPath $env:CFB_FAKE_LOG) } else { @() }
        @{ Code = $LASTEXITCODE; Text = $text; Calls = $calls }
    }

    $r = & $runEntry 'pass' @('-GameplayProbe', '-Jobs', '4')
    Check ($r.Code -eq 1 -and $r.Text -like '*prepared game image*did NOT execute*' -and $r.Text -like '*VALIDATION FAILED*' -and
        $r.Text -notlike '*cannot be found on this object*') 'the real entry point without a prepared image reports it and fails'
    New-Item -ItemType Directory -Path $image -Force | Out-Null
    [IO.File]::WriteAllText((Join-Path $image 'Base.cpk'), 'x')
    $r = & $runEntry 'pass' @('-GameplayProbe', '-Jobs', '4')
    Check ($r.Code -eq 0 -and $r.Text -like '*VALIDATION PASSED*' -and $r.Text -like '*Test suites: 3*' -and $r.Text -notlike '*cannot be found on this object*') 'the real entry point runs GameplayProbe and passes'
    Check ($r.Calls[0] -eq 'deps' -and $r.Calls[1] -eq 'configure' -and $r.Calls -contains 'ninja jobs=4 targets=cfb-gameplay-probe-tests' -and
        $r.Calls -contains 'runtime' -and @($r.Calls | Where-Object { $_ -like 'run *' }).Count -eq 3 -and
        $r.Calls[-1] -eq "run cfb-gameplay-probe-tests game=$(Join-Path $tree 'game\prepared\CUSA14836-1.00')") 'GameplayProbe prepares, configures, builds with -Jobs 4 and runs the probe last with the prepared image'
    $r = & $runEntry 'pass' @('-Updater', '-Jobs', '2')
    Check ($r.Code -eq 0 -and $r.Text -like '*VALIDATION PASSED*' -and $r.Text -like '*Test suites: 7*' -and $r.Calls -contains 'ninja jobs=2 targets=trg-updater,cfb-updater-ui,cfb-update-restart-marker,cfb-update-tests,cfb-update-network-tests,cfb-update-helper-tests,cfb-download-tests' -and
        @($r.Calls | Where-Object { $_ -like 'run cfb-update-*' -or $_ -like 'run cfb-download-tests*' }).Count -eq 4) 'the real entry point runs Updater and passes'
    $r = & $runEntry 'build-fail' @('-Updater')
    Check ($r.Code -eq 1 -and $r.Text -like '*simulated compile failure*' -and $r.Text -like '*VALIDATION FAILED*' -and $r.Text -like '*blocked*cfb-update-tests*' -and
        @($r.Calls | Where-Object { $_ -like 'run cfb-*' }).Count -eq 0) 'a compilation failure through the real entry point blocks the suites it left stale'
    $r = & $runEntry 'deps-fail' @('-GameplayProbe')
    Check ($r.Code -eq 1 -and $r.Text -like '*MSYS2 is not installed*' -and $r.Text -like '*VALIDATION FAILED*') 'a dependency failure through the real entry point fails the report'
    $r = & $runEntry 'crash:cfb-update-network-tests' @('-Updater')
    Check ($r.Code -eq 1 -and $r.Text -like '*cfb-update-network-tests  (CRASHED*0xC0000005*' -and $r.Text -like '*VALIDATION FAILED*' -and
        @($r.Calls | Where-Object { $_ -like 'run cfb-download-tests*' }).Count -eq 1) 'a crashing suite through the real entry point is named and the next one still runs'

    $bin = Join-Path $tree 'build\cmake\clang64\bin'
    New-Item -ItemType Directory -Path $bin, (Join-Path $tree 'server\online\test') -Force | Out-Null
    foreach ($library in 'avcodec', 'avutil', 'swscale') { [IO.File]::WriteAllText((Join-Path $bin "$library-1.dll"), 'x') }
    [IO.File]::WriteAllText((Join-Path $bin '..\CMakeCache.txt'), 'CFB_FFMPEG_PREFIX:PATH=X:/ffmpeg')
    [IO.File]::WriteAllText((Join-Path $tree 'server\online\test\a.test.js'), '')
    $report = {
        Get-Content -LiteralPath (Join-Path $tree 'build\logs\validation\latest\summary.txt') -Raw
        $latest = Get-ChildItem -LiteralPath (Join-Path $tree 'build\logs\validation') -Directory -Filter 'run_*' | Sort-Object Name | Select-Object -Last 1
        Get-Content -LiteralPath (Join-Path $latest.FullName 'summary.json') -Raw | ConvertFrom-Json
    }

    # The inventory of the latest run holds each of its suite steps once, with the run's own counts.
    $listed = {
        param($Result, $Summary)
        $latest = Get-ChildItem -LiteralPath (Join-Path $tree 'build\logs\validation') -Directory -Filter 'run_*' | Sort-Object Name | Select-Object -Last 1
        $file = Join-Path $latest.FullName 'suite_inventory.json'
        if (-not (Test-Path -LiteralPath $file)) { return $false }
        $inventory = Get-Content -LiteralPath $file -Raw | ConvertFrom-Json
        $steps = @($Summary.steps | Where-Object { $_.stage -ne 'Build' })
        $states = @{ passed = 'passed'; failed = 'failed'; crashed = 'crashed'; blocked = 'blocked'; skipped = 'skipped'; notRun = 'not run' }
        $same = @($states.Keys | Where-Object { $inventory.totals.$_ -ne @($steps | Where-Object status -eq $states[$_]).Count }).Count -eq 0
        $inventory.totals.suites -eq $steps.Count -and @($inventory.suites).Count -eq $steps.Count -and $same -and $inventory.matchesExecutor -and
            (Test-Path -LiteralPath (Join-Path $latest.FullName 'suite_inventory.txt')) -and $Result.Text -like "*SUMMARY*Test suites: $($steps.Count)*Inventory: *suite_inventory.txt*" -and
            $Result.Text -cnotlike '*SUITE INVENTORY*'
    }
    $r = & $runEntry 'pass' @('-Jobs', '2')
    $text, $json = & $report
    Check (& $listed $r $json) 'an incomplete run lists its suites in the inventory'
    Check ($r.Code -eq 2 -and $text -like '*VALIDATION INCOMPLETE*' -and $text -like '*`[not run`] unicorn_msg_dialog*') 'without the original executable the tests are incomplete, never passed'
    Check ($json.completed -eq $json.total) "every planned step is accounted for ($($json.completed)/$($json.total))"

    [IO.File]::WriteAllText((Join-Path $tree 'game\prepared\CUSA14836-1.00\eboot.bin'), 'x')
    $r = & $runEntry 'pass' @('-Rapunzel', '-Jobs', '2')
    $text, $json = & $report
    $ran = @($r.Calls | Where-Object { $_ -like 'run *' } | ForEach-Object { $_.Substring(4) -replace ' game=.*$', '' })
    Check ($r.Code -eq 0 -and $json.completed -eq $json.total -and ($ran -join ',') -eq 'cfb-rapunzel-font-tests,unicorn_rapunzel_font' -and
        $r.Calls -contains 'ninja jobs=2 targets=cfb-rapunzel-font-tests') 'Rapunzel builds its suite, then runs it and the game''s font code under Unicorn'
    $r = & $runEntry 'crash:unicorn_rapunzel_font' @('-Rapunzel')
    Check ($r.Code -eq 1) 'a failing Unicorn check fails the Rapunzel mode'
    foreach ($scenario in 'build-fail', 'deps-fail') {
        $r = & $runEntry $scenario @('-Rapunzel')
        $text, $null = & $report
        Check ($r.Code -eq 1 -and @($r.Calls | Where-Object { $_ -like 'run *' }).Count -eq 0 -and
            $text -like '*blocked*unicorn_rapunzel_font*') "$scenario blocks the Rapunzel checks"
    }
    $r = & $runEntry 'pass' @('-Cutscenes', '-Jobs', '2')
    $text, $json = & $report
    $ran = @($r.Calls | Where-Object { $_ -like 'run *' } | ForEach-Object { $_.Substring(4) -replace ' game=.*$', '' })
    Check ($r.Code -eq 0 -and $json.completed -eq $json.total -and
        ($ran -join ',') -eq 'cfb-game-patch-tests,cfb-build-compat-tests,cfb-build-diagnostics-tests,cfb-launcher-ui-tests,cfb-localization-tests,unicorn_cutscene_borders') 'Cutscenes runs its suites, then the game''s bars and fade under Unicorn'
    $r = & $runEntry 'crash:unicorn_cutscene_borders' @('-Cutscenes')
    Check ($r.Code -eq 1) 'a failing Unicorn check fails the Cutscenes mode'
    $r = & $runEntry 'build-fail' @('-Cutscenes')
    $text, $null = & $report
    Check ($r.Code -eq 1 -and @($r.Calls | Where-Object { $_ -like 'run *' }).Count -eq 0 -and $text -like '*blocked*unicorn_cutscene_borders*') 'a failed build blocks the Cutscenes checks'
    $r = & $runEntry 'pass' @('-SaveData', '-Jobs', '2')
    $text, $json = & $report
    $ran = @($r.Calls | Where-Object { $_ -like 'run *' } | ForEach-Object { $_.Substring(4) -replace ' game=.*$', '' })
    Check ($r.Code -eq 0 -and $json.completed -eq $json.total -and
        ($ran -join ',') -eq 'cfb-savedata-tests,cfb-save-progress-tests,cfb-file-overlay-tests,cfb-exit-game-tests,unicorn_save_progress') 'SaveData runs its suites, then the game''s save code under Unicorn'
    $r = & $runEntry 'crash:unicorn_save_progress' @('-SaveData')
    Check ($r.Code -eq 1) 'a failing Unicorn check fails the SaveData mode'
    $r = & $runEntry 'build-fail' @('-SaveData')
    $text, $null = & $report
    Check ($r.Code -eq 1 -and @($r.Calls | Where-Object { $_ -like 'run *' }).Count -eq 0 -and $text -like '*blocked*unicorn_save_progress*') 'a failed build blocks the SaveData checks'
    $r = & $runEntry 'pass' @('-Parity', '-Jobs', '2')
    $text, $json = & $report
    $ran = @($r.Calls | Where-Object { $_ -like 'run *' } | ForEach-Object { $_.Substring(4) -replace ' game=.*$', '' })
    Check ($r.Code -eq 0 -and $json.completed -eq $json.total -and
        ($ran[-5..-1] -join ',') -eq 'unicorn_rapunzel_font,unicorn_cutscene_borders,unicorn_save_progress,parity_report_tests,parity_matrix') 'Parity runs its suites and the Unicorn checks, then the matrix'
    Check (& $listed $r $json) 'a focused mode writes the inventory of its suites'
    $r = & $runEntry 'build-fail' @('-Parity')
    $text, $null = & $report
    Check ($r.Code -eq 1 -and $text -like '*blocked*unicorn_cutscene_borders*' -and @($r.Calls | Where-Object { $_ -like 'run parity_matrix*' }).Count -eq 1) 'a failed build still ends with the matrix'
    $text, $json = & $report
    Check ((& $listed $r $json) -and $r.Text -like '*Build: FAIL*Blocked: *') 'a failed build still writes the inventory, blocked suites included'
    $r = & $runEntry 'pass' @('-Unicorn', '-Jobs', '2')
    $text, $json = & $report
    Check ($r.Code -eq 0 -and $json.completed -eq $json.total -and @($r.Calls | Where-Object { $_ -like 'run unicorn_rapunzel_font *' }).Count -eq 1 -and
        @($r.Calls | Where-Object { $_ -like 'run unicorn_save_progress *' }).Count -eq 1 -and
        @($r.Calls | Where-Object { $_ -like 'run unicorn_cutscene_borders *' }).Count -eq 1) '-Unicorn runs the Rapunzel font, cutscene borders and save progress checks'

    $r = & $runEntry 'pass' @('-All', '-Jobs', '2')
    $text, $json = & $report
    $ran = @($r.Calls | Where-Object { $_ -like 'run *' } | ForEach-Object { $_.Substring(4) -replace ' game=.*$', '' })
    Check ($r.Code -eq 0 -and $text -like '*VALIDATION PASSED*' -and $text -like '*Build: PASS*Standard tests: PASS*HighRefresh: PASS*' -and
        $text -like '*HighRefresh matrix: 30 PASS | 60 PASS*240 PASS*') "-All passes with one report for the three stages ($($r.Code): $($r.Text))"
    Check ($json.completed -eq $json.total -and $ran[0] -eq 'build-game' -and $ran -contains 'unicorn_rapunzel_font' -and $ran -contains 'unicorn_cutscene_borders' -and $ran -contains 'unicorn_save_progress' -and @($ran | Group-Object | Where-Object Count -gt 1).Count -eq 0) '-All builds the game first and runs every suite exactly once'
    Check (& $listed $r $json) '-All writes the inventory of every suite without running any again'

    $r = & $runEntry 'crash:cfb-game-patch-tests' @('-Jobs', '2')
    $text, $json = & $report
    Check ($r.Code -eq 1 -and $text -like '*Standard tests: FAIL*HighRefresh: FAIL*' -and $text -like '*cfb-game-patch-tests  (CRASHED*' -and
        @($r.Calls | Where-Object { $_ -like 'run cfb-game-patch-tests *' }).Count -eq 1 -and @($r.Calls | Where-Object { $_ -like 'run cfb-online-hle-tests *' }).Count -eq 1) 'a crash fails both stages that need the suite, which ran once, and the rest still run'
    Check ((& $listed $r $json) -and $r.Text -like '*Crashed: 1*') 'a failed run keeps its exit code and lists the crash in the inventory'

    $r = & $runEntry 'pass' @('-HighRefresh', '-Jobs', '2')
    $text, $json = & $report
    Check ($r.Code -eq 0 -and $json.completed -eq $json.total -and $text -like '*HighRefresh: PASS*' -and $r.Calls -contains 'ninja jobs=2 targets=cfb-game-timing-tests,cfb-frame-pacing-tests,cfb-game-patch-tests,cfb-engine-probe-tests,cfb-gameplay-probe-tests,cfb-present-tests,cfb-jaguar-recip-tests,cfb-build-compat-tests') "-HighRefresh builds only its targets ($($r.Code): $($r.Text))"
    Check (& $listed $r $json) '-HighRefresh writes its inventory'
    Check ($env:PATH -eq $entryPath) 'the child runs did not change this environment'
    Check (@(Get-ChildItem -LiteralPath $childTemp -Force).Count -eq 0) 'every run, passing or failing, removed its own temporary folder'
} finally {
    foreach ($variable in 'TMP', 'TEMP', 'TMPDIR') { Set-Item -LiteralPath "Env:$variable" -Value $savedVariables[$variable] }
    Remove-Item Env:CFB_FAKE_LOG, Env:CFB_FAKE_SCENARIO, Env:CFB_INVENTORY_PYTHON -ErrorAction SilentlyContinue
    if ((Split-Path -Leaf $entryDir) -like 'cfb-focused-entry-tests-*' -and $entryDir.StartsWith($entryTemp, [StringComparison]::OrdinalIgnoreCase) -and (Test-Path -LiteralPath $entryDir)) {
        Remove-Item -LiteralPath $entryDir -Recurse -Force
    }
}
$linuxArgs = Get-LinuxTestArguments @() 2 'UbuntuBuild' '/mnt/s/repo'
Check (($linuxArgs -join ' ') -eq '-d UbuntuBuild --exec /usr/bin/env -u DISPLAY -u WAYLAND_DISPLAY /bin/bash /mnt/s/repo/tools/build.sh --test --jobs 2') '-Linux alone runs build.sh --test with no display variables'
foreach ($mode in @($script:LinuxModeOptions.Keys | Where-Object { $_ })) {
    $linuxArgs = Get-LinuxTestArguments @($mode) 4 'D' '/r'
    Check ($linuxArgs[-3] -eq $script:LinuxModeOptions[$mode] -and $linuxArgs[-1] -eq '4') "-Linux -$mode maps to build.sh $($script:LinuxModeOptions[$mode])"
}
$linuxArgs = Get-LinuxTestArguments @('UpdaterUI') 4 'D' '/r'
Check (($linuxArgs -join ' ') -eq '-d D --exec /bin/bash /r/tools/build.sh --updater-ui --jobs 4') 'only the manual -Linux -UpdaterUI keeps the display variables'
Check ($(try { Get-LinuxTestArguments @('Updater', 'BugReport') 4 'D' '/r'; $false } catch { $_.Exception.Message -like '*one mode at a time*' })) '-Linux refuses two modes in one run'
Check ($(try { Get-LinuxTestArguments @('Nothing') 4 'D' '/r'; $false } catch { $_.Exception.Message -like '*has no -Nothing mode*' })) '-Linux refuses an unknown mode'
Check ($(try { Get-LinuxTestArguments @() 4 'D' 'S:\repo'; $false } catch { $_.Exception.Message -like '*no Linux path*' })) '-Linux refuses a repository path that is not a Linux path'
$linuxRuns = New-Object System.Collections.Generic.List[object]
$linuxHooks = @{
    Probe = { param($distro) $null }
    Path = { param($distro, $path) '/mnt/s/repo' }
    Run = { param($name, $arguments) $linuxRuns.Add(@($arguments)); New-FocusedResult $name 'passed' 0 'exit code 0' }.GetNewClosure()
}
$out = Invoke-Captured { Invoke-LinuxTests @('Updater') 2 'UbuntuBuild' $linuxHooks }
Check ($out.Code -eq 0 -and $out.Text -like '*TEST RESULT: ALL 1 SUITES PASSED*' -and $linuxRuns.Count -eq 1 -and $linuxRuns[0] -contains '--updater' -and $linuxRuns[0][1] -eq 'UbuntuBuild') '-Linux -Updater runs build.sh --updater once in the named distribution and passes'
$linuxHooks.Run = { param($name, $arguments) New-FocusedResult $name 'failed' 1 'exit code 1' }
$out = Invoke-Captured { Invoke-LinuxTests @() 4 'UbuntuBuild' $linuxHooks }
Check ($out.Code -ne 0 -and $out.Text -like '*TEST RESULT: FAILED*') 'a failing Linux run prints TEST RESULT: FAILED'
$linuxHooks.Probe = { param($distro) "WSL distribution $distro is not usable" }
$linuxHooks.Run = { param($name, $arguments) throw 'must not run' }
$out = Invoke-Captured { Invoke-LinuxTests @() 4 'Missing' $linuxHooks }
Check ($out.Code -ne 0 -and $out.Text -like '*Missing is not usable*' -and $out.Text -notlike '*must not run*') 'an unusable WSL distribution is reported and nothing runs'
$linuxHooks.Probe = { param($distro) throw 'must not probe' }
$out = Invoke-Captured { Invoke-LinuxTests @() 4 '' $linuxHooks }
Check ($out.Code -ne 0 -and $out.Text -like '*No WSL distribution is the Ubuntu 20.04 build environment*' -and $out.Text -notlike '*must not*') 'with no build environment nothing is probed or run'

$deps = "SDL_VERSION=3.4.16`nNASM_VERSION=2.16.03`n"
$ready = "os ubuntu 20.04`nglibc 2.31`ntools ready`nsdl3 3.4.16`nNASM version 2.16.03 compiled on Jan 1 2025`n"
Check (Test-LinuxBuildFacts $ready $deps) 'the pinned Ubuntu 20.04 environment is accepted'
foreach ($change in @(@('ubuntu 20.04', 'ubuntu 24.04'), @('glibc 2.31', 'glibc 2.39'), @('tools ready', ''), @('sdl3 3.4.16', 'sdl3 3.2.0'), @('NASM version 2.16.03 ', 'NASM version 2.14.02 '))) {
    Check (-not (Test-LinuxBuildFacts $ready.Replace($change[0], $change[1]) $deps)) "an environment without '$($change[0])' is refused"
}
$asked = New-Object System.Collections.Generic.List[string]
$distroHooks = @{
    List = { "Ubuntu-24.04`0"; ''; 'OtherFocalBuild'; 'UbuntuBuild'; 'ReadyFocalBuild' }
    Facts = { param($distro) $asked.Add($distro); if ($distro -eq 'ReadyFocalBuild') { $ready } else { 'os ubuntu 24.04' } }.GetNewClosure()
}
Check ((Find-LinuxBuildDistro $distroHooks) -eq 'ReadyFocalBuild' -and ($asked -join ' ') -eq 'UbuntuBuild OtherFocalBuild ReadyFocalBuild') 'the build distribution is the first ready one, UbuntuBuild and the Focal names asked first'
$distroHooks.Facts = { param($distro) '' }
Check ((Find-LinuxBuildDistro $distroHooks) -eq '') 'no ready distribution gives an empty name'

$testEntry = Get-Content -LiteralPath (Join-Path $Root 'tools\test.ps1') -Raw
Check ($testEntry -match '\[switch\]\$Linux' -and $testEntry -like '*Invoke-LinuxTests*') 'tools\test.ps1 exposes -Linux through Invoke-LinuxTests'

$combined = (& $pwsh -NoProfile -NonInteractive -ExecutionPolicy Bypass -File (Join-Path $Root 'tools\test.ps1') -GameplayProbe -HighRefresh 2>&1 | ForEach-Object { "$_" }) -join "`n"
Check ($LASTEXITCODE -ne 0 -and $combined -like '*cannot be combined*') 'a focused mode combined with another mode is refused before anything is prepared'
$jobsOut = (& $pwsh -NoProfile -NonInteractive -ExecutionPolicy Bypass -File (Join-Path $Root 'tools\test.ps1') -Updater -Jobs 9 2>&1 | ForEach-Object { "$_" }) -join "`n"
Check ($LASTEXITCODE -ne 0 -and $jobsOut -like '*Jobs*') '-Jobs outside 1 to 4 is refused'

"focused test modes tests: $checks checks, $failures failures"
if ($failures) { exit 1 }
