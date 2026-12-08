<#
.SYNOPSIS
  Packages the Release build as dist\CatherineFullBodyPC-v<version>-windows-x64 (folder, ZIP and .zip.sha256). Local
  only: nothing is published, tagged or uploaded.
.DESCRIPTION
  Builds Release with tools\build.ps1 -Release unless -SkipBuild, refuses another configuration, pending work or another
  online service than the canonical cfb Worker, then stages catherine_full_body.exe, trg-updater.exe (the statically linked
  self-update helper), the MSYS2 DLLs the program loads (found by
  walking its imports; each must come from a reviewed package), the launcher image, README.txt, LICENSE.txt and the
  licence texts. The staging folder is checked by tools\check-release-folder.ps1 before the ZIP is written, and the ZIP
  and its .zip.sha256 again through an extraction into an isolated temporary folder. Everything is built in
  dist\.staging and replaces the earlier folder, ZIP and checksum only after those checks; a failure keeps them. An
  earlier folder holding anything its ZIP did not put there (saves, settings, logs) is never replaced. The version is CFB_PORT_VERSION in
  CMakeLists.txt, the only place it is written.
.PARAMETER SkipBuild
  Packages the existing build\cmake\clang64-release build; refuses another configuration or pending work.
.PARAMETER Clean
  Passes -Clean to tools\build.ps1 (deletes build\cmake\clang64-release first).
.PARAMETER OutputDirectory
  Another output folder below the temporary folder, to try the packaging without touching dist.
.PARAMETER VerifyOnly
  Only checks an existing staged folder or ZIP with tools\check-release-folder.ps1, then exits.
.EXAMPLE
  .\tools\package.ps1
  .\tools\package.ps1 -VerifyOnly dist\CatherineFullBodyPC-v0.1.0-windows-x64.zip
#>
[CmdletBinding()]
param(
    [switch]$SkipBuild,
    [switch]$Clean,
    [string]$VerifyOnly,
    [string]$OutputDirectory
)

. (Join-Path $PSScriptRoot '_common.ps1')
. (Join-Path $PSScriptRoot '_release.ps1')

$root = $script:RepoRoot
$checker = Join-Path $PSScriptRoot 'check-release-folder.ps1'
$powershell = (Get-Process -Id $PID).Path
$CanonicalService = 'https://cfb.saulobenigno.workers.dev'

function Invoke-ReleaseCheck([string]$Target) {
    $kind = if ($Target -like '*.zip') { '-Zip' } else { '-Folder' }
    & $powershell -NoProfile -ExecutionPolicy Bypass -File $checker $kind $Target | Out-Host
    return $LASTEXITCODE -eq 0
}

if ($VerifyOnly) {
    if (-not (Invoke-ReleaseCheck $VerifyOnly)) { exit 1 }
    exit 0
}

$buildDir = Join-Path $root 'build\cmake\clang64-release'
$exe = Join-Path $buildDir "bin\$script:ReleaseExe"
$dependencies = Initialize-BuildDependencies
$tc = $dependencies.Toolchain
$bin = $tc.Bin
$prefix = Split-Path $bin -Parent
$msys = Get-Msys2Root
$pacman = Join-Path $msys 'usr\bin\pacman.exe'
$pacmanDb = Join-Path $msys 'var\lib\pacman\local'
$objdump = Join-Path $bin 'llvm-objdump.exe'
$packagePrefix = 'mingw-w64-clang-x86_64-'

