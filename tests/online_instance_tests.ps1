<#
.SYNOPSIS
  Headless tests of tools\online-instance.ps1. Build resolution runs with -WhatIf; full runs replace Start-Process with
  a recorder, so no game or launcher is ever started. The game folders, the main user folder and the instance folders
  are a synthetic tree under the temporary folder (markers, boot image reports and small files only).
#>
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$repo = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$script = Join-Path $repo 'tools\online-instance.ps1'
$checks = 0
$failures = 0
function Check([bool]$Condition, [string]$What) {
    $script:checks++
    if (-not $Condition) {
        $script:failures++
        Write-Host "FAIL: $What"
    }
}

# The builds as launcher/game_profile.cpp defines them: key -> folder, label, eboot SHA-256.
$profiles = Get-Content -Raw -LiteralPath (Join-Path $repo 'launcher\game_profile.cpp')
$builds = [ordered]@{}
foreach ($m in [regex]::Matches($profiles, '\{"(CUSA\d+)", "[^"]+", "([\d.]+)", "([^"]+)",\s*"([0-9a-f]{64})",\s*[^,]+,\s*\w+,\s*"([^"]+)"')) {
    $builds["$($m.Groups[1].Value)-$($m.Groups[2].Value)"] = @{ Folder = $m.Groups[3].Value; Eboot = $m.Groups[4].Value; Label = $m.Groups[5].Value }
}
Check ($builds.Count -eq 3) "three supported builds read from game_profile.cpp ($($builds.Count))"

