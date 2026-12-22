# Shared helpers, dot-sourced by the other tools. Works in Windows PowerShell 5.1 and PowerShell 7.
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$script:RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path

function Write-Step([string]$Text) { Write-Host "==> $Text" -ForegroundColor Cyan }
function Write-Ok([string]$Text)   { Write-Host "  [ok]   $Text" -ForegroundColor Green }
function Write-Warn([string]$Text) { Write-Host "  [warn] $Text" -ForegroundColor Yellow }
function Write-Bad([string]$Text)  { Write-Host "  [miss] $Text" -ForegroundColor Red }

# The prepared USA 1.00 game folder when it holds its archives, the one the tests that read the real game use.
function Get-PreparedGameRoot {
    $prepared = Join-Path $script:RepoRoot 'game\prepared\CUSA14836-1.00'
    if (Test-Path -LiteralPath (Join-Path $prepared 'data\Base.cpk')) { return $prepared }
    return $null
}

function Stop-Tool([string]$Text) {
    Write-Host "error: $Text" -ForegroundColor Red
    exit 1
}

function Get-VenvPython {
    $path = Join-Path $script:RepoRoot '.venv\Scripts\python.exe'
    if (Test-Path -LiteralPath $path) { return $path }
    return $null
}

# Interpreter for the scripts: the project venv, else the py launcher, else the first python on PATH.
function Get-Python {
    $venv = Get-VenvPython
    if ($venv) { return @{ Exe = $venv; Args = @() } }
    $launcher = Get-Command py -ErrorAction SilentlyContinue
    if ($launcher) { return @{ Exe = $launcher.Source; Args = @('-3') } }
    $python = Get-Command python -ErrorAction SilentlyContinue
    if ($python) { return @{ Exe = $python.Source; Args = @() } }
    return $null
}

# Runs scripts/<name> with isolated-mode Python so nothing next to the data is imported.
function Invoke-Script([string]$Name, [string[]]$Arguments = @()) {
    $python = Get-Python
    if (-not $python) { Stop-Tool 'Python 3 not found. Run tools\setup.ps1.' }
    $script = Join-Path $script:RepoRoot "scripts\$Name"
    & $python.Exe @($python.Args) '-I' $script @Arguments | Out-Host
    return $LASTEXITCODE
}

function Test-PythonModule([string]$Module) {
    $python = Get-Python
    if (-not $python) { return $false }
    $null = & $python.Exe @($python.Args) '-I' '-c' "import $Module" 2>&1
    return ($LASTEXITCODE -eq 0)
}

function Get-Msys2Root {
    $candidates = @($env:MSYS2_ROOT, 'C:\msys64', 'D:\msys64') | Where-Object { $_ }
    foreach ($candidate in $candidates) {
        if (Test-Path -LiteralPath (Join-Path $candidate 'usr\bin\pacman.exe')) { return $candidate }
    }
    return $null
}

# The only supported toolchain: MSYS2 CLANG64, as in the reference ports (the video core needs it).
$script:Toolchains = [ordered]@{
    clang64 = @{ Dir = 'clang64'; Compiler = 'clang.exe'; Package = 'mingw-w64-clang-x86_64' }
}
# Needed to build the loader, runtime and video core.
$script:BuildTools = @('clang.exe', 'cmake.exe', 'ninja.exe', 'pkgconf.exe', 'SDL3.dll', 'glslang.exe', 'vulkan-1.dll', 'libfreetype-6.dll', 'nasm.exe')

