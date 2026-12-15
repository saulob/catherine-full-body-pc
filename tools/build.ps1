<#
.SYNOPSIS
  Builds catherine_full_body.exe incrementally (MSYS2 CLANG64, CMake + Ninja). -Run launches it.
.DESCRIPTION
  Reuses what is current and updates only what is stale: the MSYS2 packages (missing ones, NASM included, are installed),
  the video core dependencies (gpu\deps.txt), the LGPL FFmpeg (gpu\ffmpeg.txt: downloaded, verified, built once into
  cache\deps), the CMake configuration and, once the game is installed, the boot image of the active prepared build. The development
  configuration is RelWithDebInfo (-O2 -g -DNDEBUG) in build\cmake\clang64; -Release builds CMake's Release
  configuration in build\cmake\clang64-release. The game is installed from the
  launcher (Play page, Install game...), as in a release.
.PARAMETER Release
  Builds the Release configuration in build\cmake\clang64-release instead.
.PARAMETER Version
  The prepared build whose boot image to update (default: the active one, game\prepared\CUSA14836-1.00 by default).
.PARAMETER Run
  Launches the loader that was just built and stays attached until the game is closed. The launcher opens first
  when its rules say so (docs\FIRST_BOOT.md). Logs to build\logs\catherine_full_body_NNN.log.
.PARAMETER Clean
  Deletes the configuration's build folder first (the installed game, the boot image and the logs are kept).
.PARAMETER CheckImports
  Diagnostic: with -Run, lists the PS4 imports the runtime lacks instead of running the game.
.PARAMETER TimeoutSeconds
  Diagnostic for automated tests only: with -Run, kills the loader after this many seconds (and skips the launcher).
.PARAMETER LoaderArgs
  Extra arguments for catherine_full_body.exe (with -Run).
