<#
.SYNOPSIS
  Prepares the complete release in dist\: CatherineFullBodyPC-v<version>-windows-x64.zip and
  CatherineFullBodyPC-v<version>-x86_64.AppImage, each with its .sha256, and a local VirusTotal checklist. Local only:
  nothing is published, tagged or uploaded, and neither the program nor the AppImage is started.
.DESCRIPTION
  Runs tools\package.ps1 (Release build, staging, release checks, ZIP and checksum), then tools/package-release-linux.sh
  through WSL (Release build, headless Linux suites, AppImage with the pinned runtime and appimagetool, extracted and
  checked), keeps the earlier artifacts of a platform that fails, checks that every artifact exists and that each checksum matches, and writes dist\<name>.virustotal.txt: the
  SHA-256 of each file to submit by hand. The version is CFB_PORT_VERSION in CMakeLists.txt, the only place it is
  written. The Linux side needs the WSL2 distribution UbuntuBuild (Ubuntu 20.04, the AppImage's glibc 2.31 baseline),
  provisioned once for all projects (ubuntu-build/docs/MIGRATION.md; check it with ub-doctor; docs/LINUX.md). The release
  is prepared only when both platforms succeed.
.PARAMETER Clean
  Clean Release builds.
.PARAMETER SkipBuild
  Package the existing Release builds.
.PARAMETER WslDistro
  The WSL distribution that builds the AppImage (default CFB_WSL_DISTRO, else UbuntuBuild).
.PARAMETER Jobs
  Maximum concurrent build jobs of the Linux build.
.EXAMPLE
  .\tools\package-release.ps1
#>
[CmdletBinding()]
param(
    [switch]$Clean,
    [switch]$SkipBuild,
    [string]$WslDistro = $env:CFB_WSL_DISTRO,
    [ValidateRange(1, 4)][int]$Jobs = 4
)

. (Join-Path $PSScriptRoot '_common.ps1')
. (Join-Path $PSScriptRoot '_release.ps1')

$root = $script:RepoRoot
$version = Get-CfbVersion $root
$name = Get-ReleaseName $version
$appImageName = Get-LinuxReleaseName $version
$dist = Join-Path $root 'dist'
$zip = Join-Path $dist "$name.zip"
$checksum = "$zip.sha256"
$exe = Join-Path $dist "$name\$script:ReleaseExe"
$helper = Join-Path $dist "$name\$script:UpdaterHelper"
$appImage = Join-Path $dist $appImageName
$appImageChecksum = "$appImage.sha256"
$checklist = Join-Path $dist "$name.virustotal.txt"

function Test-Checksum([string]$Artifact, [string]$Checksum) {
    $line = Get-Content -LiteralPath $Checksum -TotalCount 1
    $hash = (Get-FileHash -LiteralPath $Artifact -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($line -ne "$hash  $(Split-Path $Artifact -Leaf)") { return "$(Split-Path $Checksum -Leaf) does not match $(Split-Path $Artifact -Leaf)" }
    return $null
}

Write-Step "Catherine: Full Body PC $version - release (local only)"
$problems = New-Object System.Collections.Generic.List[string]

Write-Step 'Windows x64 ZIP (tools\package.ps1)'
$arguments = @()
if ($Clean) { $arguments += '-Clean' }
if ($SkipBuild) { $arguments += '-SkipBuild' }
& (Get-Process -Id $PID).Path -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'package.ps1') @arguments
if ($LASTEXITCODE -ne 0) {
    $problems.Add("Windows: tools\package.ps1 failed (exit $LASTEXITCODE)")
} else {
    foreach ($file in $zip, $checksum, $exe, $helper) {
        if (-not (Test-Path -LiteralPath $file -PathType Leaf)) { $problems.Add("Windows: missing $file") }
    }
    if (-not $problems.Count) {
        $problem = Test-Checksum $zip $checksum
        if ($problem) { $problems.Add("Windows: $problem") }
    }
}

if (-not $WslDistro) { $WslDistro = Find-LinuxBuildDistro }
Write-Step "Linux x86_64 AppImage (tools/package-release-linux.sh in WSL $WslDistro)"
$linuxProblem = $null
if (-not (Get-Command wsl.exe -ErrorAction SilentlyContinue)) {
    $linuxProblem = 'wsl.exe was not found: the AppImage is built in the WSL2 distribution UbuntuBuild (ubuntu-build/docs/MIGRATION.md, docs/LINUX.md).'
} elseif (-not $WslDistro) {
    $linuxProblem = 'No WSL distribution is the Ubuntu 20.04 build environment: UbuntuBuild is provisioned once for all projects (ubuntu-build/docs/MIGRATION.md; check it with ub-doctor; docs/LINUX.md), or name another with -WslDistro.'
} else {
    $probe = & wsl.exe -d $WslDistro --exec /bin/uname -sm 2>&1
    if ($LASTEXITCODE -ne 0 -or "$probe" -notmatch 'Linux x86_64') {
        $linuxProblem = "WSL distribution $WslDistro is not usable; UbuntuBuild is provisioned once for all projects (ubuntu-build/docs/MIGRATION.md; check it with ub-doctor), or name another with -WslDistro."
    } else {
        $repoWsl = (& wsl.exe -d $WslDistro --exec /usr/bin/wslpath -a -u $root | Out-String).Trim()
        $linuxArguments = @('--jobs', "$Jobs")
        if ($Clean) { $linuxArguments += '--clean' }
        if ($SkipBuild) { $linuxArguments += '--skip-build' }
        & wsl.exe -d $WslDistro --exec /bin/bash "$repoWsl/tools/package-release-linux.sh" @linuxArguments
        if ($LASTEXITCODE -ne 0) {
            $linuxProblem = "tools/package-release-linux.sh failed (exit $LASTEXITCODE). If it listed missing tools, check UbuntuBuild with ub-doctor: it is provisioned once for all projects (ubuntu-build/docs/MIGRATION.md)."
        }
    }
}
if ($linuxProblem) {
    $problems.Add("Linux: $linuxProblem")
} else {
    foreach ($file in $appImage, $appImageChecksum) {
        if (-not (Test-Path -LiteralPath $file -PathType Leaf)) { $problems.Add("Linux: missing $file") }
    }
    if (Test-Path -LiteralPath $appImageChecksum -PathType Leaf) {
        $problem = Test-Checksum $appImage $appImageChecksum
        if ($problem) { $problems.Add("Linux: $problem") }
    }
}

if ($problems.Count) {
    foreach ($problem in $problems) { Write-Host "  $problem" -ForegroundColor Red }
    Write-Host 'RELEASE NOT PREPARED' -ForegroundColor Red
    exit 1
}

$zipHash = (Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash.ToLowerInvariant()
$exeHash = (Get-FileHash -LiteralPath $exe -Algorithm SHA256).Hash.ToLowerInvariant()
$helperHash = (Get-FileHash -LiteralPath $helper -Algorithm SHA256).Hash.ToLowerInvariant()
$appImageHash = (Get-FileHash -LiteralPath $appImage -Algorithm SHA256).Hash.ToLowerInvariant()
$lines = @(
    "VirusTotal checklist for $name and $appImageName (submit by hand; this script uploads nothing)."
    ''
    "$name.zip"
    "  SHA-256: $zipHash"
    "$script:ReleaseExe (inside the ZIP)"
    "  SHA-256: $exeHash"
    "$script:UpdaterHelper (inside the ZIP)"
    "  SHA-256: $helperHash"
    $appImageName
    "  SHA-256: $appImageHash"
    ''
    'For each file: open https://www.virustotal.com, search the SHA-256 first, upload only if it is unknown, and record'
    'the date, the engine count and every detection beside the SHA-256 it belongs to. A result belongs to that SHA-256'
    'only. Any detection is investigated before the release is published (docs\RELEASE_SECURITY.md).'
)
# A checklist that already names these four files keeps the results recorded in it.
$recorded = if (Test-Path -LiteralPath $checklist -PathType Leaf) { Get-Content -Raw -LiteralPath $checklist } else { '' }
if (@($zipHash, $exeHash, $helperHash, $appImageHash | Where-Object { -not $recorded.Contains($_) }).Count) {
    $draft = "$checklist.$([guid]::NewGuid().ToString('N')).new"
    [IO.File]::WriteAllText($draft, (($lines -join "`r`n") + "`r`n"), (New-Object Text.UTF8Encoding $false))
    Move-Item -LiteralPath $draft -Destination $checklist -Force
}

Write-Host ''
Write-Host 'RELEASE PREPARED (nothing was published)' -ForegroundColor Green
Write-Host "  $zip"
Write-Host "  $checksum"
Write-Host "  $appImage"
Write-Host "  $appImageChecksum"
Write-Host "  $checklist"
exit 0