# Every MSYS2 package the build needs. A package that provides a tool is proved by that file; the others by pacman.
$script:Msys2Requirements = @(
    @{ Package = 'mingw-w64-clang-x86_64-toolchain'; File = 'clang64\bin\clang.exe' }
    @{ Package = 'mingw-w64-clang-x86_64-cmake'; File = 'clang64\bin\cmake.exe' }
    @{ Package = 'mingw-w64-clang-x86_64-ninja'; File = 'clang64\bin\ninja.exe' }
    @{ Package = 'mingw-w64-clang-x86_64-pkgconf'; File = 'clang64\bin\pkgconf.exe' }
    @{ Package = 'mingw-w64-clang-x86_64-sdl3'; File = 'clang64\bin\SDL3.dll' }
    @{ Package = 'mingw-w64-clang-x86_64-freetype'; File = 'clang64\bin\libfreetype-6.dll' }
    @{ Package = 'mingw-w64-clang-x86_64-nasm'; File = 'clang64\bin\nasm.exe' }
    @{ Package = 'mingw-w64-clang-x86_64-glslang'; File = 'clang64\bin\glslang.exe' }
    @{ Package = 'mingw-w64-clang-x86_64-vulkan-loader'; File = 'clang64\bin\vulkan-1.dll' }
    @{ Package = 'make'; File = 'usr\bin\make.exe' }
    @{ Package = 'curl'; File = 'usr\bin\curl.exe' }
    @{ Package = 'tar'; File = 'usr\bin\tar.exe' }
    @{ Package = 'xz'; File = 'usr\bin\xz.exe' }
) + @('vulkan-headers', 'vulkan-memory-allocator', 'fmt', 'boost', 'robin-map', 'xxhash', 'libpng', 'zydis', 'spirv-tools',
    'spirv-headers', 'spirv-cross') | ForEach-Object { if ($_ -is [string]) { @{ Package = "mingw-w64-clang-x86_64-$_"; File = $null } } else { $_ } }

function Get-Msys2Missing([string]$Root, [string[]]$Installed) {
    $missing = @()
    foreach ($item in $script:Msys2Requirements) {
        $present = if ($item.File) { Test-Path -LiteralPath (Join-Path $Root $item.File) } else { $Installed -contains $item.Package }
        if (-not $present) { $missing += $item.Package }
    }
    return $missing
}

# A pacman killed mid-transaction leaves its database lock behind; it is removed only when no pacman is running.
function Clear-StalePacmanLock([string]$Root, [scriptblock]$IsPacmanRunning = { [bool](Get-Process pacman -ErrorAction SilentlyContinue) }) {
    $lock = Join-Path $Root 'var\lib\pacman\db.lck'
    if (-not (Test-Path -LiteralPath $lock -PathType Leaf) -or (& $IsPacmanRunning)) { return }
    Write-Warn 'removing the pacman lock left by an interrupted installation'
    Remove-Item -LiteralPath $lock -Force
}

# Installs what the build needs and MSYS2 lacks. Nothing is touched when everything is there.
function Sync-Msys2Packages([string]$Root = (Get-Msys2Root), [scriptblock]$Query = $null, [scriptblock]$Install = $null,
    [scriptblock]$IsPacmanRunning = { [bool](Get-Process pacman -ErrorAction SilentlyContinue) }) {
    if (-not $Root) { Stop-Tool 'MSYS2 not found: install it (winget install MSYS2.MSYS2, or set MSYS2_ROOT); the build installs everything else.' }
    $pacman = Join-Path $Root 'usr\bin\pacman.exe'
    if (-not $Query) {
        $Query = { param($exe) $names = & $exe -Qq 2>&1; if ($LASTEXITCODE -ne 0) { throw "pacman -Qq failed: $names" }; @($names) }
    }
    if (-not $Install) {
        $Install = {
            param($exe, $packages)
            $ErrorActionPreference = 'Continue'
            & $exe -S --needed --noconfirm @packages 2>&1 | ForEach-Object { Write-Host "  $_" }
            $LASTEXITCODE
        }
    }
    try { $installed = @(& $Query $pacman) } catch { Stop-Tool "MSYS2 packages could not be listed: $($_.Exception.Message)" }
    $missing = @(Get-Msys2Missing $Root $installed)
    if ($missing.Count -eq 0) { Write-Ok 'MSYS2 packages: current'; return }
    Write-Step "Installing $($missing.Count) missing MSYS2 package(s): $($missing -join ', ')"
    Clear-StalePacmanLock $Root $IsPacmanRunning
    $code = @(& $Install $pacman $missing) | Select-Object -Last 1
    if ($code -ne 0) { Stop-Tool "pacman could not install the MSYS2 packages (exit code $code)" }
    $still = @(Get-Msys2Missing $Root @(& $Query $pacman))
    if ($still.Count -gt 0) { Stop-Tool "MSYS2 packages still missing after the installation: $($still -join ', ')" }
}

