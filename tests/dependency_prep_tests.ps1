<#
.SYNOPSIS
  Shows that tools\build.ps1, tools\test.ps1 and tools\package.ps1 prepare their own dependencies through the one shared
  code in tools\_common.ps1: MSYS2 packages (NASM included), the LGPL FFmpeg of gpu\ffmpeg.txt and the CMake
  configuration, each skipped when current. Uses a fake MSYS2 root, fake FFmpeg prefixes and recording stand-ins for
  pacman, the FFmpeg build and CMake in an isolated temporary folder. Nothing is installed, downloaded or compiled.
#>
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$script:Failures = 0
$script:Checks = 0
function Check([bool]$condition, [string]$what) {
    $script:Checks++
    if (-not $condition) { $script:Failures++; Write-Host "FAIL $what" -ForegroundColor Red }
}

$repo = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
. (Join-Path $repo 'tests\support\test_temp_dir.ps1')
. (Join-Path $repo 'tools\_common.ps1')
function Stop-Tool([string]$Text) { throw "STOP: $Text" }

function Quiet([scriptblock]$Block) { & $Block 6>$null }
function Stops([scriptblock]$Block, [string]$Pattern, [string]$What) {
    $message = $null
    try { Quiet $Block | Out-Null } catch { $message = $_.Exception.Message }
    Check ($null -ne $message -and $message -match $Pattern) "$What (stopped with: $message)"
}

