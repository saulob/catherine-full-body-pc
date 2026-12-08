<#
.SYNOPSIS
  Checks a Windows release: only the files the program needs, no game files, packages, player data, logs, debug output,
  developer paths or secrets. Reads only; exits 1 and lists the problems when the release is not clean.
.DESCRIPTION
  -Folder checks a staged release folder. -Zip checks the ZIP itself: its name, the entry names, the .sha256 file beside
  it, and an extraction into an isolated temporary folder, which gets the same check as a staged folder.
  Binary checks (imports, PE protections and debug metadata, the version resource) need the MSYS2 CLANG64
  llvm-objdump; -SkipBinaryChecks is for placeholder files (tests\release_check_tests.ps1).
.EXAMPLE
  .\tools\check-release-folder.ps1 -Folder dist\CatherineFullBodyPC-v0.1.0-windows-x64
  .\tools\check-release-folder.ps1 -Zip dist\CatherineFullBodyPC-v0.1.0-windows-x64.zip
#>
[CmdletBinding(DefaultParameterSetName = 'Folder')]
param(
    [Parameter(Mandatory, ParameterSetName = 'Folder')][string]$Folder,
    [Parameter(Mandatory, ParameterSetName = 'Zip')][string]$Zip,
    [switch]$SkipBinaryChecks
)

. (Join-Path $PSScriptRoot '_common.ps1')
. (Join-Path $PSScriptRoot '_release.ps1')

$root = $script:RepoRoot
$RootFiles = @($script:ReleaseExe, $script:UpdaterHelper, 'README.txt', 'LICENSE.txt')
$UpdaterRequired = @(Get-UpdaterRequiredFiles $root)
$AssetFiles = @('assets\launcher\header-art.png', 'assets\launcher\sponsor-heart.png')
$RequiredLicenses = @('licenses\MSYS2-PACKAGES.txt', 'licenses\THIRD-PARTY-LICENSES.txt', 'licenses\THIRD-PARTY.md',
    'licenses\ffmpeg\LICENSE.md', 'licenses\ffmpeg\COPYING.LGPLv2.1', 'licenses\ffmpeg\BUILD.txt',
    'licenses\Gamepad-Asset-Pack\LICENSE-Gamepad-Asset-Pack.txt')
# The LGPL FFmpeg of gpu\ffmpeg.txt: exactly these libraries, each required; MSYS2's GPL FFmpeg brings others.
$FFmpegDlls = @('avcodec', 'avutil', 'swscale')
$FFmpegDllPattern = [regex]'^(avcodec|avutil|swscale)-[0-9]+\.dll$'
$GplCodecPatterns = @('avformat-*', 'avfilter-*', 'avdevice-*', 'swresample-*', 'postproc-*', 'libx264*', 'libx265*',
    'xvidcore*', 'libfdk*', 'libmp3lame*', 'libopencore*', 'librav1e*', 'libSvtAv1*', 'libaom*', 'libdav1d*', 'libvpx*')
# The licence folders of what the program has compiled in from this repository.
$RequiredLicenseFolders = @('shadPS4', 'sirit', 'SPIRV-Headers', 'half', 'SMAA', 'DejaVu', 'NotoSans', 'NotoSansTC', 'imgui',
    'magic_enum', 'miniz', 'nanosvg', 'xbyak')
# Names that mean game data, a package, player data, caches, logs or build output.
$ForbiddenNames = @('game', 'user', 'user_data', 'logs', 'cache', 'build', 'prepared', 'extracted', 'image', 'trophy',
    'sce_sys', 'sce_module', 'online-instances', 'eboot.bin', 'param.sfo', 'cfb.ini', 'boot.bin', 'image.json',
    'imports.json', 'symbols', 'saves', 'savedata', 'settings', 'profiles', 'dist', 'node_modules', '.wrangler',
    'trophies', 'shader', 'gamecontrollerdb.txt', 'gpu_probe.pending', 'trg-updater.pending')
$ForbiddenPatterns = @('*.pkg', '*.pdb', '*.debug', '*.log', '*.dmp', '*.ini', '*.bin', '*.self', '*.sprx', '*.prx',
    '*.elf', '*.cpk', '*.sfo', '*.json', '*.spv', '*.pipeline_cache', '*.obj', '*.o', '*.a', '*.lib', '*.tmp', '*.bak',
    '*.sav', '*.py', '*.ps1', '*.sh', '*.js', '*.mjs', '*.toml', '*.c', '*.cpp', '*.h', '*.pyc', '*.orig', '*.rej', '*.rdc', '*~',
    '*.cfb-work', '*.cfb-old', '*.cfb-commit', '*.cfb-tmp', '*.psarc', '*.trp', '*.ilk', '*.key', '*.part', '*.appimage', 'vulkan-1.dll', 'VkLayer_*', 'renderdoc*', 'TracyClient*',
    'Thumbs.db', 'desktop.ini', '.git*', '.env*', '.dev.vars')