function Get-ToolchainStatus([string]$Name) {
    $info = $script:Toolchains[$Name]
    $root = Get-Msys2Root
    $status = @{ Name = $Name; Ready = $false; Bin = $null; Missing = @() }
    if (-not $root) { $status.Missing = @('MSYS2'); return $status }
    $bin = Join-Path $root "$($info.Dir)\bin"
    $status.Bin = $bin
    foreach ($tool in $script:BuildTools) {
        if (-not (Test-Path -LiteralPath (Join-Path $bin $tool))) { $status.Missing += $tool }
    }
    $status.Ready = ($status.Missing.Count -eq 0)
    return $status
}

function Resolve-Toolchain([string]$Requested) {
    if ($Requested -and $Requested -ne 'auto') {
        $status = Get-ToolchainStatus $Requested
        if (-not $status.Ready) { Stop-Tool "Toolchain '$Requested' is incomplete (missing: $($status.Missing -join ', '))." }
        return $status
    }
    foreach ($name in $script:Toolchains.Keys) {
        $status = Get-ToolchainStatus $name
        if ($status.Ready) { return $status }
    }
    Stop-Tool 'MSYS2 CLANG64 toolchain or libraries missing (tools\build.ps1, tools\test.ps1 and tools\package.ps1 install them).'
}

# FFmpeg for libSceVideodec2 is built from gpu\ffmpeg.txt by tools\build-ffmpeg.sh (LGPL, the game's decoders only), never
# taken from MSYS2, whose FFmpeg is GPL-3.0-or-later with dozens of codec libraries.
function Read-FFmpegPin {
    $pin = @{}
    foreach ($line in Get-Content -LiteralPath (Join-Path $script:RepoRoot 'gpu\ffmpeg.txt')) {
        if ($line -match '^\s*(#|$)') { continue }
        $key, $value = $line -split '\s+', 2
        $pin[$key] = $value
    }
    foreach ($key in 'version', 'url', 'sha256', 'configure') { if (-not $pin.ContainsKey($key)) { throw "gpu\ffmpeg.txt has no $key" } }
    return $pin
}

function Get-FFmpegPrefix { Join-Path $script:RepoRoot "cache\deps\ffmpeg\$((Read-FFmpegPin).version)\clang64" }

function Get-FFmpegBuildStamp {
    $pin = (Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $script:RepoRoot 'gpu\ffmpeg.txt')).Hash.ToLowerInvariant()
    $script = (Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $script:RepoRoot 'tools\build-ffmpeg.sh')).Hash.ToLowerInvariant()
    return "$pin-$script"
}

# Why the prefix is not the finished LGPL build of the current pin and script (the checks of tools\build-ffmpeg.sh), or $null.
function Get-FFmpegProblem([string]$Prefix) {
    $licenses = Join-Path $Prefix 'share\licenses\ffmpeg'
    foreach ($name in 'cfb-build.stamp', 'cfb-libs.sha256', 'BUILD.txt') {
        if (-not (Test-Path -LiteralPath (Join-Path $licenses $name) -PathType Leaf)) { return "not built yet (no $name)" }
    }
    if ((Get-Content -Raw -LiteralPath (Join-Path $licenses 'cfb-build.stamp')) -cne (Get-FFmpegBuildStamp)) {
        return 'built from another gpu\ffmpeg.txt or tools\build-ffmpeg.sh'
    }
    $version = (Read-FFmpegPin).version
    if (-not (Get-Content -LiteralPath (Join-Path $licenses 'BUILD.txt') -TotalCount 1).StartsWith("FFmpeg $version,")) {
        return "not FFmpeg $version"
    }
    foreach ($line in Get-Content -LiteralPath (Join-Path $licenses 'cfb-libs.sha256')) {
        $hash, $relative = $line -split '\s+', 2
        $file = Join-Path $Prefix $relative.TrimStart('*')
        if (-not (Test-Path -LiteralPath $file -PathType Leaf)) { return "$relative is missing" }
        if ((Get-FileHash -Algorithm SHA256 -LiteralPath $file).Hash -ine $hash) { return "$relative changed since it was built" }
    }
    foreach ($library in 'avcodec', 'avutil', 'swscale') {
        $dll = @(Get-ChildItem -LiteralPath (Join-Path $Prefix 'bin') -Filter "$library-*.dll" -File -ErrorAction SilentlyContinue)
        if ($dll.Count -ne 1) { return "no single $library DLL" }
        if (-not (Test-LgplFFmpegDll $dll[0].FullName)) { return "$($dll[0].Name) is not an LGPL build" }
    }
    return $null
}

