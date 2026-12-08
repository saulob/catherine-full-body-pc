<#
.SYNOPSIS
  Shows that the game links and ships only the LGPL FFmpeg of gpu\ffmpeg.txt: the pin (source, hash, an LGPL
  configuration with the two decoders libSceVideodec2 uses), the scripts that build, install and package it, and the
  exact FFmpeg lines of gpu\CMakeLists.txt in a throwaway CMake project against fake prefixes: no prefix, a complete one,
  one whose pkg-config files point elsewhere, and an incomplete one that would fall back to MSYS2's FFmpeg. Nothing is
  compiled; the fake prefixes live in an isolated temporary folder.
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
$read = { param($path) Get-Content -Raw -LiteralPath (Join-Path $repo $path) }

$pin = @{}
foreach ($line in (& $read 'gpu\ffmpeg.txt') -split "`r?`n") {
    if ($line -match '^\s*(#|$)') { continue }
    $key, $value = $line -split '\s+', 2
    $pin[$key] = $value
}
Check ($pin['version'] -match '^[0-9]+\.[0-9]+(\.[0-9]+)?$') 'the pin names a version'
Check ($pin['url'] -eq "https://ffmpeg.org/releases/ffmpeg-$($pin['version']).tar.xz") 'the source is the official release tarball'
Check ($pin['sha256'] -match '^[0-9a-f]{64}$') 'the source is pinned by SHA-256'
$options = @(($pin['configure'] + ' ' + $pin['windows']) -split '\s+' | Where-Object { $_ })
foreach ($required in '--disable-everything', '--disable-autodetect', '--disable-programs', '--disable-network', '--disable-avdevice',
    '--disable-avfilter', '--disable-avformat', '--disable-swresample', '--enable-shared', '--disable-static', '--enable-decoder=h264,hevc') {
    Check ($options -contains $required) "the configuration has $required"
}
foreach ($option in $options) {
    Check ($option -notmatch '^--enable-(gpl|nonfree|version3|libx26[45]|libfdk|openssl|gnutls|mediafoundation)') "the configuration has no $option"
    if ($option -match '^--enable-(decoder|encoder|parser|demuxer|muxer|protocol|bsf|hwaccel)=') {
        Check ($option -eq '--enable-decoder=h264,hevc') "only the H.264 and HEVC decoders are enabled ($option)"
    }
}

# What the video decoder actually calls: avcodec, avutil and swscale, never avformat or swresample.
$decoder = Join-Path $repo 'gpu\shadps4\core\libraries\videodec'
$sources = (Get-ChildItem -LiteralPath $decoder -File | ForEach-Object { Get-Content -Raw -LiteralPath $_.FullName }) -join "`n"
Check ($sources.Contains('AV_CODEC_ID_H264') -and $sources.Contains('sws_scale')) 'libSceVideodec2 decodes H.264 and converts with swscale'
Check ($sources -notmatch 'libavformat|libswresample|avformat_|swr_') 'libSceVideodec2 uses no demuxer or resampler'
$gpu = & $read 'gpu\CMakeLists.txt'
Check ($gpu.Contains('pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET libavcodec libavutil libswscale)')) 'CMake asks for avcodec, avutil and swscale only'

$script = & $read 'tools\build-ffmpeg.sh'
Check ($script.Contains("grep -qx 'License: LGPL version 2.1 or later' configure.log")) 'the build stops unless FFmpeg configures as LGPL'
Check ($script.Contains('sha256sum -c') -and $script.Contains('gpu/ffmpeg.txt')) 'the build verifies the tarball against the pin'
Check ($script.Contains('^(avcodec|avutil|swscale)-[0-9]+\.dll$')) 'the build refuses any other FFmpeg library'
$build = & $read 'tools\build.ps1'
$commonScript = & $read 'tools\_common.ps1'
Check ($build.Contains('Initialize-BuildDependencies') -and $build.Contains('Initialize-CMakeBuild') -and $build.Contains('Install-FFmpegRuntime') -and
    $commonScript.Contains('Sync-FFmpeg') -and $commonScript.Contains('"-DCFB_FFMPEG_PREFIX=$ffmpeg"')) 'tools\build.ps1 builds, selects and installs the LGPL FFmpeg'
$package = & $read 'tools\package.ps1'
Check ($package.Contains('Test-LgplFFmpegDll') -and $package.Contains('CFB_FFMPEG_PREFIX:PATH=') -and $package.Contains("licenses 'ffmpeg'")) 'tools\package.ps1 ships only the LGPL build with its licences'
$common = & $read 'tools\_common.ps1'
Check (-not $common.Contains("'ffmpeg.exe'") -and $common -notmatch 'x86_64-\{[^}]*\bffmpeg\b') 'setup no longer requires MSYS2''s FFmpeg'