# Licence texts of the code compiled into the program from this repository and its fetched dependencies.
$BuiltInLicenses = [ordered]@{
    'shadPS4'       = 'gpu\shadps4\LICENSE'
    'sirit'         = 'gpu\third_party\sirit\LICENSE.txt'
    'SPIRV-Headers' = 'gpu\third_party\sirit\externals\SPIRV-Headers\LICENSE'
    'half'          = 'gpu\third_party\half\LICENSE.txt'
    'SMAA'          = 'gpu\shadps4\video_core\host_shaders\smaa\LICENSE.txt'
    'DejaVu'        = 'gpu\third_party\fonts\LICENSE-DejaVu.txt'
    'NotoSans'      = 'third_party\fonts\LICENSE-NotoSans.txt'
    'NotoSansTC'    = 'third_party\fonts\LICENSE-NotoSansTC.txt'
    'imgui'         = 'gpu\third_party\imgui\LICENSE.txt'
    'magic_enum'    = 'gpu\third_party\magic_enum\LICENSE'
    'miniz'         = 'gpu\third_party\miniz\LICENSE'
    'nanosvg'       = 'launcher\third_party\nanosvg\LICENSE.txt'
    'xbyak'         = 'gpu\third_party\xbyak\COPYRIGHT'
}
# MSYS2 packages compiled in as headers or static libraries.
$StaticPackages = @('boost', 'robin-map', 'vulkan-memory-allocator', 'vulkan-headers', 'compiler-rt')
# The packages whose DLLs may ship. A DLL from any other package stops the packaging until its licence is reviewed.
$DllPackages = @('sdl3', 'freetype', 'libpng', 'zydis', 'xxhash', 'fmt', 'libc++', 'libwinpthread', 'zlib', 'bzip2',
    'harfbuzz', 'brotli', 'graphite2', 'pcre2', 'glib2', 'gettext-runtime', 'libiconv')
$UnreviewedLicenseNote = @{
    'ffmpeg' = 'the program loads MSYS2''s GPL-3.0 FFmpeg instead of the LGPL build of gpu\ffmpeg.txt (CFB_FFMPEG_PREFIX)'
}
# FFmpeg's DLLs come from the LGPL build of gpu\ffmpeg.txt (tools\build.ps1 builds it), never from MSYS2.
$ffmpegPin = Read-FFmpegPin
$ffmpegPrefix = $dependencies.FFmpegPrefix
$ffmpegBin = Join-Path $ffmpegPrefix 'bin'
$ffmpegLicences = Join-Path $ffmpegPrefix 'share\licenses\ffmpeg'

function Get-PackageInfo([string]$Short) {
    $name = $packagePrefix + $Short
    $query = & $pacman -Q $name 2>$null
    if ($LASTEXITCODE -ne 0) { Stop-Tool "MSYS2 package $name is not installed" }
    $version = ($query -split ' ')[1]
    $fields = @{}
    $key = $null
    foreach ($line in Get-Content -LiteralPath (Join-Path $pacmanDb "$name-$version\desc")) {
        if ($line -match '^%(\w+)%$') { $key = $Matches[1]; $fields[$key] = @() }
        elseif ($line -and $key) { $fields[$key] += $line }
    }
    $base = if ($fields.ContainsKey('BASE')) { $fields['BASE'][0] } else { $name }
    $licenses = @(& $pacman -Ql $name | ForEach-Object { ($_ -split ' ', 2)[1] } | Where-Object { $_ -match '/share/licenses/.+[^/]$' })
    return @{
        Version = $version; License = ($fields['LICENSE'] -join ' ') -replace 'spdx:', ''
        Source = "https://mirror.msys2.org/mingw/sources/$base-$version.src.tar.zst"; Licenses = $licenses
    }
}

function Write-Text([string]$Path, [string]$Text) {
    [IO.File]::WriteAllText($Path, ($Text -replace "\r?\n", "`r`n"), (New-Object Text.UTF8Encoding $false))
}

$version = Get-CfbVersion $root
$name = Get-ReleaseName $version
$dist = Resolve-ReleaseDist $root $(if ($OutputDirectory) { $OutputDirectory } else { Join-Path $root 'dist' })
# Refused before the build: the earlier release folder may hold a player's files.
Restore-InterruptedReleases $dist
Assert-ReleaseFolderReplaceable $dist $name