.PARAMETER Jobs
  Maximum concurrent build jobs (1-4; Ninja's default without it).
.PARAMETER Verbose
  Also prints every log line; by default the terminal shows the progress area and the result.
.NOTES
  The build's complete output is in build\logs\validation\run_NNN (build.log, summary.txt); latest\ holds the newest.
.EXAMPLE
  .\tools\build.ps1
  .\tools\build.ps1 -Run
  .\tools\build.ps1 -Release
#>
[CmdletBinding()]
param(
    [switch]$Release,
    [switch]$Run,
    [switch]$Clean,
    [switch]$CheckImports,
    [string]$Version = '',
    [int]$TimeoutSeconds = 0,
    [ValidateRange(0, 4)][int]$Jobs = 0,
    [Parameter(ValueFromRemainingArguments = $true)][string[]]$LoaderArgs = @()
)

. (Join-Path $PSScriptRoot '_common.ps1')
. (Join-Path $PSScriptRoot '_high_refresh.ps1')
. (Join-Path $PSScriptRoot '_validation.ps1')
$showVerbose = [bool]($PSBoundParameters.ContainsKey('Verbose') -and $PSBoundParameters['Verbose'])
$VerbosePreference = 'SilentlyContinue'
# Inside tools\test.ps1 -All the calling run owns the log and the progress display.
$ownRun = -not $env:CFB_VALIDATION_SESSION
$root = $script:RepoRoot
if ($Release) {
    $config = 'Release'
    $buildDir = Join-Path $root 'build\cmake\clang64-release'
} else {
    $config = 'RelWithDebInfo'
    $buildDir = Join-Path $root 'build\cmake\clang64'
}
if (-not $Version) {
    $views = @(Get-ChildItem -LiteralPath (Join-Path $root 'game\prepared') -Directory -ErrorAction SilentlyContinue |
        Where-Object { Test-Path -LiteralPath (Join-Path $_.FullName '.cfb_view.json') } |
        ForEach-Object {
            [pscustomobject]@{ Name = $_.Name; Time = (Get-Item -LiteralPath (Join-Path $_.FullName '.cfb_view.json')).LastWriteTime }
        } | Sort-Object -Property Time -Descending)
    $Version = if ($views.Count -gt 0) { $views[0].Name } else { 'CUSA14836-1.00' }
}
$loader = Join-Path $buildDir 'bin\catherine_full_body.exe'
$view = Join-Path $root "game\prepared\$Version"
$marker = Join-Path $view '.cfb_view.json'
$image = Join-Path $root "build\image\$Version"
$loadExecExit = 30 # catherine_full_body: sceSystemServiceLoadExec ended the process

$imageStamp = Join-Path $image '.cfb_image_inputs'

# What the boot image is made from: the installation and the builder's sources (by content).
function Get-ImageInputs {
    $lines = @("installed $((Get-Item -LiteralPath $marker).LastWriteTimeUtc.Ticks)")
    foreach ($source in 'launcher\boot_image.cpp', 'launcher\boot_image.h', 'launcher\game_files.cpp',
        'launcher\game_files.h', 'launcher\game_profile.h') {
        $lines += "$((Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $root $source)).Hash) $source"
    }
    return ($lines -join "`n")
}

# Why the boot image must be rebuilt, or $null when it is current.
function Get-ImageProblem {
    foreach ($name in 'boot.bin', 'image.json') {
        if (-not (Test-Path -LiteralPath (Join-Path $image $name))) { return "no $name yet" }
    }
    if (-not (Test-Path -LiteralPath $imageStamp)) { return 'built without a record of its inputs' }
    if ((Get-Content -LiteralPath $imageStamp -Raw) -cne (Get-ImageInputs)) { return 'the game was installed again or the builder changed' }
    return $null
}

function Invoke-BuildStage([string]$Name, [scriptblock]$Block) {
    if (-not $ownRun) { & $Block; return }
    if (-not (Invoke-ValidationBlock $Name 'Build' $Block)) { exit (Complete-Validation) }
}

$prepare = {
    $script:ffmpegPrefix = (Initialize-BuildDependencies).FFmpegPrefix
    if ($Clean -and (Test-Path -LiteralPath $buildDir)) {
        Write-Step "Cleaning $buildDir"
        Remove-Item -LiteralPath $buildDir -Recurse -Force
    }
    Write-Step "Configuration $config"
    $null = Initialize-CMakeBuild $config $buildDir $script:ffmpegPrefix
}
$finish = {
    if (-not (Test-Path -LiteralPath $loader)) { Stop-Tool "Missing $loader" }
    Install-FFmpegRuntime $script:ffmpegPrefix (Split-Path $loader -Parent)
    $imageProblem = if (Test-Path -LiteralPath $marker) { Get-ImageProblem } else { $null }
    if (-not (Test-Path -LiteralPath $marker)) {
        Write-Warn 'The game is not installed yet: start the game and use Install game... on the launcher''s Play page.'
    }
    elseif ($imageProblem) {
        Write-Step "Updating the boot image ($Version): $imageProblem"
        if (Test-Path -LiteralPath $imageStamp) { Remove-Item -LiteralPath $imageStamp }
        # Piping output makes PowerShell wait for the Windows-subsystem boot-image builder.
        & $loader --prepare-image $view $image | ForEach-Object { "$_" }
        if ($LASTEXITCODE -ne 0) { Stop-Tool 'Boot image build failed' }
        [System.IO.File]::WriteAllText($imageStamp, (Get-ImageInputs), [System.Text.Encoding]::ASCII)
    }
    else {
        Write-Step "Boot image ($Version): current"
    }
}

# Ninja re-runs CMake first when a CMake input changed (CMakeLists, gpu\deps.txt, a fetched commit, a patch).
$ninjaArguments = @('-C', $buildDir) + @(if ($Jobs) { '-j', "$Jobs" }) + 'catherine_full_body'
try {
    if ($ownRun) {
        Start-Validation "Build ($config)" @('Build') 3 $showVerbose
        function Stop-Tool([string]$Text) { throw [System.InvalidOperationException]::new($Text) }
    }
    Invoke-BuildStage 'dependencies' $prepare
    if ($ownRun) {
        $built = Invoke-ValidationStep 'build-game' 'Build' 'ninja' $ninjaArguments $script:ValidationBuildSeconds @{ SharedTemporary = $true }
        if ($built.Status -ne 'passed') { exit (Complete-Validation) }
    } else {
        & ninja @ninjaArguments
        if ($LASTEXITCODE -ne 0) { Stop-Tool 'Build failed' }
    }
    Invoke-BuildStage 'boot-image' $finish
    if ($ownRun) { $null = Complete-Validation }
} finally {
    if ($script:Validation -and -not $script:Validation.Closed) { $null = Complete-Validation -Interrupted }
}
Write-Host ''
Write-Host "Built $loader" -ForegroundColor Green
if (-not $Run) { exit 0 }

$running = @(Get-Process catherine_full_body -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq $loader })
if ($running.Count -gt 0) {
    Write-Warn "catherine_full_body.exe is already running (PID $($running.Id -join ', ')); not launching another copy."
    return
}
# The loader finds the game, the boot image, user\ and build\logs by itself in this tree.
$arguments = @()
if ($CheckImports) { $arguments += '--check-imports' }
if ($TimeoutSeconds -gt 0) { $arguments += '--cfb-skip-launcher' }
$arguments += $LoaderArgs
Push-Location (Split-Path $loader -Parent)
try {
    if ($TimeoutSeconds -gt 0) {
        $process = Start-Process -FilePath $loader -ArgumentList $arguments -NoNewWindow -PassThru
        $null = $process.Handle # keeps the exit code readable after the process ends
        if (-not $process.WaitForExit($TimeoutSeconds * 1000)) {
            Write-Warn "Stopping catherine_full_body.exe after $TimeoutSeconds seconds"
            $process.Kill()
            $process.WaitForExit()
        }
        $code = $process.ExitCode
    }
    else {
        & $loader @arguments
        $code = $LASTEXITCODE
    }
}
finally {
    Pop-Location
}
Write-Host "catherine_full_body.exe exit code $code"
if ($code -eq $loadExecExit) { Write-Host 'The game requested sceSystemServiceLoadExec (see the LoadExec lines above).' }
exit $code
