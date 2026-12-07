<#
.SYNOPSIS
  Prepares the complete release in dist\: CatherineFullBodyPC-v<version>-windows-x64.zip, its .zip.sha256 and a local
  VirusTotal checklist. Local only: nothing is published, tagged or uploaded.
.DESCRIPTION
  Runs tools\package.ps1 (Release build, staging, release checks, ZIP and checksum), then checks that both artifacts
  exist and that the checksum matches, and writes dist\<name>.virustotal.txt: the SHA-256 of each file to submit by hand.
  The version is CFB_PORT_VERSION in CMakeLists.txt, the only place it is written. There is no Linux AppImage: Linux is
  not a supported platform of this release (README.md).
.PARAMETER Clean
  Clean Release build.
.PARAMETER SkipBuild
  Package the existing Release build.
.EXAMPLE
  .\tools\package-release.ps1
#>
[CmdletBinding()]
param(
    [switch]$Clean,
    [switch]$SkipBuild
)

. (Join-Path $PSScriptRoot '_common.ps1')
. (Join-Path $PSScriptRoot '_release.ps1')

$root = $script:RepoRoot
$version = Get-CfbVersion $root
$name = Get-ReleaseName $version
$dist = Join-Path $root 'dist'
$zip = Join-Path $dist "$name.zip"
$checksum = "$zip.sha256"
$exe = Join-Path $dist "$name\$script:ReleaseExe"
$helper = Join-Path $dist "$name\$script:UpdaterHelper"
$checklist = Join-Path $dist "$name.virustotal.txt"

Write-Step "Catherine: Full Body PC $version - release (local only)"
$arguments = @()
if ($Clean) { $arguments += '-Clean' }
if ($SkipBuild) { $arguments += '-SkipBuild' }
Remove-Item -LiteralPath $checklist -ErrorAction SilentlyContinue
& (Get-Process -Id $PID).Path -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'package.ps1') @arguments
if ($LASTEXITCODE -ne 0) {
    Write-Host ''
    Write-Host "RELEASE NOT PREPARED: tools\package.ps1 failed (exit $LASTEXITCODE)" -ForegroundColor Red
    exit 1
}

$problems = New-Object System.Collections.Generic.List[string]
foreach ($file in $zip, $checksum, $exe, $helper) {
    if (-not (Test-Path -LiteralPath $file -PathType Leaf)) { $problems.Add("missing: $file") }
}
if (-not $problems.Count) {
    $line = Get-Content -LiteralPath $checksum -TotalCount 1
    $zipHash = (Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($line -ne "$zipHash  $name.zip") { $problems.Add("$name.zip.sha256 does not match the ZIP") }
}
if ($problems.Count) {
    foreach ($problem in $problems) { Write-Host "  $problem" -ForegroundColor Red }
    Write-Host 'RELEASE NOT PREPARED' -ForegroundColor Red
    exit 1
}

$exeHash = (Get-FileHash -LiteralPath $exe -Algorithm SHA256).Hash.ToLowerInvariant()
$helperHash = (Get-FileHash -LiteralPath $helper -Algorithm SHA256).Hash.ToLowerInvariant()
$lines = @(
    "VirusTotal checklist for $name (submit by hand; this script uploads nothing)."
    ''
    "$name.zip"
    "  SHA-256: $zipHash"
    "$script:ReleaseExe (inside the ZIP)"
    "  SHA-256: $exeHash"
    "$script:UpdaterHelper (inside the ZIP)"
    "  SHA-256: $helperHash"
    ''
    'For each file: open https://www.virustotal.com, search the SHA-256 first, upload only if it is unknown, and record'
    'the date, the engine count and every detection beside the SHA-256 it belongs to. A result belongs to that SHA-256'
    'only. Any detection is investigated before the release is published (docs\RELEASE_SECURITY.md).'
)
[IO.File]::WriteAllText($checklist, (($lines -join "`r`n") + "`r`n"), (New-Object Text.UTF8Encoding $false))

Write-Host ''
Write-Host 'RELEASE PREPARED (nothing was published)' -ForegroundColor Green
Write-Host "  $zip"
Write-Host "  $checksum"
Write-Host "  $checklist"
Write-Host '  Linux AppImage: not applicable (Windows-only release)'
exit 0
