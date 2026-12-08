<#
.SYNOPSIS
  Checks that tools\check-release-folder.ps1 accepts a clean release and refuses player data, saves, game files, logs,
  crash dumps, missing licence files, debug markers, developer paths (ASCII and UTF-16), secrets and a damaged ZIP.
  Placeholder files in an isolated temporary folder only: nothing is built, launched or published.
#>
$ErrorActionPreference = 'Stop'
$Root = Split-Path $PSScriptRoot -Parent
$ReleaseCheck = Join-Path $Root 'tools\check-release-folder.ps1'
. (Join-Path $Root 'tests\support\test_temp_dir.ps1')
$PowerShell = (Get-Process -Id $PID).Path
Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem

$RootLeaves = 'catherine_full_body.exe', 'trg-updater.exe', 'SDL3.dll', 'libc++.dll', 'libwinpthread-1.dll', 'README.txt', 'LICENSE.txt'
$LicenseLeaves = 'MSYS2-PACKAGES.txt', 'shadPS4\LICENSE', 'sirit\LICENSE.txt', 'SPIRV-Headers\LICENSE', 'half\LICENSE.txt',
    'SMAA\LICENSE.txt', 'DejaVu\LICENSE-DejaVu.txt', 'NotoSans\LICENSE-NotoSans.txt', 'NotoSansTC\LICENSE-NotoSansTC.txt',
    'imgui\LICENSE.txt', 'magic_enum\LICENSE', 'miniz\LICENSE', 'nanosvg\LICENSE.txt', 'xbyak\COPYRIGHT',
    'THIRD-PARTY-LICENSES.txt', 'THIRD-PARTY.md', 'ffmpeg\LICENSE.md', 'ffmpeg\COPYING.LGPLv2.1', 'ffmpeg\BUILD.txt',
    'Gamepad-Asset-Pack\LICENSE-Gamepad-Asset-Pack.txt'
$LgplMarker = 'x License: LGPL version 2.1 or later x --disable-everything --enable-decoder=h264,hevc x'
$FFmpegLeaves = 'avcodec-62.dll', 'avutil-60.dll', 'swscale-9.dll'