Write-Step "Catherine: Full Body PC $version - Windows release package (Release, local only)"
if (-not $SkipBuild) {
    $build = @{ Release = $true }
    if ($Clean) { $build.Clean = $true }
    & (Join-Path $PSScriptRoot 'build.ps1') @build
    if ($LASTEXITCODE -ne 0) { Stop-Tool 'Build failed' }
}
$releaseProblems = @(Get-ReleaseBuildProblems $buildDir)
if ($releaseProblems.Count) { Stop-Tool ('the official package requires a completed Release build: ' + ($releaseProblems -join '; ')) }
$built = (Get-Item -LiteralPath $exe).VersionInfo.ProductVersion
if ($built -ne $version -and $built -ne "$version.0") { Stop-Tool "$script:ReleaseExe is version $built, CMakeLists.txt says $version (run without -SkipBuild)" }
$serviceLine = Select-String -LiteralPath (Join-Path $buildDir 'CMakeCache.txt') -Pattern '^CFB_ONLINE_SERVICE_URL:STRING=(.*)$' | Select-Object -First 1
$service = if ($serviceLine) { $serviceLine.Matches[0].Groups[1].Value } else { '' }
if ($service -ne $CanonicalService) { Stop-Tool "the Release build uses the online service '$service', not $CanonicalService" }
$ffmpegCached = Select-String -LiteralPath (Join-Path $buildDir 'CMakeCache.txt') -SimpleMatch "CFB_FFMPEG_PREFIX:PATH=$($ffmpegPrefix.Replace('\', '/'))" -Quiet
if (-not $ffmpegCached) { Stop-Tool "the Release build was not configured with the LGPL FFmpeg in $ffmpegPrefix (run without -SkipBuild)" }