function Invoke-FFmpegBuild([string]$Prefix, [string]$Work) {
    $root = Get-Msys2Root
    $bash = if ($root) { Join-Path $root 'usr\bin\bash.exe' } else { $null }
    if (-not $bash -or -not (Test-Path -LiteralPath $bash)) { Stop-Tool 'MSYS2 bash is needed to build FFmpeg' }
    $saved = @{ MSYSTEM = $env:MSYSTEM; CHERE_INVOKING = $env:CHERE_INVOKING }
    $env:MSYSTEM = 'CLANG64'
    $env:CHERE_INVOKING = '1'
    Push-Location $script:RepoRoot
    try {
        $command = "bash tools/build-ffmpeg.sh '$($Prefix.Replace('\', '/'))' '$($Work.Replace('\', '/'))'"
        $ErrorActionPreference = 'Continue'
        & $bash -lc $command 2>&1 | ForEach-Object { Write-Host "  $_" }
        return $LASTEXITCODE
    } finally {
        Pop-Location
        foreach ($name in $saved.Keys) {
            if ($null -eq $saved[$name]) { Remove-Item "env:$name" -ErrorAction SilentlyContinue } else { Set-Item "env:$name" $saved[$name] }
        }
    }
}

# Builds the pinned LGPL FFmpeg unless the prefix already holds it; returns the prefix. Never falls back to MSYS2's FFmpeg.
function Sync-FFmpeg([string]$Prefix = (Get-FFmpegPrefix), [scriptblock]$Build = { param($prefix, $work) Invoke-FFmpegBuild $prefix $work }) {
    $version = (Read-FFmpegPin).version
    $problem = Get-FFmpegProblem $Prefix
    if (-not $problem) { Write-Ok "FFmpeg $version (LGPL): current in $Prefix"; return $Prefix }
    Write-Step "Building FFmpeg ${version}: $problem"
    $code = @(& $Build $Prefix (Join-Path (Split-Path $Prefix -Parent) 'work')) | Select-Object -Last 1
    if ($code -ne 0) { Stop-Tool "FFmpeg could not be built (tools\build-ffmpeg.sh, gpu\ffmpeg.txt; exit code $code)" }
    $problem = Get-FFmpegProblem $Prefix
    if ($problem) { Stop-Tool "FFmpeg in $Prefix is not usable after the build: $problem" }
    return $Prefix
}

# An FFmpeg DLL is the LGPL build: its licence string says so and its configuration has no GPL or nonfree part.
function Test-LgplFFmpegDll([string]$Path) {
    $text = [Text.Encoding]::GetEncoding(28591).GetString([IO.File]::ReadAllBytes($Path))
    return $text.Contains('LGPL version 2.1 or later') -and -not $text.Contains('--enable-gpl') -and -not $text.Contains('--enable-nonfree')
}