# Licence texts have names such as COPYING.LIB; the licences folder is still checked for everything else.
$LicenseTextPatterns = @('*.lib', '*.a', '*.o', '*.c', '*.h')
# File signatures of PS4 packages, SELF/ELF executables and CRI archives.
$ForbiddenMagic = @{ '7F434E54' = 'PS4 package'; '4F153D1D' = 'PS4 SELF'; '7F454C46' = 'ELF executable'; '43504B20' = 'CPK archive' }
# Shapes of values that must never ship; matched, never printed.
$SecretPatterns = @('CFB_DASHBOARD_TOKEN\s*=', 'ADMIN_TOKEN', 'CLOUDFLARE_API_TOKEN', 'CF_API_TOKEN', 'ghp_[A-Za-z0-9]{30,}',
    'github_pat_[A-Za-z0-9_]{30,}', 'gho_[A-Za-z0-9]{30,}', '-----BEGIN [A-Z ]*PRIVATE KEY-----', 'AKIA[0-9A-Z]{16}',
    'xox[baprs]-[A-Za-z0-9-]{10,}') | ForEach-Object { [regex]::new($_) }

$Latin1 = [Text.Encoding]::GetEncoding(28591)
$LocalText = New-Object System.Collections.Generic.List[string]
foreach ($path in @($root, $env:USERPROFILE)) {
    if ($path) { $LocalText.Add($path); $LocalText.Add($path.Replace('\', '/')) }
}
foreach ($word in @('VisualStudio', 'DEBUG_SAULO', 'referencias-ps4', 'build\cmake', 'build/cmake', 'ClaudeTemp')) {
    $LocalText.Add($word)
}
# Each needle as ASCII and as UTF-16LE, so a path the compiler stored as wide text is found too.
$LocalNeedles = foreach ($text in $LocalText) { $text; $Latin1.GetString([Text.Encoding]::Unicode.GetBytes($text)) }
$LocalPathRegexes = @('[A-Za-z]:[\\/]Users[\\/][^\\/\x00-\x1f"<>|*?]+', '[A-Za-z]:[\\/]msys64') |
    ForEach-Object { [regex]::new($_, 'IgnoreCase') }

$objdump = $null
$dllDirs = @()
if (-not $SkipBinaryChecks) {
    $tc = Resolve-Toolchain 'auto'
    $objdump = Join-Path $tc.Bin 'llvm-objdump.exe'
    $dllDirs = @($tc.Bin)
}

function Get-ShippedDlls([string]$Base) {
    $dlls = [ordered]@{}
    if ($SkipBinaryChecks) { return $dlls }
    $exe = Join-Path $Base $script:ReleaseExe
    if (Test-Path -LiteralPath $exe -PathType Leaf) { $dlls = Get-DllClosure $exe @($Base) $objdump }
    return $dlls
}

function Test-BinaryContent([string]$Base, $Problems) {
    $exe = Join-Path $Base $script:ReleaseExe
    if (-not (Test-Path -LiteralPath $exe -PathType Leaf)) { return }
    $shipped = Get-ShippedDlls $Base
    # The release's DLLs resolve first: MSYS2 has a GPL FFmpeg with the same names and far more dependencies.
    foreach ($name in (Get-DllClosure $exe (@($Base) + $dllDirs) $objdump).Keys) {
        if (-not $shipped.Contains($name)) { $Problems.Add("missing DLL: $name, needed by $script:ReleaseExe") }
    }
    # High-entropy ASLR stays off for the game: the PS4 address range it reserves must stay free.
    foreach ($problem in Get-PeProtectionProblems $exe -RequireAsInvoker) { $Problems.Add($problem) }
    foreach ($problem in Get-PeDebugMetadataProblems $exe) { $Problems.Add($problem) }
    $helper = Join-Path $Base $script:UpdaterHelper
    if (Test-Path -LiteralPath $helper -PathType Leaf) {
        foreach ($problem in Get-PeProtectionProblems $helper -RequireHighEntropy) { $Problems.Add($problem) }
        foreach ($problem in Get-PeDebugMetadataProblems $helper) { $Problems.Add($problem) }
        foreach ($name in (Get-DllClosure $helper $dllDirs $objdump).Keys) {
            $Problems.Add("$script:UpdaterHelper needs $name; the helper must not depend on a DLL of the release it replaces")
        }
    }
    $leaf = Split-Path $Base -Leaf
    if ($leaf -match "^$script:ReleasePrefix-v([0-9]+\.[0-9]+\.[0-9]+)-windows-x64$") {
        $expected = $Matches[1]
        $built = (Get-Item -LiteralPath $exe).VersionInfo.ProductVersion
        if ($built -ne $expected -and $built -ne "$expected.0") { $Problems.Add("$script:ReleaseExe is version $built, the folder name says $expected") }
    }
}

function Test-ReleaseFolder([string]$Dir) {
    $problems = New-Object System.Collections.Generic.List[string]
    if (-not (Test-Path -LiteralPath $Dir -PathType Container)) { throw "Not a folder: $Dir" }
    $base = (Resolve-Path -LiteralPath $Dir).Path.TrimEnd('\')
    # Nothing is read through a link: what it points to is not part of the release.
    if ((Get-Item -LiteralPath $base -Force).Attributes -band [IO.FileAttributes]::ReparsePoint) {
        $problems.Add("reparse point: $(Split-Path $base -Leaf)")
        return $problems
    }
    foreach ($item in Get-ChildItem -LiteralPath $base -Recurse -Force) {
        if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) { $problems.Add("reparse point: $($item.FullName.Substring($base.Length + 1))") }
    }
    if ($problems.Count) { return $problems }
    $dlls = Get-ShippedDlls $base
    if (-not $SkipBinaryChecks) { Test-BinaryContent $base $problems }
    foreach ($item in Get-ChildItem -LiteralPath $base -Recurse -Force) {
        $relative = $item.FullName.Substring($base.Length + 1)
        $parts = @($relative -split '\\')
        if ($ForbiddenNames -contains $item.Name) { $problems.Add("forbidden name: $relative") }
        foreach ($pattern in $ForbiddenPatterns) {
            if ($item.Name -like $pattern -and -not ($parts[0] -eq 'licenses' -and $LicenseTextPatterns -contains $pattern)) {
                $problems.Add("forbidden file type: $relative")
            }
        }
        if ($parts.Count -eq 1) {
            if ($item.PSIsContainer) {
                if ($item.Name -notin @('licenses', 'assets')) { $problems.Add("unexpected folder: $relative") }
            } elseif ($RootFiles -notcontains $item.Name -and -not $dlls.Contains($item.Name.ToLowerInvariant()) -and
                -not ($SkipBinaryChecks -and ($FFmpegDllPattern.IsMatch($item.Name) -or $UpdaterRequired -contains $item.Name))) {
                $problems.Add("unexpected file: $relative")
            }
        } elseif ($parts[0] -eq 'assets') {
            if ($item.PSIsContainer) {
                if ($relative -ne 'assets\launcher') { $problems.Add("unexpected folder: $relative") }
            } elseif ($AssetFiles -notcontains $relative) {
                $problems.Add("unexpected item: $relative")
            }
        } elseif ($parts[0] -ne 'licenses' -or $item.Name -like '*.exe' -or $item.Name -like '*.dll') {
            $problems.Add("unexpected item: $relative")
        }
        if ($item.PSIsContainer) { continue }
        $bytes = [IO.File]::ReadAllBytes($item.FullName)
        if ($bytes.Length -ge 4) {
            $magic = -join ($bytes[0..3] | ForEach-Object { $_.ToString('X2') })
            if ($ForbiddenMagic.ContainsKey($magic)) { $problems.Add("$($ForbiddenMagic[$magic]): $relative") }
        }
        $text = $Latin1.GetString($bytes)
        foreach ($needle in $LocalNeedles) {
            if ($text.IndexOf($needle, [StringComparison]::OrdinalIgnoreCase) -ge 0) {
                $problems.Add("local path or debug marker in $relative"); break
            }
        }
        $stripped = $text.Replace([string][char]0, '')
        foreach ($regex in $LocalPathRegexes) {
            if ($regex.IsMatch($stripped)) { $problems.Add("user or build machine path in file: $relative"); break }
        }
        foreach ($pattern in $SecretPatterns) {
            if ($pattern.IsMatch($text)) { $problems.Add("secret or token in file: $relative"); break }
        }
    }
    foreach ($item in Get-ChildItem -LiteralPath $base -Filter '*.dll' -File -Recurse) {
        foreach ($pattern in $GplCodecPatterns) {
            if ($item.Name -like $pattern) { $problems.Add("FFmpeg or codec library that is not part of the LGPL build: $($item.Name)") }
        }
        if ($FFmpegDllPattern.IsMatch($item.Name)) {
            $text = $Latin1.GetString([IO.File]::ReadAllBytes($item.FullName))
            if (-not $text.Contains('LGPL version 2.1 or later') -or $text.Contains('--enable-gpl') -or $text.Contains('--enable-nonfree')) {
                $problems.Add("not the LGPL FFmpeg of gpu\ffmpeg.txt: $($item.Name)")
            }
        }
    }
    foreach ($name in $FFmpegDlls) {
        if (-not (Get-ChildItem -LiteralPath $base -Filter "$name-*.dll" -File)) { $problems.Add("missing FFmpeg library: $name-*.dll") }
    }
    $ffmpegBuild = Join-Path $base 'licenses\ffmpeg\BUILD.txt'
    if ((Test-Path -LiteralPath $ffmpegBuild -PathType Leaf) -and (Get-Content -Raw -LiteralPath $ffmpegBuild) -match '--enable-(gpl|nonfree)') {
        $problems.Add('licenses\ffmpeg\BUILD.txt names a GPL or nonfree FFmpeg configuration')
    }
    foreach ($leaf in $RootFiles + $RequiredLicenses + $AssetFiles) {
        if (-not (Test-Path -LiteralPath (Join-Path $base $leaf) -PathType Leaf)) { $problems.Add("missing: $leaf") }
    }
    foreach ($required in $UpdaterRequired) {
        if (-not (Test-Path -LiteralPath (Join-Path $base ($required -replace '/', '\')) -PathType Leaf)) {
            $problems.Add("missing: $required (required by the launcher's update check)")
        }
    }
    foreach ($folder in $RequiredLicenseFolders) {
        if (-not (Get-ChildItem -LiteralPath (Join-Path $base "licenses\$folder") -File -ErrorAction SilentlyContinue)) { $problems.Add("missing licence: licenses\$folder") }
    }
    return $problems
}

function Test-ReleaseZip([string]$Path) {
    $problems = New-Object System.Collections.Generic.List[string]
    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) { throw "Not a file: $Path" }
    $file = (Resolve-Path -LiteralPath $Path).Path
    $leaf = Split-Path $file -Leaf
    $wrapper = if ($leaf -match "^($script:ReleasePrefix-v[0-9]+\.[0-9]+\.[0-9]+-windows-x64)\.zip$") { $Matches[1] } else { $null }
    if (-not $wrapper) { $problems.Add("unexpected ZIP name: $leaf"); return $problems }

    $checksum = "$file.sha256"
    if (-not (Test-Path -LiteralPath $checksum -PathType Leaf)) {
        $problems.Add("missing: $leaf.sha256")
    } else {
        $line = Get-Content -LiteralPath $checksum -TotalCount 1
        if ($line -match '^([0-9a-f]{64})  (.+)$') {
            $expected = $Matches[1]
            $named = $Matches[2]
            if ($named -ne $leaf) { $problems.Add("$leaf.sha256 names $named") }
            elseif ((Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash.ToLowerInvariant() -ne $expected) { $problems.Add("$leaf.sha256 does not match the ZIP") }
        } else {
            $problems.Add("$leaf.sha256 is not '<sha256>  <file name>'")
        }
    }

    Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
    $archive = [IO.Compression.ZipFile]::OpenRead($file)
    try { $entries = @($archive.Entries | ForEach-Object { $_.FullName }) } finally { $archive.Dispose() }
    foreach ($entry in $entries) {
        if ($entry -match '^[\\/]|\.\.|:|\\') { $problems.Add("unsafe ZIP entry: $entry") }
        elseif (-not $entry.StartsWith("$wrapper/")) { $problems.Add("ZIP entry outside ${wrapper}/: $entry") }
    }
    if ($problems.Count) { return $problems }

    $fixture = New-TestTempDirectory 'cfb-release-check' $root
    try {
        [IO.Compression.ZipFile]::ExtractToDirectory($file, $fixture.Path)
        foreach ($problem in Test-ReleaseFolder (Join-Path $fixture.Path $wrapper)) { $problems.Add($problem) }
    } finally {
        Remove-TestTempDirectory $fixture
    }
    return $problems
}

$target = if ($PSCmdlet.ParameterSetName -eq 'Zip') { $Zip } else { $Folder }
$problems = @(if ($PSCmdlet.ParameterSetName -eq 'Zip') { Test-ReleaseZip $Zip } else { Test-ReleaseFolder $Folder })
if ($problems.Count) {
    Write-Host ''
    Write-Host 'RELEASE CHECK FAILED' -ForegroundColor Red
    foreach ($problem in $problems) { Write-Host "  $problem" -ForegroundColor Red }
    exit 1
}
Write-Ok "Release is clean: $target"