$Cases = [ordered]@{
    'fresh extraction'      = $null
    'licence text names'    = @{ Path = 'licenses\libiconv\COPYING.LIB'; Accept = $true }
    'user folder'           = @{ Path = 'user\' }
    'settings file'         = @{ Path = 'user\cfb.ini' }
    'root settings file'    = @{ Path = 'cfb.ini' }
    'bug report receipts'   = @{ Path = 'bug_reports.json' }
    'update journal'        = @{ Path = 'trg-updater.pending' }
    'save folder'           = @{ Path = 'savedata\SAVEDATA00\a.dat' }
    'save work copy'        = @{ Path = 'licenses\SAVEDATA00.cfb-work' }
    'save marker'           = @{ Path = 'licenses\SAVEDATA00.cfb-commit' }
    'saves'                 = @{ Path = 'saves\a.sav' }
    'online instances'      = @{ Path = 'online-instances\a\cfb.ini' }
    'cache'                 = @{ Path = 'cache\a.txt' }
    'logs folder'           = @{ Path = 'logs\catherine_full_body_001.txt' }
    'log file'              = @{ Path = 'catherine_full_body_001.log' }
    'crash dump'            = @{ Path = 'catherine_full_body_001.dmp' }
    'game folder'           = @{ Path = 'game\' }
    'prepared game'         = @{ Path = 'prepared\a.txt' }
    'boot image'            = @{ Path = 'image\a.txt' }
    'eboot'                 = @{ Path = 'eboot.bin' }
    'eboot mixed case'      = @{ Path = 'EBOOT.BIN' }
    'param.sfo'             = @{ Path = 'param.sfo' }
    'sce_sys'               = @{ Path = 'sce_sys\a.txt' }
    'cpk archive'           = @{ Path = 'data.cpk' }
    'ps4 package'           = @{ Path = 'game.pkg' }
    'ps4 module'            = @{ Path = 'libc.prx' }
    'pdb'                   = @{ Path = 'catherine_full_body.pdb' }
    'debug file'            = @{ Path = 'catherine_full_body.debug' }
    'symbols folder'        = @{ Path = 'symbols\a.txt' }
    'pipeline cache'        = @{ Path = 'shaders.pipeline_cache' }
    'worker source'         = @{ Path = 'worker.js' }
    'wrangler config'       = @{ Path = 'wrangler.toml' }
    'wrangler secrets file' = @{ Path = '.dev.vars' }
    'env file'              = @{ Path = '.env' }
    'renderdoc'             = @{ Path = 'renderdoc.dll' }
    'vulkan loader'         = @{ Path = 'vulkan-1.dll' }
    'vulkan layer'          = @{ Path = 'VkLayer_test.dll' }
    'backup'                = @{ Path = 'cfb.ini.bak' }
    'temp file'             = @{ Path = 'x.tmp' }
    'source file'           = @{ Path = 'main.cpp' }
    'script'                = @{ Path = 'run.ps1' }
    'unexpected file'       = @{ Path = 'notes.txt' }
    'unexpected folder'     = @{ Path = 'extra\a.txt' }
    'unexpected dll'        = @{ Path = 'other.dll' }
    'unexpected exe'        = @{ Path = 'tool.exe' }
    'extra asset'           = @{ Path = 'assets\launcher\other.png' }
    'extra asset folder'    = @{ Path = 'assets\game\a.png' }
    'license program'       = @{ Path = 'licenses\tool.exe' }
    'license dll'           = @{ Path = 'licenses\foo\x.dll' }
    'missing exe'           = @{ Path = 'catherine_full_body.exe'; Delete = $true }
    'missing readme'        = @{ Path = 'README.txt'; Delete = $true }
    'missing updater helper' = @{ Path = 'trg-updater.exe'; Delete = $true }
    'missing SDL3'          = @{ Path = 'SDL3.dll'; Delete = $true }
    'missing libc++'        = @{ Path = 'libc++.dll'; Delete = $true }
    'missing winpthread'    = @{ Path = 'libwinpthread-1.dll'; Delete = $true }
    'updater log'           = @{ Path = 'trg-updater.log' }
    'updater backup folder' = @{ Path = 'trg-update-backup\a.txt' }
    'updater job file'      = @{ Path = 'update-job.txt' }
    'missing license'       = @{ Path = 'LICENSE.txt'; Delete = $true }
    'missing header art'    = @{ Path = 'assets\launcher\header-art.png'; Delete = $true }
    'missing sponsor heart' = @{ Path = 'assets\launcher\sponsor-heart.png'; Delete = $true }
    'missing packages'      = @{ Path = 'licenses\MSYS2-PACKAGES.txt'; Delete = $true }
    'missing shadPS4'       = @{ Path = 'licenses\shadPS4\LICENSE'; Delete = $true }
    'missing font licence'  = @{ Path = 'licenses\NotoSansTC\LICENSE-NotoSansTC.txt'; Delete = $true }
    'ps4 package magic'     = @{ Path = 'catherine_full_body.exe'; Bytes = [byte[]](0x7F, 0x43, 0x4E, 0x54, 0, 0) }
    'ps4 self magic'        = @{ Path = 'catherine_full_body.exe'; Bytes = [byte[]](0x4F, 0x15, 0x3D, 0x1D, 0, 0) }
    'elf magic'             = @{ Path = 'README.txt'; Bytes = [byte[]](0x7F, 0x45, 0x4C, 0x46, 0, 0) }
    'cpk magic'             = @{ Path = 'README.txt'; Bytes = [byte[]](0x43, 0x50, 0x4B, 0x20, 0, 0) }
    'helper developer path' = @{ Path = 'trg-updater.exe'; Bytes = [Text.Encoding]::ASCII.GetBytes('x:/VisualStudio/repos/y/a.cpp') }
    'helper debug marker'   = @{ Path = 'trg-updater.exe'; Bytes = [Text.Encoding]::ASCII.GetBytes('DEBUG_SAULO Timing x') }
    'debug marker'          = @{ Path = 'catherine_full_body.exe'; Bytes = [Text.Encoding]::ASCII.GetBytes('DEBUG_SAULO Timing x') }
    'debug marker 16'       = @{ Path = 'catherine_full_body.exe'; Bytes = [Text.Encoding]::Unicode.GetBytes('DEBUG_SAULO') }
    'visual studio path'    = @{ Path = 'catherine_full_body.exe'; Bytes = [Text.Encoding]::ASCII.GetBytes('x:/VisualStudio/repos/y/a.cpp') }
    'user profile path'     = @{ Path = 'catherine_full_body.exe'; Bytes = [Text.Encoding]::ASCII.GetBytes('x ' + 'C:' + '\Users\someone\source\a.cpp') }
    'user path 16'          = @{ Path = 'catherine_full_body.exe'; Bytes = [Text.Encoding]::Unicode.GetBytes('x D:\Users\someone\a.cpp') }
    'msys path'             = @{ Path = 'catherine_full_body.exe'; Bytes = [Text.Encoding]::ASCII.GetBytes('C:/msys64/clang64/include') }
    'repository path'       = @{ Path = 'catherine_full_body.exe'; Bytes = [Text.Encoding]::ASCII.GetBytes("path $Root x") }
    'repository path 16'    = @{ Path = 'catherine_full_body.exe'; Bytes = [Text.Encoding]::Unicode.GetBytes("path $Root x") }
    'build tree path'       = @{ Path = 'catherine_full_body.exe'; Bytes = [Text.Encoding]::ASCII.GetBytes('build\cmake\clang64') }
    'dashboard token'       = @{ Path = 'README.txt'; Bytes = [Text.Encoding]::ASCII.GetBytes('CFB_DASHBOARD_TOKEN=abc') }
    'github token'          = @{ Path = 'README.txt'; Bytes = [Text.Encoding]::ASCII.GetBytes('ghp_' + ('a' * 36)) }
    'private key'           = @{ Path = 'README.txt'; Bytes = [Text.Encoding]::ASCII.GetBytes('-----BEGIN RSA PRIVATE KEY-----') }
    'cloudflare token name' = @{ Path = 'README.txt'; Bytes = [Text.Encoding]::ASCII.GetBytes('CLOUDFLARE_API_TOKEN') }
    'GPL FFmpeg'            = @{ Path = 'avcodec-62.dll'; Bytes = [Text.Encoding]::ASCII.GetBytes('License: GPL version 3 or later --enable-gpl') }
    'nonfree FFmpeg'        = @{ Path = 'avcodec-62.dll'; Bytes = [Text.Encoding]::ASCII.GetBytes("$LgplMarker --enable-nonfree") }
    'unmarked FFmpeg'       = @{ Path = 'swscale-9.dll'; Bytes = [Text.Encoding]::ASCII.GetBytes('placeholder') }
    'missing avcodec'       = @{ Path = 'avcodec-62.dll'; Delete = $true }
    'missing avutil'        = @{ Path = 'avutil-60.dll'; Delete = $true }
    'avformat library'      = @{ Path = 'avformat-62.dll'; Bytes = [Text.Encoding]::ASCII.GetBytes($LgplMarker) }
    'swresample library'    = @{ Path = 'swresample-6.dll'; Bytes = [Text.Encoding]::ASCII.GetBytes($LgplMarker) }
    'x264 library'          = @{ Path = 'libx264-165.dll' }
    'x265 library'          = @{ Path = 'libx265-216.dll' }
    'GPL FFmpeg build file' = @{ Path = 'licenses\ffmpeg\BUILD.txt'; Bytes = [Text.Encoding]::ASCII.GetBytes('./configure --enable-gpl') }
    'missing FFmpeg licence' = @{ Path = 'licenses\ffmpeg\COPYING.LGPLv2.1'; Delete = $true }
    'missing third party'   = @{ Path = 'licenses\THIRD-PARTY-LICENSES.txt'; Delete = $true }
    'missing pad licence'   = @{ Path = 'licenses\Gamepad-Asset-Pack\LICENSE-Gamepad-Asset-Pack.txt'; Delete = $true }
}

function New-FakePe([string]$Path, [UInt16]$DllCharacteristics, [UInt32[]]$SectionFlags, [UInt16]$Subsystem = 2, [string]$Manifest = '') {
    $pe = 0x80
    $optional = $pe + 24
    $optionalSize = 240
    $bytes = New-Object byte[] ($optional + $optionalSize + 40 * $SectionFlags.Count)
    [BitConverter]::GetBytes([int32]$pe).CopyTo($bytes, 0x3c)
    [BitConverter]::GetBytes([UInt32]0x4550).CopyTo($bytes, $pe)
    [BitConverter]::GetBytes([UInt16]$SectionFlags.Count).CopyTo($bytes, $pe + 6)
    [BitConverter]::GetBytes([UInt16]$optionalSize).CopyTo($bytes, $pe + 20)
    [BitConverter]::GetBytes([UInt16]0x20B).CopyTo($bytes, $optional)
    [BitConverter]::GetBytes($Subsystem).CopyTo($bytes, $optional + 68)
    [BitConverter]::GetBytes($DllCharacteristics).CopyTo($bytes, $optional + 70)
    for ($i = 0; $i -lt $SectionFlags.Count; $i++) {
        $at = $optional + $optionalSize + 40 * $i
        [Text.Encoding]::ASCII.GetBytes(".s$i").CopyTo($bytes, $at)
        [BitConverter]::GetBytes($SectionFlags[$i]).CopyTo($bytes, $at + 36)
    }
    [IO.File]::WriteAllBytes($Path, $bytes + [Text.Encoding]::ASCII.GetBytes($Manifest))
}

function New-Stage([string]$Folder) {
    New-Item -ItemType Directory -Force $Folder | Out-Null
    foreach ($leaf in $RootLeaves) { Set-Content -LiteralPath (Join-Path $Folder $leaf) -Value 'placeholder' }
    New-Item -ItemType Directory -Force (Join-Path $Folder 'assets\launcher') | Out-Null
    foreach ($image in @('header-art.png', 'sponsor-heart.png')) {
        Set-Content -LiteralPath (Join-Path $Folder "assets\launcher\$image") -Value 'placeholder'
    }
    foreach ($leaf in $FFmpegLeaves) { [IO.File]::WriteAllText((Join-Path $Folder $leaf), $LgplMarker) }
    foreach ($leaf in $LicenseLeaves) {
        $target = Join-Path $Folder "licenses\$leaf"
        New-Item -ItemType Directory -Force (Split-Path $target) | Out-Null
        Set-Content -LiteralPath $target -Value 'placeholder'
    }
}

function Test-Accepted([string[]]$Arguments) {
    $global:LASTEXITCODE = 0
    & $PowerShell -NoProfile -NonInteractive -ExecutionPolicy Bypass -File $ReleaseCheck @Arguments -SkipBinaryChecks *> $null
    return $LASTEXITCODE -eq 0
}

function New-ReleaseZip([string]$Stage, [string]$Zip, [string]$Wrapper, [string[]]$ExtraEntries = @()) {
    $stream = [IO.File]::Open($Zip, [IO.FileMode]::CreateNew)
    try {
        $archive = New-Object IO.Compression.ZipArchive($stream, [IO.Compression.ZipArchiveMode]::Create)
        try {
            foreach ($file in Get-ChildItem -LiteralPath $Stage -Recurse -File) {
                $entry = $file.FullName.Substring($Stage.Length + 1).Replace('\', '/')
                if ($Wrapper) { $entry = "$Wrapper/$entry" }
                [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($archive, $file.FullName, $entry)
            }
            foreach ($name in $ExtraEntries) {
                $entry = $archive.CreateEntry($name)
                $writer = New-Object IO.StreamWriter($entry.Open())
                $writer.Write('placeholder')
                $writer.Dispose()
            }
        } finally { $archive.Dispose() }
    } finally { $stream.Dispose() }
}

function Write-Sidecar([string]$Zip, [string]$Hash = $null, [string]$Name = $null) {
    if (-not $Hash) { $Hash = (Get-FileHash -LiteralPath $Zip -Algorithm SHA256).Hash.ToLowerInvariant() }
    if (-not $Name) { $Name = Split-Path $Zip -Leaf }
    [IO.File]::WriteAllText("$Zip.sha256", "$Hash  $Name`n")
}

$failures = 0
$total = 0
$fixture = New-TestTempDirectory 'cfb-release-check-tests' $Root
$StageRoot = $fixture.Path
try {
    foreach ($case in $Cases.Keys) {
        $total++
        $stage = Join-Path $StageRoot ($case -replace '\W', '_')
        New-Stage $stage
        $extra = $Cases[$case]
        if ($extra) {
            $target = Join-Path $stage $extra.Path
            if ($extra.ContainsKey('Delete')) {
                Remove-Item -LiteralPath $target
            } elseif ($extra.Path.EndsWith('\')) {
                New-Item -ItemType Directory -Force $target | Out-Null
            } else {
                New-Item -ItemType Directory -Force (Split-Path $target) | Out-Null
                if ($extra.ContainsKey('Bytes')) { [IO.File]::WriteAllBytes($target, $extra.Bytes) } else { Set-Content -LiteralPath $target -Value 'placeholder' }
            }
        }
        $expected = ($null -eq $extra) -or ($extra.ContainsKey('Accept') -and $extra.Accept)
        if ((Test-Accepted @('-Folder', $stage)) -ne $expected) {
            Write-Host "  FAIL $case"
            $failures++
        }
    }

    $name = 'CatherineFullBodyPC-v0.1.0-windows-x64'
    $zipStage = Join-Path $StageRoot 'zip_source'
    New-Stage $zipStage
    $zipCases = [ordered]@{
        'zip clean'               = @{ Accept = $true }
        'zip flat'                = @{ Wrapper = '' }
        'zip other wrapper'       = @{ Wrapper = 'Other' }
        'zip extra file'          = @{ Entries = @("$name/notes.txt") }
        'zip user data'           = @{ Entries = @("$name/user/cfb.ini") }
        'zip save'                = @{ Entries = @("$name/user/savedata/SAVEDATA00/a.dat") }
        'zip traversal'           = @{ Entries = @("$name/../evil.txt") }
        'zip backslash'           = @{ Entries = @("$name\evil.txt") }
        'zip drive path'          = @{ Entries = @('C:/evil.txt') }
        'zip no checksum'         = @{ NoSidecar = $true }
        'zip wrong checksum'      = @{ Hash = ('0' * 64) }
        'zip checksum names file' = @{ SidecarName = 'other.zip' }
        'zip other name'          = @{ ZipName = 'Catherine.zip' }
        'zip other version form'  = @{ ZipName = 'CatherineFullBodyPC-v0.1-windows-x64.zip' }
    }
    foreach ($case in $zipCases.Keys) {
        $total++
        $options = $zipCases[$case]
        $folder = Join-Path $StageRoot ($case -replace '\W', '_')
        New-Item -ItemType Directory -Force $folder | Out-Null
        $zipName = if ($options.ContainsKey('ZipName')) { $options.ZipName } else { "$name.zip" }
        $zip = Join-Path $folder $zipName
        $wrapper = if ($options.ContainsKey('Wrapper')) { $options.Wrapper } else { $name }
        $entries = if ($options.ContainsKey('Entries')) { $options.Entries } else { @() }
        New-ReleaseZip $zipStage $zip $wrapper $entries
        if (-not $options.ContainsKey('NoSidecar')) {
            $hash = if ($options.ContainsKey('Hash')) { $options.Hash } else { $null }
            $sidecarName = if ($options.ContainsKey('SidecarName')) { $options.SidecarName } else { $null }
            Write-Sidecar $zip $hash $sidecarName
        }
        if ((Test-Accepted @('-Zip', $zip)) -ne ($options.ContainsKey('Accept') -and $options.Accept)) {
            Write-Host "  FAIL $case"
            $failures++
        }
    }

    # A release without the self-update helper is refused for that reason, as a folder and as a ZIP.
    $noHelper = Join-Path $StageRoot 'no_helper'
    New-Stage $noHelper
    Remove-Item -LiteralPath (Join-Path $noHelper 'trg-updater.exe')
    New-Item -ItemType Directory -Force (Join-Path $StageRoot 'no_helper_zip') | Out-Null
    $noHelperZip = Join-Path $StageRoot "no_helper_zip\$name.zip"
    New-ReleaseZip $noHelper $noHelperZip $name
    Write-Sidecar $noHelperZip
    foreach ($arguments in @(, @('-Folder', $noHelper)) + @(, @('-Zip', $noHelperZip))) {
        $total++
        $global:LASTEXITCODE = 0
        $output = & $PowerShell -NoProfile -NonInteractive -ExecutionPolicy Bypass -File $ReleaseCheck @arguments -SkipBinaryChecks *>&1 | Out-String
        if ($LASTEXITCODE -eq 0 -or -not $output.Contains('missing: trg-updater.exe')) {
            Write-Host "  FAIL missing updater helper is not named ($($arguments[0]))"
            $failures++
        }
    }

    # The packaging scripts name the one version source and refuse what is not reviewed.
    $total++
    $package = Get-Content -Raw -LiteralPath (Join-Path $Root 'tools\package.ps1')
    $release = Get-Content -Raw -LiteralPath (Join-Path $Root 'tools\package-release.ps1')
    $helpers = Get-Content -Raw -LiteralPath (Join-Path $Root 'tools\_release.ps1')
    $version = [regex]::Match((Get-Content -Raw -LiteralPath (Join-Path $Root 'CMakeLists.txt')), '(?m)^set\(CFB_PORT_VERSION "([0-9.]+)"\)').Groups[1].Value
    if ($version -ne '0.1.0' -or -not $helpers.Contains('set\(CFB_PORT_VERSION') -or -not $package.Contains('Get-CfbVersion') -or
        -not $release.Contains('Get-CfbVersion') -or $package -match "(?m)^\s*\`$DllPackages\s*=.*'ffmpeg'" -or
        $release -match 'virustotal\.com/api|Invoke-WebRequest|Invoke-RestMethod|curl ') {
        Write-Host '  FAIL packaging scripts: version source, FFmpeg refusal or no upload'
        $failures++
    }

    # Get-DllClosure returns a dictionary; @() would count it as one DLL and refuse every self-contained helper.
    $total++
    if ($package.Contains('@(Get-DllClosure') -or -not $package.Contains('if ((Get-DllClosure $stagedHelper')) {
        Write-Host '  FAIL packaging scripts: the update helper dependency count'
        $failures++
    }

    # Imports resolve in the release before the toolchain, whose FFmpeg shares the DLL names.
    $total++
    if (-not (Get-Content -Raw -LiteralPath $ReleaseCheck).Contains('Get-DllClosure $exe (@($Base) + $dllDirs)')) {
        Write-Host '  FAIL release check: the DLL resolution order'
        $failures++
    }

    # Both platforms' artifacts: the release needs the AppImage the updater downloads, built by the Linux scripts.
    $total++
    $linuxRelease = Get-Content -Raw -LiteralPath (Join-Path $Root 'tools\package-release-linux.sh')
    $linuxPackage = Get-Content -Raw -LiteralPath (Join-Path $Root 'tools\package-linux.sh')
    $updateConfig = Get-Content -Raw -LiteralPath (Join-Path $Root 'launcher\update_config.cpp')
    if (-not $helpers.Contains('-x86_64.AppImage') -or -not $release.Contains('Get-LinuxReleaseName') -or
        -not $release.Contains('package-release-linux.sh') -or -not $linuxRelease.Contains('tools/package-linux.sh') -or
        -not $linuxPackage.Contains("printf 'CatherineFullBodyPC-v%s-x86_64.AppImage'") -or -not $linuxPackage.Contains('max_glibc=2.31') -or
        -not $updateConfig.Contains('"CatherineFullBodyPC-v" + core_version + "-x86_64.AppImage"') -or
        $linuxRelease -match 'gh release|git push|git tag|curl ') {
        Write-Host '  FAIL release scripts: the Linux AppImage name, its packaging flow or the glibc baseline'
        $failures++
    }

    # The release build gate, on fake Ninja builds that only echo their commands.
    foreach ($case in @{ Name = 'stamped'; Stamp = $true }, @{ Name = 'unstamped'; Stamp = $false }) {
        $total++
        $build = Join-Path $StageRoot "build-$($case.Name)"
        New-Item -ItemType Directory -Force (Join-Path $build 'bin') | Out-Null
        $helperFlag = if ($case.Stamp) { '--no-insert-timestamp' } else { '' }
        [IO.File]::WriteAllText((Join-Path $build 'CMakeCache.txt'), "CMAKE_BUILD_TYPE:STRING=Release`n")
        [IO.File]::WriteAllText((Join-Path $build 'build.ninja'),
            "rule link`n  command = cmd /c echo `$flags > `$out`n" +
            "build bin\trg-updater.exe: link`n  flags = $helperFlag`n" +
            "build bin\catherine_full_body.exe: link || bin\trg-updater.exe`n  flags = --no-insert-timestamp`n" +
            "build catherine_full_body: phony bin\catherine_full_body.exe`n")
        & ninja -C $build catherine_full_body | Out-Null
        $found = @(& { . (Join-Path $Root 'tools\_release.ps1'); Get-ReleaseBuildProblems $build })
        $expected = if ($case.Stamp) { $found.Count -eq 0 } else { $found.Count -eq 1 -and $found[0] -like '*--no-insert-timestamp*' }
        if (-not $expected) {
            Write-Host "  FAIL release build gate ($($case.Name)): $($found -join '; ')"
            $failures++
        }
    }

    # The PE protection check (Alienation's release_config_tests.ps1), on fake images.
    $code = [UInt32]0x60000020L
    $data = [UInt32]0xC0000040L
    $fakePe = Join-Path $StageRoot 'fake.exe'
    $asInvoker = '<requestedExecutionLevel level="asInvoker" uiAccess="false"/>'
    foreach ($case in @(
            @{ Name = 'ASLR, DEP and separate sections'; Dll = 0x8140; Flags = @($code, $data); Expect = $null },
            @{ Name = 'high-entropy ASLR off'; Dll = 0x8140; Flags = @($code, $data); HighEntropy = $true; Expect = 'high-entropy' },
            @{ Name = 'high-entropy ASLR on'; Dll = 0x8160; Flags = @($code, $data); HighEntropy = $true; Expect = $null },
            @{ Name = 'ASLR off'; Dll = 0x8100; Flags = @($code, $data); Expect = 'DYNAMIC_BASE' },
            @{ Name = 'DEP off'; Dll = 0x8040; Flags = @($code, $data); Expect = 'NX_COMPAT' },
            @{ Name = 'writable executable section'; Dll = 0x8140; Flags = @($code, [UInt32]0xE0000020L); Expect = '\.s1 is writable and executable' },
            @{ Name = 'console program'; Dll = 0x8140; Flags = @($code, $data); Subsystem = 3; Expect = 'not a Windows GUI program' },
            @{ Name = 'asInvoker'; Dll = 0x8140; Flags = @($code, $data); Manifest = $asInvoker; AsInvoker = $true; Expect = $null },
            @{ Name = 'another execution level'; Dll = 0x8140; Flags = @($code, $data); AsInvoker = $true
               Manifest = '<requestedExecutionLevel level="requireAdministrator" uiAccess="false"/>'; Expect = 'asInvoker' },
            @{ Name = 'no execution level'; Dll = 0x8140; Flags = @($code, $data); AsInvoker = $true; Expect = 'asInvoker' })) {
        $total++
        $subsystem = if ($case.Subsystem) { $case.Subsystem } else { 2 }
        New-FakePe $fakePe $case.Dll $case.Flags $subsystem "$($case.Manifest)"
        $found = @(& { . (Join-Path $Root 'tools\_release.ps1')
            Get-PeProtectionProblems $fakePe -RequireHighEntropy:([bool]$case.HighEntropy) -RequireAsInvoker:([bool]$case.AsInvoker) })
        $expected = if ($case.Expect) { $found.Count -eq 1 -and $found[0] -match $case.Expect } else { $found.Count -eq 0 }
        if (-not $expected) {
            Write-Host "  FAIL PE protection check ($($case.Name)): $($found -join '; ')"
            $failures++
        }
    }

    # No developer marker in what the program and launcher are built from.
    $total++
    $sources = foreach ($folder in 'src', 'launcher', 'gpu\shim', 'gpu\shadps4', 'localization') {
        $path = Join-Path $Root $folder
        if (Test-Path -LiteralPath $path) { Get-ChildItem -LiteralPath $path -Recurse -File -Include '*.c', '*.cpp', '*.h', '*.hpp', '*.inc', '*.rc', '*.tsv' }
    }
    $marked = @($sources | Select-String -SimpleMatch 'DEBUG_SAULO' -List)
    if ($marked.Count) {
        Write-Host "  FAIL DEBUG_SAULO in the sources: $(($marked | ForEach-Object Filename) -join ', ')"
        $failures++
    }
} finally {
    Remove-TestTempDirectory $fixture
}
Write-Host "$total release check cases, $failures failures"
if ($failures) { exit 1 }
exit 0