$temp = [IO.Path]::GetFullPath([IO.Path]::GetTempPath())
$tree = Join-Path $temp "cfb-online-instance-tests-$PID"
if ($tree.StartsWith($repo, [StringComparison]::OrdinalIgnoreCase) -or (Split-Path -Parent $tree).TrimEnd('\') -ne $temp.TrimEnd('\')) {
    throw "unsafe test folder $tree"
}
if (Test-Path -LiteralPath $tree) { Remove-Item -LiteralPath $tree -Recurse -Force }

function New-BuildTree([string]$Root) {
    $bin = Join-Path $Root 'build\cmake\clang64\bin'
    New-Item -ItemType Directory -Force $bin | Out-Null
    $executable = Join-Path $bin 'catherine_full_body.exe'
    [IO.File]::WriteAllBytes($executable, [byte[]]@())
    return $executable
}
function Prepare([string]$Folder, [string]$Scope, [string]$Eboot) {
    $app0 = Join-Path $tree "game\prepared\$Folder"
    $image = Join-Path $tree "build\image\$Folder"
    New-Item -ItemType Directory -Force $app0, $image | Out-Null
    [IO.File]::WriteAllText((Join-Path $app0 '.cfb_view.json'), "{`n  `"version`": `"x`",`n  `"scope`": `"$Scope`"`n}`n")
    [IO.File]::WriteAllBytes((Join-Path $image 'boot.bin'), [byte[]]@(1))
    [IO.File]::WriteAllText((Join-Path $image 'image.json'), "{`"title_id`": `"x`", `"eboot_sha256`": `"$Eboot`"}")
}
$exe = New-BuildTree $tree
Prepare $builds['CUSA14836-1.00'].Folder 'full' $builds['CUSA14836-1.00'].Eboot
Prepare $builds['CUSA15036-1.00'].Folder 'full' ('0' * 64)
Prepare $builds['CUSA15036-1.01'].Folder 'core' $builds['CUSA15036-1.01'].Eboot

# The player's own folder: settings, saves, identity, trophies and reports that an instance must never take or change.
$main = Join-Path $tree 'main-user'
New-Item -ItemType Directory -Force (Join-Path $main 'savedata\1\CUSA14836'), (Join-Path $main 'trophy') | Out-Null
Set-Content -LiteralPath (Join-Path $main 'cfb.ini') -Value "frame_rate=60`nenable_dlc_content=1`nonline_name=Main" -Encoding UTF8
Set-Content -LiteralPath (Join-Path $main 'savedata\1\CUSA14836\data0000.bin') -Value 'save' -Encoding UTF8
Set-Content -LiteralPath (Join-Path $main 'online_identity.ini') -Value 'account=1' -Encoding UTF8
Set-Content -LiteralPath (Join-Path $main 'trophy\progress.dat') -Value 'trophy' -Encoding UTF8
Set-Content -LiteralPath (Join-Path $main 'bug_report_pending.json') -Value '{}' -Encoding UTF8
$instances = Join-Path $tree 'instances'

function Snapshot([string]$Path) {
    Get-ChildItem -LiteralPath $Path -Recurse -File | ForEach-Object { "$($_.FullName)|$($_.Length)|$($_.LastWriteTimeUtc.Ticks)" }
}
$watched = 'PATH', 'CFB_ONLINE', 'CFB_ONLINE_NAME', 'CFB_GAME_BUILD', 'CFB_INSTANCE', 'CFB_ONLINE_SERVICE_URL'
function Environment { ($watched | ForEach-Object { "$_=$([Environment]::GetEnvironmentVariable($_, 'Process'))" }) -join "`n" }

# The script's Start-Process, recorded: the program, its arguments and the instance variables it would inherit.
$global:Launches = @()
function Start-Process {
    param([string]$FilePath, [object[]]$ArgumentList, [string]$WorkingDirectory)
    $variables = @{}
    foreach ($name in $watched) { $variables[$name] = [Environment]::GetEnvironmentVariable($name, 'Process') }
    $global:Launches += , @{ File = $FilePath; Arguments = @($ArgumentList); Directory = $WorkingDirectory; Env = $variables }
}

function Run([hashtable]$Arguments, [switch]$WhatIf, [string]$Executable = $exe) {
    $global:LASTEXITCODE = 0
    $common = @{ Executable = $Executable; CopyFrom = $main; InstanceRoot = $instances }
    $lines = if ($WhatIf) { & $script @Arguments @common -WhatIf 6>&1 2>&1 } else { & $script @Arguments @common 6>&1 2>&1 }
    return @{ Text = ($lines | ForEach-Object { "$_" }) -join "`n"; Code = $global:LASTEXITCODE }
}
function Line([string]$Text, [string]$Label) {
    $match = [regex]::Match($Text, "(?m)^\s*$([regex]::Escape($Label)):\s*(.+?)\s*$")
    if ($match.Success) { return $match.Groups[1].Value }
    return ''
}

$repoInstanceBefore = Test-Path -LiteralPath (Join-Path $repo 'user\test-client-a')
$mainBefore = Snapshot $main
$gameBefore = Snapshot (Join-Path $tree 'game')
$environment = Environment
$userEnvironment = [Environment]::GetEnvironmentVariable('CFB_GAME_BUILD', 'User')

# The script's build table is launcher/game_profile.cpp's.
$scriptText = Get-Content -Raw -LiteralPath $script
foreach ($key in $builds.Keys) {
    Check ($scriptText.Contains("'$key' = @{ Folder = '$($builds[$key].Folder)'; Label = '$($builds[$key].Label)'")) "$key folder and label in the script"
    Check ($scriptText.Contains("Eboot = '$($builds[$key].Eboot)'")) "$key fingerprint in the script"
}

# Build selection: a prepared build with its own eboot, never a folder name alone.
$usa = Run @{ Name = 'a'; Build = 'CUSA14836-1.00' } -WhatIf
Check ($usa.Code -eq 0 -and (Line $usa.Text 'Game build') -eq 'CUSA14836 1.00 USA') "USA resolves: $($usa.Text)"
Check ((Line $usa.Text 'Game root') -eq (Join-Path $tree 'game\prepared\CUSA14836-1.00')) 'USA root'
$wrongEboot = Run @{ Name = 'b'; Build = 'CUSA15036-1.00' } -WhatIf
Check ($wrongEboot.Code -eq 1 -and $wrongEboot.Text -match 'built from another eboot\.bin' -and -not (Line $wrongEboot.Text 'Game root')) "another eboot refused: $($wrongEboot.Text)"
$core = Run @{ Name = 'b'; Build = 'CUSA15036-1.01' } -WhatIf
Check ($core.Code -eq 1 -and $core.Text -match 'Build CUSA15036-1\.01 is not prepared\.') 'a core-only folder refused'
Remove-Item -LiteralPath (Join-Path $tree 'build\image\CUSA15036-1.00\image.json')
$noReport = Run @{ Name = 'b'; Build = 'CUSA15036-1.00' } -WhatIf
Check ($noReport.Code -eq 1 -and $noReport.Text -match 'is not prepared') 'a folder without its boot image report refused'
$unknown = Run @{ Name = 'b'; Build = 'CUSA99999-1.00' } -WhatIf
Check ($unknown.Code -eq 1 -and $unknown.Text -match 'Unknown build CUSA99999-1\.00') 'unknown key refused'
$unpinned = Run @{ Name = 'a' } -WhatIf
Check ($unpinned.Code -eq 0 -and (Line $unpinned.Text 'Game build') -like 'the active build*') 'no -Build keeps the active build'
$missingExe = Run @{ Name = 'a'; Build = 'CUSA14836-1.00' } -WhatIf -Executable (Join-Path $tree 'none\catherine_full_body.exe')
Check ($missingExe.Code -eq 1 -and $missingExe.Text -match 'Not built yet') 'missing executable refused'

# Instance names: letters, digits and '-', 1 to 16; nothing else reaches a folder name.
foreach ($bad in 'a b', '..', 'a\b', 'a/b', '', ('x' * 17), 'é') {
    $refused = $false
    try { & $script -Name $bad -Executable $exe -InstanceRoot $instances -WhatIf 6>&1 2>&1 | Out-Null } catch { $refused = $true }
    Check $refused "name '$bad' refused"
}
Check (-not (Test-Path -LiteralPath $instances)) '-WhatIf and refused runs create no instance folder'

# The two commands of docs/ONLINE.md, with the launch recorded instead of made.
$a = Run @{ Name = 'a'; ForceOnline = $true; OnlineName = 'SauloA'; Build = 'CUSA14836-1.00' }
$b = Run @{ Name = 'b'; ForceOnline = $true; OnlineName = 'SauloB'; Build = 'CUSA14836-1.00' }
Check ($a.Code -eq 0 -and $b.Code -eq 0 -and $global:Launches.Count -eq 2) "both instances launched once: $($a.Text) $($b.Text)"
$userA = Join-Path $instances 'user\test-client-a'
$userB = Join-Path $instances 'user\test-client-b'
$logsA = Join-Path $instances 'build\logs\test-client-a'
$logsB = Join-Path $instances 'build\logs\test-client-b'
Check ((Line $a.Text 'user folder') -eq $userA -and (Line $b.Text 'user folder') -eq $userB) 'separate user folders'
Check ((Line $a.Text 'logs') -eq $logsA -and (Line $b.Text 'logs') -eq $logsB -and (Test-Path $logsA) -and (Test-Path $logsB)) 'separate log folders'
if ($global:Launches.Count -eq 2) {
    $la = $global:Launches[0]
    $lb = $global:Launches[1]
    Check ($la.File -eq $exe -and $la.Directory -eq (Split-Path -Parent $exe)) 'the existing executable, from its own folder'
    Check (($la.Arguments -join ' ') -eq "--user `"$userA`" --logs `"$logsA`" --launcher") "A arguments: $($la.Arguments -join ' ')"
    Check (($lb.Arguments -join ' ') -eq "--user `"$userB`" --logs `"$logsB`" --launcher") 'B arguments'
    Check (-not $la.Env['CFB_ONLINE'] -and $la.Env['CFB_ONLINE_NAME'] -eq 'SauloA' -and $la.Env['CFB_GAME_BUILD'] -eq 'CUSA14836-1.00' -and
           $la.Env['CFB_INSTANCE'] -eq 'a') 'A environment'
    Check ($lb.Env['CFB_ONLINE_NAME'] -eq 'SauloB' -and $lb.Env['CFB_INSTANCE'] -eq 'b') 'B environment'
    Check (-not $la.Env['CFB_ONLINE_SERVICE_URL'] -and (Line $a.Text 'Online service') -eq 'production') 'the production service, never set by the script'
}
# First start: the player's settings (Frame rate, DLC) and saves, never the identity, trophies or reports.
foreach ($user in $userA, $userB) {
    $seeded = Get-Content -Raw -LiteralPath (Join-Path $user 'cfb.ini')
    Check ($seeded -match 'frame_rate=60' -and $seeded -match 'enable_dlc_content=1' -and $seeded -match 'online_name=Main') "$user settings seeded"
    Check (([regex]::Matches($seeded, '(?m)^online_enabled = 1\r?$')).Count -eq 1) "$user -ForceOnline saved Online play on in its own cfb.ini"
    Check (Test-Path -LiteralPath (Join-Path $user 'savedata\1\CUSA14836\data0000.bin')) "$user saves seeded"
    foreach ($private in 'online_identity.ini', 'trophy', 'bug_report_pending.json') {
        Check (-not (Test-Path -LiteralPath (Join-Path $user $private))) "$user has no copy of $private"
    }
}

# A second start of A keeps A's own files: nothing copied again, nothing reset.
Set-Content -LiteralPath (Join-Path $userA 'cfb.ini') -Value 'frame_rate=60 changed by A' -Encoding UTF8
Set-Content -LiteralPath (Join-Path $userA 'online_identity.ini') -Value 'account=A' -Encoding UTF8
Remove-Item -LiteralPath (Join-Path $userA 'savedata\1\CUSA14836\data0000.bin')
$again = Run @{ Name = 'a'; Build = 'CUSA14836-1.00' }
Check ($again.Code -eq 0 -and $again.Text -notmatch 'New instance folder') 'A reused'
Check ((Get-Content -Raw -LiteralPath (Join-Path $userA 'cfb.ini')) -match 'changed by A') 'A settings kept'
Check ((Get-Content -Raw -LiteralPath (Join-Path $userA 'online_identity.ini')) -match 'account=A') 'A identity kept'
Check (-not (Test-Path -LiteralPath (Join-Path $userA 'savedata\1\CUSA14836\data0000.bin'))) 'A saves not copied again'
Check (-not (Test-Path -LiteralPath (Join-Path $userB 'online_identity.ini'))) 'B never shares A identity'
# Without -ForceOnline the instance's own switch decides, even when the calling shell set CFB_ONLINE.
$env:CFB_ONLINE = '1'
$env:CFB_ONLINE_SERVICE_URL = 'http://127.0.0.1:9'
$own = Run @{ Name = 'a'; Build = 'CUSA14836-1.00' }
$last = $global:Launches[$global:Launches.Count - 1]
Check (-not $last.Env['CFB_ONLINE'] -and -not $last.Env['CFB_ONLINE_NAME']) 'own switch, own name'
Check ((Get-Content -Raw -LiteralPath (Join-Path $userA 'cfb.ini')) -notmatch 'online_enabled') 'without -ForceOnline the settings file is not changed'
# Turned off in the launcher, -ForceOnline turns it on again in that file only; every other line, comment and the BOM stay.
$offText = "# comment`r`nonline_enabled = 0`r`nframe_rate = 60`r`n#online_enabled = 0`r`nonline_enabled=off`r`ncustom = x`r`n"
[IO.File]::WriteAllText((Join-Path $userA 'cfb.ini'), $offText, [Text.UTF8Encoding]::new($true))
$bBefore = [IO.File]::ReadAllBytes((Join-Path $userB 'cfb.ini'))
$forced = Run @{ Name = 'a'; ForceOnline = $true; Build = 'CUSA14836-1.00' }
$forcedLast = $global:Launches[$global:Launches.Count - 1]
$bytes = [IO.File]::ReadAllBytes((Join-Path $userA 'cfb.ini'))
$text = [Text.Encoding]::UTF8.GetString($bytes, 3, $bytes.Length - 3)
Check ($forced.Code -eq 0 -and -not $forcedLast.Env['CFB_ONLINE']) 'forced again: started without CFB_ONLINE'
Check ($bytes[0] -eq 0xEF -and $text -eq "# comment`r`nonline_enabled = 1`r`nframe_rate = 60`r`n#online_enabled = 0`r`nonline_enabled = 1`r`ncustom = x`r`n") "only the active online_enabled lines changed: $text"
Check ((Compare-Object $bBefore ([IO.File]::ReadAllBytes((Join-Path $userB 'cfb.ini'))) | Measure-Object).Count -eq 0) "another instance's settings untouched"
[IO.File]::WriteAllText((Join-Path $userA 'cfb.ini'), "online_enabled = 0`n", [Text.UTF8Encoding]::new($false))
$whatIf = Run @{ Name = 'a'; ForceOnline = $true } -WhatIf
Check ($whatIf.Code -eq 0 -and (Get-Content -Raw -LiteralPath (Join-Path $userA 'cfb.ini')) -eq "online_enabled = 0`n") '-WhatIf writes nothing'
Check ((Get-Content -Raw -LiteralPath $script) -notmatch 'MatchCode|CFB_MATCH_CODE') 'no match code parameter or variable'
Check ((Line $own.Text 'Online service') -eq 'CFB_ONLINE_SERVICE_URL override http://127.0.0.1:9' -and $last.Env['CFB_ONLINE_SERVICE_URL'] -eq 'http://127.0.0.1:9') 'development override shown and kept'
Check ($env:CFB_ONLINE -eq '1' -and $env:CFB_ONLINE_SERVICE_URL -eq 'http://127.0.0.1:9') "the caller's variables left as they were"
Remove-Item Env:CFB_ONLINE, Env:CFB_ONLINE_SERVICE_URL

# The player's own folder, the game folders and every environment as they were.
Check ((Compare-Object @($mainBefore) @(Snapshot $main) | Measure-Object).Count -eq 0) 'main user folder unchanged'
Check ((Compare-Object @($gameBefore) @(Snapshot (Join-Path $tree 'game')) | Measure-Object).Count -eq 0) 'prepared game folders unchanged'
Check ((Environment) -eq $environment) 'process environment restored'
Check ([Environment]::GetEnvironmentVariable('CFB_GAME_BUILD', 'User') -eq $userEnvironment) 'user environment untouched'
Check ((Test-Path -LiteralPath (Join-Path $repo 'user\test-client-a')) -eq $repoInstanceBefore) 'the repository user folder is never used by these tests'

foreach ($file in $script, $PSCommandPath) {
    $errors = $null
    [System.Management.Automation.Language.Parser]::ParseFile($file, [ref]$null, [ref]$errors) | Out-Null
    Check ($errors.Count -eq 0) "$file parses"
}

if ((Split-Path -Parent $tree).TrimEnd('\') -eq $temp.TrimEnd('\') -and (Split-Path -Leaf $tree) -like 'cfb-online-instance-tests-*') {
    Remove-Item -LiteralPath $tree -Recurse -Force
}
Write-Host "online instance tests: $checks checks, $failures failures"
exit ([int]($failures -gt 0))
