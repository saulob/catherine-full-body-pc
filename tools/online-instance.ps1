<#
.SYNOPSIS
  Starts one isolated test instance of the game for online testing on a single PC: its own user folder (settings,
  saves, caches, online identity), its own log folder and, with -Build, its own game build, on the cfb-online service.
.DESCRIPTION
  Instance "a" uses user\test-client-a and build\logs\test-client-a, instance "b" the same with "b", and so on. The first
  start copies cfb.ini and the saves from the main user folder (-CopyFrom) so both instances can play right away with the
  same Frame rate and Enable DLC Content; later starts keep the instance's own files. Each instance makes its own online
  identity on first use, and the second one to bind gets another UDP port automatically (the game's port 3658 is taken by
  the first).
  -Build pins the instance to one prepared build (CFB_GAME_BUILD for this instance only): its launcher and game use that
  build whatever another instance or the normal launcher activates, and its package selection is off. The prepared
  folders are shared and never copied. Without -Build the instance uses the active build, as the normal launcher does.
  Runs the launcher; Online play is the instance's own switch. -ForceOnline turns it on in the instance's cfb.ini before
  the start (only that file, other lines kept), so the launcher can still turn it off; CFB_ONLINE is never passed on.
  Nothing here is used by normal play, and the environment of the calling shell is left as it was.
.EXAMPLE
  tools\online-instance.ps1 -Name a -ForceOnline -OnlineName SauloA -Build CUSA14836-1.00     # terminal 1
  tools\online-instance.ps1 -Name b -ForceOnline -OnlineName SauloB -Build CUSA14836-1.00     # terminal 2
#>
[CmdletBinding(SupportsShouldProcess = $true)]
param(
    [Parameter(Mandatory = $true)][ValidatePattern('^[A-Za-z0-9-]{1,16}$')][string]$Name,
    [string]$Build = '',
    [string]$OnlineName = '',
    [string]$CopyFrom = '',
    [string]$Executable = '',
    [switch]$ForceOnline,
    # Where user\test-client-<Name> and build\logs\test-client-<Name> are made: the repository, or a test's own folder.
    [string]$InstanceRoot = ''
)

. (Join-Path $PSScriptRoot '_common.ps1')

# Build key (title ID-profile version) -> prepared folder, label and the finished eboot.bin's SHA-256;
# launcher/game_profile.cpp is the source, and tests/online_instance_tests.ps1 checks this table against it.
$GameBuilds = [ordered]@{
    'CUSA14836-1.00' = @{ Folder = 'CUSA14836-1.00'; Label = 'CUSA14836 1.00 USA'
                          Eboot = '715325ea0a2adec640fa65bab0138de01a11b5bb85d552aba0f3d722eeacf96d' }
    'CUSA15036-1.00' = @{ Folder = 'CUSA15036-1.00'; Label = 'CUSA15036 1.00 EU'
                          Eboot = 'c60bf0f29d5000f385c4cc53c43173c1d80d496e1794bd6b7e2b3f668a328942' }
    'CUSA15036-1.01' = @{ Folder = 'CUSA15036-1.01'; Label = 'CUSA15036 1.01 EU (SDK 5.05 backport)'
                          Eboot = '77082df94e4ee69650a7d456c41fb26307f1d76927698158c8e8bc01de99bef0' }
}

# The executable's game folders, as launcher/paths.cpp finds them: the repository's for a build-tree executable.
function Get-GameRoots([string]$ExecutablePath) {
    $bin = Split-Path -Parent $ExecutablePath
    $cmake = Split-Path -Parent (Split-Path -Parent $bin)
    $buildDir = Split-Path -Parent $cmake
    if ((Split-Path -Leaf $bin) -eq 'bin' -and (Split-Path -Leaf $cmake) -eq 'cmake' -and (Split-Path -Leaf $buildDir) -eq 'build') {
        $root = Split-Path -Parent $buildDir
        return @{ Prepared = Join-Path $root 'game\prepared'; Image = Join-Path $buildDir 'image' }
    }
    return @{ Prepared = Join-Path $bin 'game\prepared'; Image = Join-Path $bin 'game\image' }
}

# The complete prepared folder of a build key, its boot image built from that build's eboot.bin; stops otherwise.
function Resolve-GameBuild([string]$Key, [hashtable]$Roots) {
    if (-not $GameBuilds.Contains($Key)) { Stop-Tool "Unknown build $Key. Builds: $($GameBuilds.Keys -join ', ')" }
    $entry = $GameBuilds[$Key]
    $app0 = Join-Path $Roots.Prepared $entry.Folder
    $marker = Join-Path $app0 '.cfb_view.json'
    $report = Join-Path $Roots.Image "$($entry.Folder)\image.json"
    $scope = ''
    if (Test-Path -LiteralPath $marker) {
        $scopeField = (Get-Content -Raw -LiteralPath $marker | ConvertFrom-Json).PSObject.Properties['scope']
        if ($scopeField) { $scope = $scopeField.Value }
    }
    if ($scope -ne 'full' -or -not (Test-Path -LiteralPath (Join-Path $Roots.Image "$($entry.Folder)\boot.bin")) -or
        -not (Test-Path -LiteralPath $report)) {
        Stop-Tool "Build $Key is not prepared."
    }
    $eboot = (Get-Content -Raw -LiteralPath $report | ConvertFrom-Json).PSObject.Properties['eboot_sha256']
    if (-not $eboot -or $eboot.Value -ne $entry.Eboot) { Stop-Tool "Build $Key`: the boot image was built from another eboot.bin." }
    return @{ Key = $Key; Label = $entry.Label; App0 = $app0 }
}