$fixture = New-TestTempDirectory 'cfb-dependency-prep-tests' $repo
try {
    $root = $fixture.Path
    $pin = Read-FFmpegPin

    # MSYS2 packages and NASM.
    function New-FakeMsys2([string]$Name, [string[]]$Without = @()) {
        $msys = Join-Path $root $Name
        foreach ($directory in 'usr\bin', 'clang64\bin', 'var\lib\pacman') { $null = New-Item -ItemType Directory -Force -Path (Join-Path $msys $directory) }
        Set-Content -LiteralPath (Join-Path $msys 'usr\bin\pacman.exe') -Value 'not run' -Encoding ASCII
        foreach ($item in $script:Msys2Requirements) {
            if ($item.File -and $Without -notcontains $item.Package) { Set-Content -LiteralPath (Join-Path $msys $item.File) -Value 'x' -Encoding ASCII }
        }
        return $msys
    }
    $nasmPackage = 'mingw-w64-clang-x86_64-nasm'
    $allPackages = @($script:Msys2Requirements | ForEach-Object { $_.Package })
    Check ($allPackages -contains $nasmPackage -and $allPackages -contains 'make') 'NASM and make are required packages'
    Check (@($allPackages | Where-Object { $_ -match 'ffmpeg' }).Count -eq 0) 'MSYS2''s FFmpeg is not a required package'

    function Invoke-Sync([string]$Msys, [string[]]$Installed, [int]$InstallCode = 0, [bool]$Running = $false, [bool]$QueryFails = $false) {
        $script:installCalls = @()
        $script:lockDuringInstall = $null
        $script:fake = @{ Msys = $Msys; Installed = $Installed; InstallCode = $InstallCode; Running = $Running; QueryFails = $QueryFails }
        $query = { param($exe) if ($script:fake.QueryFails) { throw 'database unreadable' }; $script:fake.Installed }
        $install = {
            param($exe, $packages)
            $script:installCalls += , @($packages)
            $script:lockDuringInstall = Test-Path -LiteralPath (Join-Path $script:fake.Msys 'var\lib\pacman\db.lck')
            if ($script:fake.InstallCode -eq 0) {
                $script:fake.Installed = @($script:fake.Installed) + $packages
                foreach ($item in $script:Msys2Requirements) {
                    if ($item.File -and $packages -contains $item.Package) { Set-Content -LiteralPath (Join-Path $script:fake.Msys $item.File) -Value 'x' -Encoding ASCII }
                }
            }
            $script:fake.InstallCode
        }
        Quiet { Sync-Msys2Packages $Msys $query $install { $script:fake.Running } }
    }

    $complete = New-FakeMsys2 'msys-complete'
    Invoke-Sync $complete $allPackages
    Check ($script:installCalls.Count -eq 0) 'installed NASM and packages: pacman installs nothing'

    $noNasm = New-FakeMsys2 'msys-no-nasm' @($nasmPackage)
    Invoke-Sync $noNasm ($allPackages | Where-Object { $_ -ne $nasmPackage })
    Check ($script:installCalls.Count -eq 1 -and @($script:installCalls[0]).Count -eq 1 -and $script:installCalls[0][0] -eq $nasmPackage) 'missing NASM: only NASM is installed'
    Check (Test-Path -LiteralPath (Join-Path $noNasm 'clang64\bin\nasm.exe')) 'missing NASM: nasm.exe is there afterwards'
    Invoke-Sync $noNasm $allPackages
    Check ($script:installCalls.Count -eq 0) 'NASM installed on the first run: the second run installs nothing'

    $noLibrary = New-FakeMsys2 'msys-no-library'
    Invoke-Sync $noLibrary ($allPackages | Where-Object { $_ -ne 'mingw-w64-clang-x86_64-fmt' })
    Check ($script:installCalls.Count -eq 1 -and $script:installCalls[0][0] -eq 'mingw-w64-clang-x86_64-fmt') 'a library without a tool file is detected through pacman'

    $damaged = New-FakeMsys2 'msys-damaged' @('mingw-w64-clang-x86_64-ninja')
    Invoke-Sync $damaged $allPackages
    Check ($script:installCalls.Count -eq 1 -and $script:installCalls[0][0] -eq 'mingw-w64-clang-x86_64-ninja') 'an installed package that lost its tool is installed again'

    # Failures propagate.
    $failing = New-FakeMsys2 'msys-install-fails' @($nasmPackage)
    Stops { Invoke-Sync $failing ($allPackages | Where-Object { $_ -ne $nasmPackage }) 1 } 'pacman could not install.*exit code 1' 'a failed pacman installation stops the build'
    Check (-not (Test-Path -LiteralPath (Join-Path $failing 'clang64\bin\nasm.exe'))) 'a failed installation leaves NASM missing'
    Invoke-Sync $failing ($allPackages | Where-Object { $_ -ne $nasmPackage })
    Check ($script:installCalls.Count -eq 1 -and (Test-Path -LiteralPath (Join-Path $failing 'clang64\bin\nasm.exe'))) 'the build after a failed installation installs again'

    $silent = New-FakeMsys2 'msys-silent-failure' @($nasmPackage)
    Stops {
        Sync-Msys2Packages $silent { param($exe) $allPackages | Where-Object { $_ -ne $nasmPackage } } { param($exe, $packages) 0 } { $false }
    } 'still missing.*nasm' 'a pacman that reports success without installing is not believed'
    Stops { Invoke-Sync $complete $allPackages 0 $false $true } 'could not be listed.*database unreadable' 'an unreadable pacman database stops the build'
    Stops { Quiet { Sync-Msys2Packages '' } } 'MSYS2 not found' 'no MSYS2 stops with how to install it'

    # Interrupted: a lock left by a killed pacman is cleared; one held by a running pacman is not.
    $stale = New-FakeMsys2 'msys-stale-lock' @($nasmPackage)
    Set-Content -LiteralPath (Join-Path $stale 'var\lib\pacman\db.lck') -Value '' -Encoding ASCII
    Invoke-Sync $stale ($allPackages | Where-Object { $_ -ne $nasmPackage })
    Check ($script:lockDuringInstall -eq $false -and $script:installCalls.Count -eq 1) 'a stale pacman lock is removed before installing'
    $held = New-FakeMsys2 'msys-held-lock' @($nasmPackage)
    Set-Content -LiteralPath (Join-Path $held 'var\lib\pacman\db.lck') -Value '' -Encoding ASCII
    Invoke-Sync $held ($allPackages | Where-Object { $_ -ne $nasmPackage }) 0 $true
    Check ($script:lockDuringInstall -eq $true) 'the lock of a running pacman is left alone'

    # FFmpeg.
    function New-FakePrefix([string]$Name, [string]$Version = $pin.version, [string]$Stamp = (Get-FFmpegBuildStamp), [string]$Extra = '') {
        $prefix = Join-Path $root $Name
        $licenses = Join-Path $prefix 'share\licenses\ffmpeg'
        foreach ($directory in 'bin', 'lib', 'share\licenses\ffmpeg') { $null = New-Item -ItemType Directory -Force -Path (Join-Path $prefix $directory) }
        $lines = @()
        foreach ($relative in 'bin/avcodec-62.dll', 'bin/avutil-60.dll', 'bin/swscale-9.dll', 'lib/libavcodec.dll.a', 'lib/libavutil.dll.a', 'lib/libswscale.dll.a') {
            $file = Join-Path $prefix $relative
            [IO.File]::WriteAllText($file, "fake $relative`nLGPL version 2.1 or later`n$Extra`n", [Text.Encoding]::ASCII)
            $lines += "$((Get-FileHash -Algorithm SHA256 -LiteralPath $file).Hash.ToLowerInvariant())  $relative"
        }
        [IO.File]::WriteAllText((Join-Path $licenses 'cfb-libs.sha256'), (($lines -join "`n") + "`n"), [Text.Encoding]::ASCII)
        [IO.File]::WriteAllText((Join-Path $licenses 'cfb-build.stamp'), $Stamp, [Text.Encoding]::ASCII)
        [IO.File]::WriteAllText((Join-Path $licenses 'BUILD.txt'), "FFmpeg $Version, $($pin.url) (SHA-256 $($pin.sha256))`n./configure`n", [Text.Encoding]::ASCII)
        return $prefix
    }
    function Invoke-FFmpegSync([string]$Prefix, [int]$BuildCode = 0, [scriptblock]$Produce = $null) {
        $script:buildCalls = @()
        $script:fake = @{ BuildCode = $BuildCode; Produce = $Produce }
        $build = {
            param($builtPrefix, $work)
            $script:buildCalls += , @($builtPrefix, $work)
            if ($script:fake.Produce) { & $script:fake.Produce $builtPrefix }
            $script:fake.BuildCode
        }
        Quiet { Sync-FFmpeg $Prefix $build }
    }

    $good = New-FakePrefix 'ffmpeg-good'
    Check ($null -eq (Get-FFmpegProblem $good)) 'a finished LGPL prefix of the current pin has no problem'
    Check ((Invoke-FFmpegSync $good) -eq $good -and $script:buildCalls.Count -eq 0) 'valid cached FFmpeg: it is reused and not rebuilt'

    $missing = Join-Path $root 'ffmpeg-missing\clang64'
    Check ((Get-FFmpegProblem $missing) -match 'not built yet') 'missing FFmpeg is reported as not built'
    Invoke-FFmpegSync $missing 0 { param($built) $null = New-FakePrefix 'ffmpeg-missing\clang64' } | Out-Null
    Check ($script:buildCalls.Count -eq 1 -and $script:buildCalls[0][0] -eq $missing -and $script:buildCalls[0][1] -eq (Join-Path (Split-Path $missing -Parent) 'work')) 'missing FFmpeg: built once into its prefix, with its tarball folder beside it'
    Invoke-FFmpegSync $missing | Out-Null
    Check ($script:buildCalls.Count -eq 0) 'FFmpeg built by the first run is reused by the second'

    $wrongVersion = New-FakePrefix 'ffmpeg-wrong-version' '7.1'
    Check ((Get-FFmpegProblem $wrongVersion) -match 'not FFmpeg') 'an FFmpeg of another version is rejected'
    Invoke-FFmpegSync $wrongVersion 0 { param($built) $null = New-FakePrefix 'ffmpeg-wrong-version' } | Out-Null
    Check ($script:buildCalls.Count -eq 1) 'an FFmpeg of another version is rebuilt'
    $wrongStamp = New-FakePrefix 'ffmpeg-wrong-stamp' $pin.version '0-0'
    Check ((Get-FFmpegProblem $wrongStamp) -match 'another gpu') 'a build from another pin or script is stale'

    $gpl = New-FakePrefix 'ffmpeg-gpl' $pin.version (Get-FFmpegBuildStamp) '--enable-gpl --enable-version3'
    Check ((Get-FFmpegProblem $gpl) -match 'not an LGPL') 'a GPL FFmpeg in the prefix is rejected'
    $gplTarget = Join-Path $root 'gpl-target'
    $null = New-Item -ItemType Directory -Path $gplTarget
    Stops { Install-FFmpegRuntime $gpl $gplTarget } 'not the LGPL FFmpeg' 'a GPL FFmpeg is never copied beside the program'
    Check (@(Get-ChildItem -LiteralPath $gplTarget).Count -eq 0) 'nothing of the GPL FFmpeg reached the program folder'
    Stops { Invoke-FFmpegSync (Join-Path $root 'ffmpeg-gpl-built') 0 { param($built) $null = New-FakePrefix 'ffmpeg-gpl-built' $pin.version (Get-FFmpegBuildStamp) '--enable-gpl' } } 'not usable after the build.*not an LGPL' 'a build that produced GPL libraries is refused'
    Install-FFmpegRuntime $good $gplTarget 6>$null
    Check (@(Get-ChildItem -LiteralPath $gplTarget -Filter '*.dll').Count -eq 3) 'the LGPL libraries are copied beside the program'
    $before = (Get-FileHash -LiteralPath (Join-Path $gplTarget 'avcodec-62.dll')).Hash
    Install-FFmpegRuntime $good $gplTarget 6>$null
    Check ((Get-FileHash -LiteralPath (Join-Path $gplTarget 'avcodec-62.dll')).Hash -eq $before) 'installing the runtime again changes nothing'

    $changed = New-FakePrefix 'ffmpeg-changed'
    Add-Content -LiteralPath (Join-Path $changed 'bin\swscale-9.dll') -Value 'tampered'
    Check ((Get-FFmpegProblem $changed) -match 'changed since it was built') 'a modified library is detected'
    $lost = New-FakePrefix 'ffmpeg-lost'
    Remove-Item -LiteralPath (Join-Path $lost 'lib\libavutil.dll.a')
    Check ((Get-FFmpegProblem $lost) -match 'is missing') 'a missing import library is detected'

    # Interrupted preparation.
    $partial = Join-Path $root 'ffmpeg-partial'
    $null = New-Item -ItemType Directory -Force -Path (Join-Path $partial 'bin')
    Set-Content -LiteralPath (Join-Path $partial 'bin\avcodec-62.dll') -Value 'half copied' -Encoding ASCII
    Check ((Get-FFmpegProblem $partial) -match 'not built yet') 'a prefix without its stamp is incomplete'
    Invoke-FFmpegSync $partial 0 { param($built) $null = New-FakePrefix 'ffmpeg-partial' } | Out-Null
    Check ($script:buildCalls.Count -eq 1) 'an incomplete prefix is built again'
    Stops { Invoke-FFmpegSync (Join-Path $root 'ffmpeg-interrupted') 1 } 'could not be built.*exit code 1' 'a failed or interrupted FFmpeg build stops the build'
    Stops { Invoke-FFmpegSync (Join-Path $root 'ffmpeg-nothing') 0 } 'not usable after the build' 'a build that left nothing is not believed'

    # The shell script judges the same prefixes the same way (only reads: no compile).
    $msysRoot = Get-Msys2Root
    $bash = if ($msysRoot) { Join-Path $msysRoot 'usr\bin\bash.exe' } else { $null }
    if (-not $bash -or -not (Test-Path -LiteralPath $bash)) {
        Write-Host 'SKIP the build-ffmpeg.sh --check cases: MSYS2 bash not found'
    } else {
        function Test-ShellCheck([string]$Prefix) {
            $saved = @{ MSYSTEM = $env:MSYSTEM; CHERE_INVOKING = $env:CHERE_INVOKING }
            $env:MSYSTEM = 'CLANG64'
            $env:CHERE_INVOKING = '1'
            Push-Location $repo
            try {
                $ErrorActionPreference = 'Continue'
                $null = & $bash -lc "bash tools/build-ffmpeg.sh --check '$($Prefix.Replace('\', '/'))'" 2>&1
                return $LASTEXITCODE -eq 0
            } finally {
                Pop-Location
                foreach ($name in $saved.Keys) { if ($null -eq $saved[$name]) { Remove-Item "env:$name" -ErrorAction SilentlyContinue } else { Set-Item "env:$name" $saved[$name] } }
            }
        }
        Check (Test-ShellCheck $good) 'build-ffmpeg.sh and the PowerShell check agree: a finished prefix is current'
        Check (-not (Test-ShellCheck $wrongStamp)) 'build-ffmpeg.sh and the PowerShell check agree: another script or pin is stale'
        Check (-not (Test-ShellCheck $changed)) 'build-ffmpeg.sh and the PowerShell check agree: a modified library is stale'
        $halfBuilt = Join-Path $root 'ffmpeg-half-built'
        $null = New-Item -ItemType Directory -Force -Path (Join-Path $halfBuilt 'bin')
        Check (-not (Test-ShellCheck $halfBuilt)) 'build-ffmpeg.sh and the PowerShell check agree: an incomplete prefix is stale'
    }

    # CMake configuration and incremental builds.
    function New-FakeBuildDir([string]$Name, [string]$Config, [string]$Prefix) {
        $dir = Join-Path $root $Name
        $null = New-Item -ItemType Directory -Force -Path $dir
        Set-Content -LiteralPath (Join-Path $dir 'build.ninja') -Value 'rule' -Encoding ASCII
        Set-Content -LiteralPath (Join-Path $dir 'CMakeCache.txt') -Encoding ASCII -Value @("CMAKE_BUILD_TYPE:STRING=$Config", "CFB_FFMPEG_PREFIX:PATH=$($Prefix.Replace('\', '/'))")
        return $dir
    }
    function Invoke-CMakeSync([string]$Dir, [string]$Config, [string]$Prefix, [int]$Code = 0) {
        $script:configureCalls = @()
        $script:fake = @{ Code = $Code }
        $configure = { param($cmakeArguments) $script:configureCalls += , @($cmakeArguments); $script:fake.Code }
        Quiet { Initialize-CMakeBuild $Config $Dir $Prefix $configure }
    }
    $configured = New-FakeBuildDir 'cmake-current' 'RelWithDebInfo' $good
    Check ((Invoke-CMakeSync $configured 'RelWithDebInfo' $good) -eq $false -and $script:configureCalls.Count -eq 0) 'incremental build: a current configuration is not configured again'
    $otherPrefix = New-FakeBuildDir 'cmake-other-ffmpeg' 'RelWithDebInfo' (Join-Path $root 'ffmpeg-old')
    Check ((Invoke-CMakeSync $otherPrefix 'RelWithDebInfo' $good) -eq $true -and $script:configureCalls.Count -eq 1 -and
        $script:configureCalls[0] -contains '--fresh' -and $script:configureCalls[0] -contains "-DCFB_FFMPEG_PREFIX=$($good.Replace('\', '/'))") 'a changed FFmpeg prefix reconfigures from scratch with the new one'
    $otherConfig = New-FakeBuildDir 'cmake-other-config' 'Release' $good
    Invoke-CMakeSync $otherConfig 'RelWithDebInfo' $good | Out-Null
    Check ($script:configureCalls.Count -eq 1 -and $script:configureCalls[0] -contains '-DCMAKE_BUILD_TYPE=RelWithDebInfo') 'another configuration is configured'
    Invoke-CMakeSync (Join-Path $root 'cmake-new') 'Release' $good | Out-Null
    Check ($script:configureCalls.Count -eq 1 -and $script:configureCalls[0] -notcontains '--fresh' -and $script:configureCalls[0] -contains '-DCMAKE_C_COMPILER=clang') 'a new build folder is configured without --fresh'
    Stops { Invoke-CMakeSync (Join-Path $root 'cmake-fails') 'Release' $good 1 } 'CMake configuration failed' 'a failed configuration stops the build'

    # One shared preparation for the build, the tests and the package.
    $text = @{}
    foreach ($tool in 'build', 'test', 'package', 'package-release', 'setup') { $text[$tool] = Get-Content -Raw -LiteralPath (Join-Path $repo "tools\$tool.ps1") }
    $common = Get-Content -Raw -LiteralPath (Join-Path $repo 'tools\_common.ps1')
    $initialize = [regex]::Match($common, '(?s)function Initialize-BuildDependencies \{.*?\n\}').Value
    Check ($initialize -match '(?s)Sync-Msys2Packages.*Resolve-Toolchain.*Sync-GpuDependencies.*Sync-FFmpeg') 'the shared preparation installs packages, then fetches the sources, then builds FFmpeg'
    foreach ($tool in 'build', 'test', 'package') {
        Check ($text[$tool].Contains('Initialize-BuildDependencies')) "tools\$tool.ps1 prepares its dependencies itself"
        Check ($text[$tool] -notmatch "Resolve-Toolchain 'auto'" -and $text[$tool] -notmatch 'Run tools.build\.ps1 first') "tools\$tool.ps1 does not ask for another command first"
    }
    foreach ($tool in 'build', 'test') { Check ($text[$tool].Contains('Initialize-CMakeBuild')) "tools\$tool.ps1 configures CMake when it must" }
    Check ($text['build'].Contains('Install-FFmpegRuntime') -and $text['test'].Contains('Install-FFmpegRuntime')) 'the build and the tests put the LGPL FFmpeg beside the program'
    Check ($text['package-release'].Contains('package.ps1') -and $text['package'].Contains("build.ps1") -and $text['package'].Contains('$dependencies.FFmpegPrefix')) 'the release command prepares through package.ps1 and the same FFmpeg prefix'
    Check ($common -notmatch 'x86_64-\{[^}]*\bffmpeg\b' -and $common -notmatch ' -Sy') 'nothing takes MSYS2''s FFmpeg or refreshes the pacman database behind the user'
    foreach ($document in 'README.md', 'docs\FIRST_BOOT.md', 'docs\RELEASE_SECURITY.md') {
        $body = Get-Content -Raw -LiteralPath (Join-Path $repo $document)
        Check ($body -notmatch 'pacman -S') "$document asks for no manual pacman command"
    }
    foreach ($tool in 'build', 'test', 'package', 'setup') { Check ($text[$tool] -notmatch 'pacman -S ') "tools\$tool.ps1 prints no manual pacman command" }
}
finally {
    Remove-TestTempDirectory $fixture
}
Check (-not (Test-Path -LiteralPath $fixture.Path)) 'the temporary folder is removed'

Write-Host "$script:Checks dependency preparation checks, $script:Failures failures"
if ($script:Failures) { exit 1 }