$staging = New-ReleaseStaging $dist
try {
$stage = Join-Path $staging.Path $name
$zip = Join-Path $staging.Path "$name.zip"
$shaFile = "$zip.sha256"
$licenses = Join-Path $stage 'licenses'
New-Item -ItemType Directory $stage, $licenses | Out-Null

Write-Step "Staging $script:ReleaseExe"
Copy-Item -LiteralPath $exe $stage
$staged = Join-Path $stage $script:ReleaseExe
foreach ($problem in @(Get-PeDebugMetadataProblems $staged) + @(Get-PeProtectionProblems $staged)) { Stop-Tool $problem }

Write-Step "Staging $script:UpdaterHelper (the self-update helper)"
$helperBuilt = Join-Path $buildDir "bin\$script:UpdaterHelper"
if (-not (Test-Path -LiteralPath $helperBuilt -PathType Leaf)) { Stop-Tool "Missing $helperBuilt (run without -SkipBuild)" }
Copy-Item -LiteralPath $helperBuilt $stage
$stagedHelper = Join-Path $stage $script:UpdaterHelper
foreach ($problem in @(Get-PeDebugMetadataProblems $stagedHelper) + @(Get-PeProtectionProblems $stagedHelper)) { Stop-Tool $problem }
if ((Get-DllClosure $stagedHelper @($ffmpegBin, $bin) $objdump).Count) { Stop-Tool "$script:UpdaterHelper depends on a DLL that is not part of Windows" }

Write-Step 'Staging the DLLs it loads'
if (-not (Test-Path -LiteralPath $ffmpegBin -PathType Container)) { Stop-Tool "Missing $ffmpegBin (run without -SkipBuild)" }
$dlls = Get-DllClosure $exe @($ffmpegBin, $bin) $objdump
$owners = [ordered]@{}
$ffmpegDlls = @()
$ffmpegBinFull = (Resolve-Path -LiteralPath $ffmpegBin).Path
foreach ($dll in $dlls.Values) {
    if ((Split-Path $dll -Parent) -eq $ffmpegBinFull) {
        if (-not (Test-LgplFFmpegDll $dll)) { Stop-Tool "$(Split-Path $dll -Leaf) is not the LGPL FFmpeg of gpu\ffmpeg.txt" }
        $ffmpegDlls += Split-Path $dll -Leaf
        Copy-Item -LiteralPath $dll $stage
        continue
    }
    $owner = & $pacman -Qqo $dll.Substring($msys.Length).Replace('\', '/') 2>$null
    if ($LASTEXITCODE -ne 0 -or -not $owner) { Stop-Tool "No MSYS2 package owns $dll" }
    $short = $owner.Substring($packagePrefix.Length)
    if ($DllPackages -notcontains $short) {
        $why = if ($UnreviewedLicenseNote.ContainsKey($short)) { $UnreviewedLicenseNote[$short] } else { 'its licence has not been reviewed for this release' }
        Stop-Tool "$(Split-Path $dll -Leaf) comes from ${owner}: $why"
    }
    if (-not $owners.Contains($short)) { $owners[$short] = @() }
    $owners[$short] += Split-Path $dll -Leaf
    Copy-Item -LiteralPath $dll $stage
}

Write-Step 'Staging the licences'
Copy-Item -LiteralPath (Join-Path $root 'LICENSE') (Join-Path $stage 'LICENSE.txt')
foreach ($component in $BuiltInLicenses.Keys) {
    $source = Join-Path $root $BuiltInLicenses[$component]
    if (-not (Test-Path -LiteralPath $source -PathType Leaf) -or (Get-Item -LiteralPath $source).Length -eq 0) { Stop-Tool "Missing or empty licence file: $source" }
    New-Item -ItemType Directory -Force (Join-Path $licenses $component) | Out-Null
    Copy-Item -LiteralPath $source (Join-Path $licenses $component)
}
$manifest = New-Object System.Collections.Generic.List[string]
$manifest.Add("MSYS2 CLANG64 packages in $script:ReleaseExe $version and next to it. Source packages: the URL on each line.")
foreach ($short in @($owners.Keys) + $StaticPackages) {
    $info = Get-PackageInfo $short
    if ($info.Licenses.Count -eq 0) { Stop-Tool "MSYS2 package $short installs no licence file" }
    foreach ($file in $info.Licenses) {
        $relative = $file.Substring($file.IndexOf('/share/licenses/') + '/share/licenses/'.Length).Replace('/', '\')
        $target = Join-Path $licenses $relative
        if (-not (Test-Path -LiteralPath $target)) {
            New-Item -ItemType Directory -Force (Split-Path $target -Parent) | Out-Null
            Copy-Item -LiteralPath (Join-Path $prefix ($file.Substring($file.IndexOf('/share/licenses/') + 1))) $target
        }
    }
    $use = if ($owners.Contains($short)) { $owners[$short] -join ', ' } else { 'compiled in' }
    $manifest.Add('')
    $manifest.Add("$short $($info.Version) ($use)")
    $manifest.Add("  Licence: $($info.License)")
    $manifest.Add("  Source:  $($info.Source)")
}
if ($ffmpegDlls.Count -eq 0) { Stop-Tool "$script:ReleaseExe loads no FFmpeg DLL from the gpu\ffmpeg.txt build" }
New-Item -ItemType Directory -Force (Join-Path $licenses 'ffmpeg') | Out-Null
foreach ($text in 'LICENSE.md', 'COPYING.LGPLv2.1', 'BUILD.txt') {
    $source = Join-Path $ffmpegLicences $text
    if (-not (Test-Path -LiteralPath $source -PathType Leaf)) { Stop-Tool "Missing FFmpeg licence file: $source" }
    Copy-Item -LiteralPath $source (Join-Path $licenses 'ffmpeg')
}
$manifest.Add('')
$manifest.Add("ffmpeg $($ffmpegPin.version) ($($ffmpegDlls -join ', '); built from source, not an MSYS2 package)")
$manifest.Add('  Licence: LGPL-2.1-or-later')
$manifest.Add("  Source:  $($ffmpegPin.url) (SHA-256 $($ffmpegPin.sha256))")
$manifest.Add('  Configuration: licenses\ffmpeg\BUILD.txt')
Write-Text (Join-Path $licenses 'MSYS2-PACKAGES.txt') (($manifest -join "`n") + "`n")
foreach ($notice in @(@('packaging\licenses\THIRD-PARTY-LICENSES.txt', 'THIRD-PARTY-LICENSES.txt'),
        @('docs\THIRD-PARTY.md', 'THIRD-PARTY.md'),
        @('assets\source\controller\LICENSE-Gamepad-Asset-Pack.txt', 'Gamepad-Asset-Pack\LICENSE-Gamepad-Asset-Pack.txt'))) {
    $source = Join-Path $root $notice[0]
    if (-not (Test-Path -LiteralPath $source -PathType Leaf)) { Stop-Tool "Missing notice: $source" }
    $target = Join-Path $licenses $notice[1]
    New-Item -ItemType Directory -Force (Split-Path $target -Parent) | Out-Null
    Copy-Item -LiteralPath $source $target
}
$readme = (Get-Content -LiteralPath (Join-Path $root 'packaging\README.txt') -Raw).Replace('@VERSION@', $version)
Write-Text (Join-Path $stage 'README.txt') $readme

Write-Step 'Staging the launcher images'
$assetDir = Join-Path $stage 'assets\launcher'
New-Item -ItemType Directory -Force $assetDir | Out-Null
foreach ($file in @('header-art.png', 'sponsor-heart.png')) {
    $image = Join-Path $root "assets\launcher\$file"
    if (-not (Test-Path -LiteralPath $image -PathType Leaf)) { Stop-Tool "Missing launcher image: $image" }
    Copy-Item -LiteralPath $image $assetDir
}

Write-Step 'Checking the release folder'
if (-not (Invoke-ReleaseCheck $stage)) { Stop-Tool 'The staging folder holds files that must not be released' }

Write-Step 'Writing the ZIP'
Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
$files = @(Get-ChildItem -LiteralPath $stage -Recurse -File | Sort-Object { $_.FullName.Substring($stage.Length + 1).Replace('\', '/') })
$stream = [IO.File]::Open($zip, [IO.FileMode]::CreateNew)
try {
    $archive = New-Object IO.Compression.ZipArchive($stream, [IO.Compression.ZipArchiveMode]::Create)
    try {
        foreach ($file in $files) {
            $entry = "$name/" + $file.FullName.Substring($stage.Length + 1).Replace('\', '/')
            [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($archive, $file.FullName, $entry, [IO.Compression.CompressionLevel]::Optimal)
        }
    } finally { $archive.Dispose() }
} finally { $stream.Dispose() }
$archive = [IO.Compression.ZipFile]::OpenRead($zip)
try { $entries = @($archive.Entries | ForEach-Object { $_.FullName }) } finally { $archive.Dispose() }
$expected = @($files | ForEach-Object { "$name/" + $_.FullName.Substring($stage.Length + 1).Replace('\', '/') })
if (Compare-Object $expected $entries) { Stop-Tool 'The ZIP does not hold exactly the staged files' }
$hash = (Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash.ToLowerInvariant()
Write-Text $shaFile "$hash  $name.zip`n"

Write-Step 'Checking the ZIP through a temporary extraction'
if (-not (Invoke-ReleaseCheck $zip)) { Stop-Tool 'The ZIP does not hold a clean release' }

Write-Step 'Replacing the earlier release'
Publish-ReleaseCandidate $staging $name
} finally {
    Remove-ReleaseStaging $staging
}
$stage = Join-Path $dist $name
$staged = Join-Path $stage $script:ReleaseExe
$stagedHelper = Join-Path $stage $script:UpdaterHelper
$zip = Join-Path $dist "$name.zip"

Write-Host ''
Write-Host 'RELEASE PACKAGE READY (nothing was published)' -ForegroundColor Green
Write-Host "  Folder:  $stage ($($files.Count) files)"
Write-Host "  ZIP:     $zip"
Write-Host "  SHA-256: $hash"
Write-Host ("  {0} SHA-256: {1}" -f $script:ReleaseExe, (Get-FileHash -LiteralPath $staged -Algorithm SHA256).Hash.ToLowerInvariant())
Write-Host ("  {0} SHA-256: {1}" -f $script:UpdaterHelper, (Get-FileHash -LiteralPath $stagedHelper -Algorithm SHA256).Hash.ToLowerInvariant())
exit 0