if (-not $Executable) { $Executable = Join-Path $script:RepoRoot 'build\cmake\clang64\bin\catherine_full_body.exe' }
if (-not (Test-Path -LiteralPath $Executable)) { Stop-Tool "Not built yet: $Executable" }
if (-not $CopyFrom) { $CopyFrom = Join-Path $script:RepoRoot 'user' }
$pinned = if ($Build) { Resolve-GameBuild $Build (Get-GameRoots $Executable) } else { $null }

if (-not $InstanceRoot) { $InstanceRoot = $script:RepoRoot }
$user = Join-Path $InstanceRoot "user\test-client-$Name"
$logs = Join-Path $InstanceRoot "build\logs\test-client-$Name"
if (-not (Test-Path -LiteralPath $user)) {
    if ($PSCmdlet.ShouldProcess($user, 'Create the instance folder')) {
        New-Item -ItemType Directory -Force $user | Out-Null
        $settings = Join-Path $CopyFrom 'cfb.ini'
        if (Test-Path -LiteralPath $settings) { Copy-Item -LiteralPath $settings -Destination $user }
        $saves = Join-Path $CopyFrom 'savedata'
        if (Test-Path -LiteralPath $saves) { Copy-Item -LiteralPath $saves -Destination $user -Recurse }
        Write-Ok "New instance folder $user (settings and saves copied from $CopyFrom)"
    }
}
if ($PSCmdlet.ShouldProcess($logs, 'Create the log folder')) { New-Item -ItemType Directory -Force $logs | Out-Null }

# -ForceOnline saves Online play on in this instance's own cfb.ini, every other line kept as it was: the instance starts
# online and its launcher can still turn it off.
function Set-OnlinePlayOn([string]$Settings) {
    $text = ''
    $bom = $false
    if (Test-Path -LiteralPath $Settings) {
        $bytes = [IO.File]::ReadAllBytes($Settings)
        $bom = $bytes.Length -ge 3 -and $bytes[0] -eq 0xEF -and $bytes[1] -eq 0xBB -and $bytes[2] -eq 0xBF
        $skip = if ($bom) { 3 } else { 0 }
        $text = [Text.UTF8Encoding]::new($false).GetString($bytes, $skip, $bytes.Length - $skip)
    }
    # Every active line: the settings reader keeps the last one.
    $active = '(?m)^[ \t]*online_enabled[ \t]*=[^\r\n]*'
    if ([regex]::IsMatch($text, $active)) {
        $text = [regex]::Replace($text, $active, 'online_enabled = 1')
    } else {
        $newline = if ($text.Contains("`r`n") -or -not $text) { "`r`n" } else { "`n" }
        if ($text -and -not $text.EndsWith("`n")) { $text += $newline }
        $text += "online_enabled = 1$newline"
    }
    [IO.File]::WriteAllText($Settings, $text, [Text.UTF8Encoding]::new($bom))
}
$instanceSettings = Join-Path $user 'cfb.ini'
if ($ForceOnline -and $PSCmdlet.ShouldProcess($instanceSettings, 'Turn Online play on')) { Set-OnlinePlayOn $instanceSettings }

# Everything below is set for the started instance only, then put back as it was in this shell.
$instanceVariables = 'PATH', 'CFB_ONLINE', 'CFB_ONLINE_NAME', 'CFB_GAME_BUILD', 'CFB_INSTANCE'
$previous = @{}
foreach ($variable in $instanceVariables) { $previous[$variable] = [Environment]::GetEnvironmentVariable($variable, 'Process') }
try {
    # Online play is the instance's cfb.ini (above): an inherited CFB_ONLINE never reaches it.
    Remove-Item Env:CFB_ONLINE -ErrorAction SilentlyContinue
    # Without -OnlineName the instance uses the Online name of its own launcher page.
    if ($OnlineName) { $env:CFB_ONLINE_NAME = $OnlineName } else { Remove-Item Env:CFB_ONLINE_NAME -ErrorAction SilentlyContinue }
    if ($pinned) { $env:CFB_GAME_BUILD = $pinned.Key } else { Remove-Item Env:CFB_GAME_BUILD -ErrorAction SilentlyContinue }
    $env:CFB_INSTANCE = $Name

    Write-Step "Online test instance $($Name.ToUpper())$(if ($OnlineName) { " as $OnlineName" })"
    # CFB_ONLINE_SERVICE_URL, set by the caller, is the developer override; the script never sets it.
    Write-Host "  Online service: $(if ($env:CFB_ONLINE_SERVICE_URL) { "CFB_ONLINE_SERVICE_URL override $env:CFB_ONLINE_SERVICE_URL" } else { 'production' })"
    Write-Host "  Online play: $(if ($ForceOnline) { "turned on in the instance's settings (its launcher can turn it off)" } else { "the instance's own setting" })"
    if ($pinned) {
        Write-Host "  Game build: $($pinned.Label)"
        Write-Host "  Game root: $($pinned.App0)"
    } else {
        Write-Host '  Game build: the active build (not pinned; use -Build to pin one)'
    }
    Write-Host "  user folder: $user"
    Write-Host "  logs:        $logs"
    # -WhatIf resolves and prints all of the above and starts nothing (tests/online_instance_tests.ps1).
    if ($PSCmdlet.ShouldProcess($Executable, "Start test instance $Name")) {
        # For a build older than the DLLs staged beside the executable.
        $tc = Resolve-Toolchain 'auto'
        $env:PATH = "$($tc.Bin);$env:PATH"
        Start-Process -FilePath $Executable -ArgumentList @('--user', "`"$user`"", '--logs', "`"$logs`"", '--launcher') -WorkingDirectory (Split-Path -Parent $Executable)
    }
} finally {
    foreach ($variable in $instanceVariables) { [Environment]::SetEnvironmentVariable($variable, $previous[$variable], 'Process') }
}