$block = [regex]::Match($gpu, '(?s)set\(CFB_FFMPEG_PREFIX .*?pkg_check_modules\(FFMPEG.*?\nendif\(\)').Value
Check ($block -ne '') 'gpu\CMakeLists.txt holds the FFmpeg selection'
$tc = $null
foreach ($candidate in @($env:MSYS2_ROOT, 'C:\msys64', 'D:\msys64') | Where-Object { $_ }) {
    if (Test-Path -LiteralPath (Join-Path $candidate 'clang64\bin\pkgconf.exe')) { $tc = Join-Path $candidate 'clang64\bin'; break }
}
if (-not $tc) {
    Write-Host 'SKIP the CMake selection cases: MSYS2 CLANG64 pkgconf not found'
} else {
    $fixture = New-TestTempDirectory 'cfb-ffmpeg-config-tests' $repo
    $savedPath = $env:PATH
    try {
        $env:PATH = "$tc;$env:PATH"
        $root = $fixture.Path
        $source = Join-Path $root 'source'
        $null = New-Item -ItemType Directory -Path $source
        Set-Content -LiteralPath (Join-Path $source 'CMakeLists.txt') -Encoding ASCII -Value @(
            'cmake_minimum_required(VERSION 3.20)', 'project(ffmpeg_selection NONE)',
            'set(CMAKE_FIND_LIBRARY_PREFIXES "lib;")', 'set(CMAKE_FIND_LIBRARY_SUFFIXES ".dll.a;.a")',
            'find_package(PkgConfig REQUIRED)', $block,
            'message(STATUS "includes=[${FFMPEG_INCLUDE_DIRS}] libraries=[${FFMPEG_LINK_LIBRARIES}]")')
        function New-FakePrefix([string]$Name, [string[]]$Libraries, [string]$IncludeDir = '') {
            $prefix = Join-Path $root $Name
            foreach ($library in $Libraries) {
                $null = New-Item -ItemType Directory -Force -Path (Join-Path $prefix "include\lib$library"), (Join-Path $prefix 'lib\pkgconfig')
                Set-Content -LiteralPath (Join-Path $prefix "lib\lib$library.dll.a") -Value 'placeholder'
                $mixed = $prefix.Replace('\', '/')
                $include = if ($IncludeDir) { $IncludeDir.Replace('\', '/') } else { "$mixed/include" }
                Set-Content -LiteralPath (Join-Path $prefix "lib\pkgconfig\lib$library.pc") -Encoding ASCII -Value @(
                    "prefix=$mixed", "libdir=$mixed/lib", "includedir=$include", '', "Name: lib$library", 'Description: fake',
                    'Version: 62.0.0', "Libs: -L`${libdir} -l$library", "Cflags: -I`${includedir}")
            }
            return $prefix.Replace('\', '/')
        }
        function Invoke-Configure([string]$Name, [string]$Prefix) {
            # Windows PowerShell 5.1 ends the script when a native program writes to a redirected stderr under 'Stop'.
            $ErrorActionPreference = 'Continue'
            $out = & cmake -S $source -B (Join-Path $root "build-$Name") -G Ninja "-DCFB_FFMPEG_PREFIX=$Prefix" 2>&1 |
                ForEach-Object { "$_" } | Out-String
            return @{ Code = $LASTEXITCODE; Out = $out }
        }

        $none = Invoke-Configure 'none' ''
        Check ($none.Code -ne 0 -and $none.Out -match 'CFB_FFMPEG_PREFIX is not set') "a configuration without the LGPL prefix stops: $($none.Out)"
        $good = New-FakePrefix 'lgpl' @('avcodec', 'avutil', 'swscale')
        $ok = Invoke-Configure 'lgpl' $good
        Check ($ok.Code -eq 0 -and $ok.Out -match [regex]::Escape("includes=[$good/include")) "the LGPL prefix's headers are used: $($ok.Out)"
        Check ($ok.Out -match [regex]::Escape("libraries=[$good/lib/libavcodec.dll.a")) 'and its import libraries'
        $other = Join-Path $root 'elsewhere\include'
        $null = New-Item -ItemType Directory -Force -Path $other
        $stray = New-FakePrefix 'stray' @('avcodec', 'avutil', 'swscale') $other
        $strayResult = Invoke-Configure 'stray' $stray
        Check ($strayResult.Code -ne 0 -and $strayResult.Out -match 'not\s+in\s+CFB_FFMPEG_PREFIX') "headers outside the prefix stop the configuration: $($strayResult.Out)"
        $partial = New-FakePrefix 'partial' @('avcodec', 'avutil')
        $partialResult = Invoke-Configure 'partial' $partial
        Check ($partialResult.Code -ne 0) "a prefix without swscale never falls back to another FFmpeg: $($partialResult.Out)"
    } finally {
        $env:PATH = $savedPath
        Remove-TestTempDirectory $fixture
    }
}

Write-Host "$($script:Checks) checks, $($script:Failures) failures"
if ($script:Failures -ne 0) { exit 1 }
exit 0