# The FFmpeg DLLs sit beside the program, as in a release, so Windows never loads MSYS2's from PATH.
function Install-FFmpegRuntime([string]$Prefix, [string]$Directory) {
    foreach ($dll in Get-ChildItem -LiteralPath (Join-Path $Prefix 'bin') -Filter '*.dll' -File) {
        if (-not (Test-LgplFFmpegDll $dll.FullName)) { Stop-Tool "$($dll.Name) is not the LGPL FFmpeg of gpu\ffmpeg.txt" }
        $target = Join-Path $Directory $dll.Name
        if (-not (Test-Path -LiteralPath $target) -or (Get-FileHash -LiteralPath $target).Hash -ne (Get-FileHash -LiteralPath $dll.FullName).Hash) {
            Copy-Item -LiteralPath $dll.FullName -Destination $target -Force
        }
    }
}

# Fetches the pinned sources in gpu\deps.txt that are missing or not at their commit, and returns their paths. A fetched
# folder stays pristine and holds its commit in .cfb_commit; CMake builds the patched copies (cmake\CfbPinnedSources.cmake).
function Sync-GpuDependencies {
    $git = Get-Command git -ErrorAction SilentlyContinue
    if (-not $git) { Stop-Tool 'git is needed to fetch the video core dependencies (gpu\deps.txt).' }
    $gpu = Join-Path $script:RepoRoot 'gpu'
    $fetched = @()
    foreach ($line in Get-Content -LiteralPath (Join-Path $gpu 'deps.txt')) {
        if ($line -match '^\s*(#|$)') { continue }
        $path, $url, $commit = -split $line
        $dir = Join-Path $gpu $path
        $stamp = Join-Path $dir '.cfb_commit'
        $recorded = if (Test-Path -LiteralPath $stamp) { (Get-Content -LiteralPath $stamp -Raw).Trim() } else { $null }
        if ($recorded -eq $commit) { continue }
        $reason = if ($null -eq $recorded) { 'not fetched yet' } else { 'not the pristine pinned checkout' }
        Write-Step "Fetching $path ($($commit.Substring(0, 7))): $reason"
        if (Test-Path -LiteralPath $dir) { Remove-Item -LiteralPath $dir -Recurse -Force }
        New-Item -ItemType Directory -Force -Path $dir | Out-Null
        & git -C $dir init --quiet
        & git -C $dir fetch --quiet --depth 1 $url $commit
        if ($LASTEXITCODE -ne 0) { Stop-Tool "git fetch failed for $url" }
        & git -C $dir -c advice.detachedHead=false checkout --quiet FETCH_HEAD
        if (Test-Path -LiteralPath (Join-Path $dir '.gitmodules')) {
            & git -C $dir submodule update --quiet --init --recursive --depth 1
            if ($LASTEXITCODE -ne 0) { Stop-Tool "submodules of $path failed" }
        }
        [System.IO.File]::WriteAllText($stamp, $commit, [System.Text.Encoding]::ASCII)
        $fetched += $path
    }
    return $fetched
}

# The AppImage's build environment: Ubuntu 20.04 (glibc 2.31) with the SDL3 and NASM that packaging/linux/ci-deps.sh
# pins, which UbuntuBuild has. Quote-free, so every PowerShell passes it to wsl.exe unchanged.
$script:LinuxBuildProbe = '. /etc/os-release; echo os $ID $VERSION_ID; getconf GNU_LIBC_VERSION; command -v clang cmake ninja ld.lld pkg-config >/dev/null && echo tools ready; echo sdl3 $(pkg-config --modversion sdl3); nasm -v'

function Test-LinuxBuildFacts([string]$Facts, [string]$Deps) {
    $sdl = [regex]::Match($Deps, '(?m)^SDL_VERSION=([0-9.]+)').Groups[1].Value
    $nasm = [regex]::Match($Deps, '(?m)^NASM_VERSION=([0-9.]+)').Groups[1].Value
    if (-not $sdl -or -not $nasm) { return $false }
    $lines = @($Facts -split "`n" | ForEach-Object { $_.Trim() })
    return $lines -contains 'os ubuntu 20.04' -and $lines -contains 'glibc 2.31' -and $lines -contains 'tools ready' -and
        $lines -contains "sdl3 $sdl" -and @($lines | Where-Object { $_.StartsWith("NASM version $nasm ") }).Count -gt 0
}

