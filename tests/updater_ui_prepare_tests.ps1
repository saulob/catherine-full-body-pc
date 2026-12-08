<#
.SYNOPSIS
  Runs the real preparation of tools\test.ps1 -UpdaterUI on the compiled test launcher and helper, with the script called
  from a PowerShell session as a person does, and downloads the package from its local server. The launcher is never
  started. Only the dependency sync, the build and the launch are replaced. Missing programs are a failure.
#>
$ErrorActionPreference = 'Stop'
$Root = Split-Path $PSScriptRoot -Parent
. (Join-Path $Root 'tools\_common.ps1')
. (Join-Path $Root 'tools\_release.ps1')

$failures = 0
$checks = 0
function Check([bool]$Condition, [string]$Text) {
    $script:checks++
    if (-not $Condition) { $script:failures++; Write-Host "FAIL $Text" -ForegroundColor Red }
}

$build = Join-Path $Root 'build\cmake\clang64'
$program = Join-Path $build 'bin\cfb-updater-ui.exe'
$helper = Join-Path $build 'bin\trg-updater.exe'
$cache = Join-Path $build 'CMakeCache.txt'
foreach ($needed in $program, $helper, $cache) {
    if (-not (Test-Path -LiteralPath $needed -PathType Leaf)) {
        "updater UI preparation tests: NOT RUN, $needed is missing (build it with tools\test.ps1 -Updater)"
        exit 1
    }
}
$toolBin = (Resolve-Toolchain 'auto').Bin
$ffmpeg = (Select-String -LiteralPath $cache -Pattern '^CFB_FFMPEG_PREFIX:PATH=(.+)$').Matches[0].Groups[1].Value.Replace('/', '\')
$objdump = Join-Path $toolBin 'llvm-objdump.exe'
$dlls = @((Get-DllClosure $program @((Join-Path $ffmpeg 'bin'), $toolBin) $objdump).Values | ForEach-Object { Split-Path $_ -Leaf })
Check ($dlls -contains 'SDL3.dll' -and $dlls -contains 'libc++.dll' -and @($dlls | Where-Object { $_ -like 'av*.dll' }).Count -gt 0) 'the test launcher''s DLL closure holds SDL3, the C++ runtime and FFmpeg'
Check (@((Get-DllClosure $helper @((Join-Path $ffmpeg 'bin'), $toolBin) $objdump).Values).Count -eq 0) 'the update helper needs no DLL of the release'

# Appended to a copy of tools\_test_modes.ps1: the checkout under test is read, dependencies and build are not touched.
$boundaries = @'

$script:RepoRoot = $env:UI_PREPARE_ROOT
function Initialize-BuildDependencies { @{ Toolchain = @{ Bin = $env:UI_PREPARE_TOOLS }; FFmpegPrefix = $env:UI_PREPARE_FFMPEG } }
function Initialize-CMakeBuild { }
function Install-FFmpegRuntime { }
function Invoke-Ninja { @{ Exit = 0; TimedOut = $false; Text = 'build skipped by the preparation test' } }

# Stands where the launcher would be started: checks what it would get and downloads the package as it would.
function Test-UpdaterUiLaunch([string]$FilePath, $ArgumentList, [string]$WorkingDirectory) {
    $release = Get-Content -LiteralPath $env:CFB_UPDATE_TEST_RELEASE_JSON -Raw | ConvertFrom-Json
    $asset = $release.assets[0]
    $download = Join-Path $env:TEMP 'download.zip'
    $web = New-Object Net.WebClient
    $web.Proxy = $null
    $task = $web.DownloadFileTaskAsync([string]$asset.browser_download_url, $download)
    $deadline = [DateTime]::UtcNow.AddSeconds(60)
    while (-not $task.IsCompleted) {
        if ($listener.Pending()) { Invoke-UpdaterUiRequest $listener $context.Package $context.Requests 0 } else { Start-Sleep -Milliseconds 20 }
        if ([DateTime]::UtcNow -ge $deadline) { $web.CancelAsync(); throw 'the local download did not finish in 60 seconds' }
    }
    if ($task.IsFaulted) { throw $task.Exception }
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $archive = [IO.Compression.ZipFile]::OpenRead($download)
    try { $entries = @($archive.Entries | ForEach-Object { $_.FullName }) } finally { $archive.Dispose() }
    $install = $context.Install.Path
    $report = [ordered]@{
        program = $FilePath; arguments = "$ArgumentList"; install = $install; url = [string]$asset.browser_download_url; tag = $release.tag_name
        size = [long]$asset.size; downloaded = (Get-Item -LiteralPath $download).Length
        sha256 = (Get-FileHash -LiteralPath $download -Algorithm SHA256).Hash.ToLowerInvariant()
        expected = $env:CFB_UPDATE_TEST_ASSET_SHA256; version = $env:CFB_UPDATE_TEST_CURRENT_VERSION
        installed = @(Get-ChildItem -LiteralPath $install -Recurse -File | ForEach-Object { $_.FullName.Substring($install.Length + 1).Replace('\', '/') })
        entries = $entries
    }
    [IO.File]::WriteAllText($env:UI_PREPARE_REPORT, (ConvertTo-Json $report))
}
'@

$systemTemp = [IO.Path]::GetFullPath([IO.Path]::GetTempPath())
$dir = [IO.Path]::GetFullPath((Join-Path $systemTemp ('cfb-ui-prepare-tests-' + [guid]::NewGuid().ToString('N'))))
if (-not $dir.StartsWith($systemTemp, [StringComparison]::OrdinalIgnoreCase) -or $dir.TrimEnd('\') -eq $systemTemp.TrimEnd('\')) { throw "Unsafe test folder $dir" }
$savedTemp = $env:TEMP
$savedTmp = $env:TMP
try {
    $tools = Join-Path $dir 'tools'
    $childTemp = Join-Path $dir 'temp'
    New-Item -ItemType Directory -Path $tools, $childTemp | Out-Null
    Copy-Item -Path (Join-Path $Root 'tools\*.ps1') -Destination $tools
    $support = New-Item -ItemType Directory -Path (Join-Path $dir 'tests\support')
    Copy-Item -LiteralPath (Join-Path $Root 'tests\support\test_temp_dir.ps1') -Destination $support.FullName
    Add-Content -LiteralPath (Join-Path $tools '_test_modes.ps1') -Value $boundaries

    # The copy must hold no way to start a program before it is run.
    $uiScript = Join-Path $tools '_updater_ui.ps1'
    $text = [IO.File]::ReadAllText($uiScript).Replace('$null = Start-Process -FilePath', '$null = Test-UpdaterUiLaunch -FilePath')
    if ($text.Contains('Start-Process') -or -not $text.Contains('Test-UpdaterUiLaunch -FilePath')) { throw 'The launch step of tools\_updater_ui.ps1 was not replaced.' }
    [IO.File]::WriteAllText($uiScript, $text)

    $env:UI_PREPARE_ROOT = $Root
    $env:UI_PREPARE_TOOLS = $toolBin
    $env:UI_PREPARE_FFMPEG = $ffmpeg
    $env:UI_PREPARE_REPORT = Join-Path $dir 'report.json'
    $env:TEMP = $childTemp
    $env:TMP = $childTemp
    $entry = (Join-Path $tools 'test.ps1').Replace("'", "''")
    $ErrorActionPreference = 'Continue'
    # -Command, not -File: with -File the script scope is the global one and hides scope errors.
    $output = (& (Get-Process -Id $PID).Path -NoProfile -NonInteractive -ExecutionPolicy Bypass -Command "& '$entry' -UpdaterUI; exit `$LASTEXITCODE" 2>&1 | ForEach-Object { "$_" }) -join "`n"
    $code = $LASTEXITCODE
    $ErrorActionPreference = 'Stop'

    $prepared = Test-Path -LiteralPath $env:UI_PREPARE_REPORT -PathType Leaf
    Check $prepared 'the preparation reaches the launch step'
    if (-not $prepared) { Write-Host $output }
    else {
        $report = Get-Content -LiteralPath $env:UI_PREPARE_REPORT -Raw | ConvertFrom-Json
        $name = Get-ReleaseName '0.1.1'
        $required = @(Get-UpdaterRequiredFiles $Root | ForEach-Object { $_.Replace('\', '/') }) + $dlls
        Check ($report.install.StartsWith($childTemp, [StringComparison]::OrdinalIgnoreCase) -and $report.program -eq (Join-Path $report.install $script:ReleaseExe) -and
            $report.arguments -eq '--launcher') 'the launcher would start from the throwaway installation in the isolated temporary folder'
        Check (@($required | Where-Object { @($report.installed) -notcontains $_ }).Count -eq 0) 'the installation holds every required file and every DLL of the closure'
        Check (@($required | Where-Object { @($report.entries) -notcontains "$name/$_" }).Count -eq 0 -and @($report.entries) -contains "$name/UPDATED-TO-0.1.1.txt") 'the package holds every required file, every DLL and the update mark'
        Check ($report.tag -eq 'v0.1.1' -and $report.version -eq (Get-CfbVersion $Root) -and $report.url -match '^http://127\.0\.0\.1:\d+/' -and
            $report.url.EndsWith("/$name.zip")) 'the synthetic release offers 0.1.1 from this PC to the current version'
        Check ($report.size -gt 0 -and $report.downloaded -eq $report.size) 'the local server delivers the whole package'
        Check ($report.expected.Length -eq 64 -and $report.sha256 -eq $report.expected) 'the downloaded package matches the SHA-256 given to the launcher'
        Check ($code -eq 1 -and $output.Contains('UPDATER UI TEST: FAILED') -and $output.Contains('The test folder was kept for inspection')) 'with no launcher to apply it the run fails and keeps its folder'
        "  prepared $(@($report.installed).Count) files with $($dlls.Count) DLLs; package $($report.downloaded) bytes, SHA-256 $($report.sha256)"
    }
} finally {
    $env:TEMP = $savedTemp
    $env:TMP = $savedTmp
    Remove-Item Env:UI_PREPARE_ROOT, Env:UI_PREPARE_TOOLS, Env:UI_PREPARE_FFMPEG, Env:UI_PREPARE_REPORT -ErrorAction SilentlyContinue
    if ((Split-Path -Leaf $dir) -like 'cfb-ui-prepare-tests-*' -and $dir.StartsWith($systemTemp, [StringComparison]::OrdinalIgnoreCase) -and (Test-Path -LiteralPath $dir)) {
        if (@(Get-ChildItem -LiteralPath $dir -Recurse -Force | Where-Object { $_.Attributes -band [IO.FileAttributes]::ReparsePoint }).Count) { Write-Host "left $dir, it holds a link" }
        else { Remove-Item -LiteralPath $dir -Recurse -Force }
    }
}

"updater UI preparation tests: $checks checks, $failures failures"
if ($failures) { exit 1 }