# UbuntuBuild when it is registered and is that environment, or ''. The hooks let the tests name other distributions:
# UbuntuBuild and then the Focal names are asked first.
function Find-LinuxBuildDistro([hashtable]$Hooks = @{}) {
    $list = if ($Hooks.ContainsKey('List')) { $Hooks['List'] } else {
        { if (Get-Command wsl.exe -ErrorAction SilentlyContinue) { & wsl.exe -l -q 2>$null | Where-Object { ("$_" -replace "`0", '').Trim() -eq 'UbuntuBuild' } } }
    }
    $facts = if ($Hooks.ContainsKey('Facts')) { $Hooks['Facts'] } else {
        { param($distro) (& wsl.exe -d $distro --exec /bin/bash -c $script:LinuxBuildProbe 2>$null | Out-String) }
    }
    $deps = Get-Content -LiteralPath (Join-Path $script:RepoRoot 'packaging\linux\ci-deps.sh') -Raw
    $names = @(& $list | ForEach-Object { ("$_" -replace "`0", '').Trim() } | Where-Object { $_ })
    $ordered = @($names | Where-Object { $_ -eq 'UbuntuBuild' }) +
        @($names | Where-Object { $_ -ne 'UbuntuBuild' -and $_ -match 'Focal' }) +
        @($names | Where-Object { $_ -notmatch 'Focal' })
    foreach ($name in $ordered) {
        if (Test-LinuxBuildFacts ("$(& $facts $name)" -replace "`0", '') $deps) { return $name }
    }
    return ''
}

# Configures the CMake build folder unless it already is the same configuration with the same FFmpeg; true when it did.
function Initialize-CMakeBuild([string]$Config, [string]$BuildDir, [string]$FFmpegPrefix, [scriptblock]$Configure = $null) {
    if (-not $Configure) { $Configure = { param($cmakeArguments) & cmake @cmakeArguments; $LASTEXITCODE } }
    $ffmpeg = $FFmpegPrefix.Replace('\', '/')
    $cache = Join-Path $BuildDir 'CMakeCache.txt'
    $configured = (Test-Path -LiteralPath (Join-Path $BuildDir 'build.ninja')) -and (Test-Path -LiteralPath $cache) -and
        (Select-String -LiteralPath $cache -SimpleMatch "CMAKE_BUILD_TYPE:STRING=$Config" -Quiet)
    $sameFFmpeg = $configured -and (Select-String -LiteralPath $cache -SimpleMatch "CFB_FFMPEG_PREFIX:PATH=$ffmpeg" -Quiet)
    if ($configured -and $sameFFmpeg) { return $false }
    Write-Step 'Configuring'
    $cmakeArguments = @('-S', $script:RepoRoot, '-B', $BuildDir, '-G', 'Ninja', "-DCMAKE_BUILD_TYPE=$Config", '-DCMAKE_C_COMPILER=clang', "-DCFB_FFMPEG_PREFIX=$ffmpeg")
    if ($configured) { $cmakeArguments += '--fresh' }
    $code = @(& $Configure $cmakeArguments) | Select-Object -Last 1
    if ($code -ne 0) { Stop-Tool 'CMake configuration failed' }
    return $true
}

# Everything the build, the tests and the package need, each step doing nothing when it is current: MSYS2 packages (NASM
# included), the video core sources, and the LGPL FFmpeg. build.ps1, test.ps1 and package.ps1 all start here.
function Initialize-BuildDependencies {
    Write-Step 'MSYS2 packages'
    Sync-Msys2Packages
    $toolchain = Resolve-Toolchain 'auto'
    $env:PATH = "$($toolchain.Bin);$env:PATH"
    Write-Step "Toolchain clang64 ($($toolchain.Bin))"
    $fetched = @(Sync-GpuDependencies)
    if ($fetched.Count -eq 0) { Write-Step 'Pinned sources (gpu\deps.txt): current' }
    Write-Step 'FFmpeg (gpu\ffmpeg.txt, LGPL)'
    return @{ Toolchain = $toolchain; FFmpegPrefix = (Sync-FFmpeg) }
}
