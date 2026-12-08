<#
.SYNOPSIS
  Checks that publishing a Windows release (tools\_release.ps1) never replaces a folder holding player files, a link or an
  invalid path, and keeps the earlier folder, ZIP and checksum whenever a step fails or the script is stopped.
  Synthetic releases in an isolated temporary folder only: nothing is built, launched or published.
#>
$ErrorActionPreference = 'Stop'
$Root = Split-Path $PSScriptRoot -Parent
. (Join-Path $Root 'tools\_release.ps1')
$PowerShell = (Get-Process -Id $PID).Path
Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem

$failures = 0
$checks = 0
function Check([bool]$Condition, [string]$Text) {
    $script:checks++
    if (-not $Condition) { $script:failures++; Write-Host "FAIL $Text" -ForegroundColor Red }
}
function Test-Throws([scriptblock]$Action) {
    try { $null = & $Action; return $false } catch { return $true }
}
function Write-File([string]$Path, [string]$Text) {
    New-Item -ItemType Directory -Force (Split-Path $Path -Parent) | Out-Null
    [IO.File]::WriteAllText($Path, $Text)
}

$Name = 'CatherineFullBodyPC-v9.9.9-windows-x64'

# A staged release as tools\package.ps1 leaves it before publishing: folder, ZIP of that folder, checksum.
function New-StagedRelease([string]$Dist, [string]$Content) {
    $staging = New-ReleaseStaging $Dist
    $folder = Join-Path $staging.Path $Name
    foreach ($leaf in 'catherine_full_body.exe', 'README.txt', 'licenses\a\LICENSE', 'assets\launcher\header-art.png') {
        Write-File (Join-Path $folder $leaf) "$Content $leaf"
    }
    $zip = Join-Path $staging.Path "$Name.zip"
    [IO.Compression.ZipFile]::CreateFromDirectory($folder, $zip, [IO.Compression.CompressionLevel]::Fastest, $false)
    $archive = [IO.Compression.ZipFile]::Open($zip, [IO.Compression.ZipArchiveMode]::Update)
    try {
        foreach ($entry in @($archive.Entries)) {
            $copy = $archive.CreateEntry("$Name/" + $entry.FullName.Replace('\', '/'))
            $from = $entry.Open(); $to = $copy.Open()
            try { $from.CopyTo($to) } finally { $from.Dispose(); $to.Dispose() }
            $entry.Delete()
        }
    } finally { $archive.Dispose() }
    Write-File "$zip.sha256" "$((Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash.ToLowerInvariant())  $Name.zip`n"
    return $staging
}

function Publish-Synthetic([string]$Dist, [string]$Content, [scriptblock]$BeforeStep) {
    $staging = New-StagedRelease $Dist $Content
    try { Publish-ReleaseCandidate $staging $Name $BeforeStep }
    finally { Remove-ReleaseStaging $staging }
}

# Every file and folder of the release folder, with file hashes; staging folders are not part of the release.
function Get-Snapshot([string]$Dist) {
    $skip = $Dist.TrimEnd('\').Length + 1
    @(Get-ChildItem -LiteralPath $Dist -Recurse -Force | Where-Object { $_.FullName.Substring($skip) -notlike '.staging*' } |
        ForEach-Object {
            $hash = if ($_.PSIsContainer) { 'folder' } else { (Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash }
            "$($_.FullName.Substring($skip))|$hash"
        } | Sort-Object) -join "`n"
}

$fixture = New-TestTempDirectory 'cfb-publish' $Root
try {
    $dist = Join-Path $fixture.Path 'dist'
    $outside = Join-Path $fixture.Path 'outside'
    New-Item -ItemType Directory $dist, $outside | Out-Null
    Write-File (Join-Path $outside 'savedata\keep.dat') 'player'
    $dist = Resolve-ReleaseDist $Root $dist
    $folder = Join-Path $dist $Name

    Check (Test-Throws { Publish-Synthetic $dist 'first' { param($step) if ($step -eq "place $Name.zip") { throw 'stop' } } }) 'a failing first publication reports it'
    Check ((Get-Snapshot $dist) -eq '') 'a failing first publication leaves no part of a release'
    Publish-Synthetic $dist 'first'
    Check ((Test-Path -LiteralPath (Join-Path $folder 'README.txt')) -and (Test-Path -LiteralPath (Join-Path $dist "$Name.zip.sha256"))) 'the first publication'
    Publish-Synthetic $dist 'second'
    Check ([IO.File]::ReadAllText((Join-Path $folder 'README.txt')) -eq 'second README.txt') 'an untouched earlier release is replaced'
    Check (-not (Test-Path -LiteralPath (Join-Path $dist '.staging'))) 'no staging folder is left behind'
    $released = Get-Snapshot $dist

    $player = [ordered]@{
        'saves'          = 'user\savedata\SAVEDATA00\data.bin'
        'settings'       = 'user\cfb.ini'
        'online keys'    = 'user\keys.json'
        'trophies'       = 'user\trophy\npwr.dat'
        'user data'      = 'user_data\a.txt'
        'logs'           = 'logs\catherine_full_body_001.txt'
        'game files'     = 'game\prepared\eboot.bin'
        'root savedata'  = 'savedata\a.dat'
        'unknown file'   = 'my notes.txt'
        'file in a released folder' = 'licenses\a\mine.txt'
    }
    foreach ($case in $player.Keys) {
        $added = Join-Path $folder $player[$case]
        $top = Join-Path $folder ($player[$case] -split '\\')[0]
        $topExisted = Test-Path -LiteralPath $top
        Write-File $added 'player'
        $before = Get-Snapshot $dist
        Check (Test-Throws { Publish-Synthetic $dist 'third' }) "a release folder with $case is not replaced"
        Check ((Get-Snapshot $dist) -eq $before) "with ${case}: the folder, its data, the ZIP and the checksum are untouched"
        if ($topExisted) { Remove-Item -LiteralPath $added -Force } else { Remove-Item -LiteralPath $top -Recurse -Force }
    }
    New-Item -ItemType Directory (Join-Path $folder 'user') | Out-Null
    Check (Test-Throws { Assert-ReleaseFolderReplaceable $dist $Name }) 'even an empty user folder is refused'
    [IO.Directory]::Delete((Join-Path $folder 'user'))
    Write-File (Join-Path $folder 'README.txt') 'edited by the player'
    Check (Test-Throws { Publish-Synthetic $dist 'third' }) 'a changed released file is not overwritten'
    Write-File (Join-Path $folder 'README.txt') 'second README.txt'

    $junction = Join-Path $folder 'user'
    New-Item -ItemType Junction -Path $junction -Target $outside | Out-Null
    Check (Test-Throws { Publish-Synthetic $dist 'third' }) 'a release folder with a junction is not replaced'
    [IO.Directory]::Delete($junction)
    $linked = Join-Path $fixture.Path 'linked-dist'
    New-Item -ItemType Junction -Path $linked -Target $dist | Out-Null
    Check (Test-Throws { Resolve-ReleaseDist $Root $linked }) 'an output folder that is a junction is refused'
    [IO.Directory]::Delete($linked)
    New-Item -ItemType Junction -Path (Join-Path $dist '.staging') -Target $outside | Out-Null
    Check (Test-Throws { New-ReleaseStaging $dist }) 'a staging folder that is a junction is refused'
    [IO.Directory]::Delete((Join-Path $dist '.staging'))
    Check ([IO.File]::ReadAllText((Join-Path $outside 'savedata\keep.dat')) -eq 'player' -and
        @(Get-ChildItem -LiteralPath $outside -Recurse -File -Force).Count -eq 1) 'nothing behind a junction was changed'
    Check ((Get-Snapshot $dist) -eq $released) 'the release is as published'

    $windows = [Environment]::GetFolderPath('Windows')
    foreach ($path in '', 'dist', [IO.Path]::GetPathRoot($windows), $windows, (Join-Path $windows 'Temp'), $Root, (Split-Path $Root -Parent),
        (Join-Path $Root 'build'), (Join-Path $Root '.git'), (Join-Path $Root '.claude'), (Join-Path $Root 'user'),
        (Get-TestTemporaryParent $Root).FullName, (Join-Path $fixture.Path 'dist\..\outside')) {
        Check (Test-Throws { Resolve-ReleaseDist $Root $path }) "refused as the output folder: '$path'"
    }
    foreach ($path in $dist, (Join-Path $dist 'user'), (Join-Path $dist "$Name\user"), (Join-Path $fixture.Path "$Name.zip")) {
        Check (-not (Test-ReleaseCandidate $dist $path $Name)) "not a release candidate: $path"
    }

    foreach ($step in "retire $Name.zip.sha256", "retire $Name.zip", "retire $Name", "place $Name", "place $Name.zip", "place $Name.zip.sha256") {
        $script:failAt = $step
        Check (Test-Throws { Publish-Synthetic $dist 'third' { param($now) if ($now -eq $script:failAt) { throw 'stop' } } }) "a failure at '$step' is reported"
        Check ((Get-Snapshot $dist) -eq $released) "a failure at '$step' keeps the earlier folder, ZIP and checksum"
        Check (-not (Test-Path -LiteralPath (Join-Path $dist '.staging'))) "a failure at '$step' leaves no staging folder"
    }

    # The process ends in the middle of a publication, without any rollback of its own.
    $child = Join-Path $fixture.Path 'interrupted.ps1'
    $quote = { param($text) "'" + ($text -replace "'", "''") + "'" }
    Write-File $child (@(
            "`$ErrorActionPreference = 'Stop'"
            ". $(& $quote (Join-Path $Root 'tools\_release.ps1'))"
            'Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem'
            "`$Name = $(& $quote $Name)"
            "function Write-File { $((Get-Command Write-File).Definition) }"
            "function New-StagedRelease { $((Get-Command New-StagedRelease).Definition) }"
            "`$staging = New-StagedRelease $(& $quote $dist) 'third'"
            "Publish-ReleaseCandidate `$staging `$Name { param(`$step) if (`$step -eq `"place `$Name.zip`") { [Environment]::Exit(9) } }"
        ) -join "`n")
    & $PowerShell -NoProfile -NonInteractive -ExecutionPolicy Bypass -File $child | Out-Host
    Check ($LASTEXITCODE -eq 9 -and (Get-Snapshot $dist) -ne $released) 'the interrupted publication stopped half way'
    Check (-not (Test-Path -LiteralPath (Join-Path $dist "$Name.zip.sha256"))) 'half way there is no checksum beside another ZIP'
    Restore-InterruptedReleases $dist 6>$null
    Check ((Get-Snapshot $dist) -eq $released) 'the next packaging puts the earlier release back'

    $staging = New-ReleaseStaging $dist
    $foreign = [pscustomobject]@{ Dist = $dist; Path = $outside; Id = $staging.Id }
    Check (Test-Throws { Remove-ReleaseStaging $foreign }) 'only a staging folder of this run is removed'
    [IO.File]::WriteAllText((Join-Path $staging.Path 'owner.txt'), "$($staging.Id) 0")
    Check (Test-Throws { Remove-ReleaseStaging $staging }) 'a staging folder of another process is not removed'
    Check ((Test-Path -LiteralPath $staging.Path) -and (Test-Path -LiteralPath (Join-Path $outside 'savedata\keep.dat'))) 'refused folders stay'

    # tools\package.ps1 stops with exit inside the try block that removes its staging folder.
    $marker = Join-Path $fixture.Path 'finally.txt'
    $exiting = Join-Path $fixture.Path 'exiting.ps1'
    Write-File $exiting "try { exit 3 } finally { [IO.File]::WriteAllText($(& $quote $marker), 'ran') }"
    & $PowerShell -NoProfile -NonInteractive -ExecutionPolicy Bypass -File $exiting
    Check ($LASTEXITCODE -eq 3 -and (Test-Path -LiteralPath $marker)) 'exit inside try still runs finally'

    $package = Get-Content -Raw -LiteralPath (Join-Path $Root 'tools\package.ps1')
    $release = Get-Content -Raw -LiteralPath (Join-Path $Root 'tools\package-release.ps1')
    Check ($package -notmatch 'Remove-Item' -and $package.IndexOf('Assert-ReleaseFolderReplaceable') -lt $package.IndexOf("'build.ps1'") -and
        $package.IndexOf('Invoke-ReleaseCheck $zip') -lt $package.IndexOf('Publish-ReleaseCandidate')) 'tools\package.ps1 refuses first and replaces only a checked release'
    Check ($release -notmatch 'Remove-Item') 'tools\package-release.ps1 deletes no earlier artifact'
} finally {
    Remove-TestTempDirectory $fixture
}

"release publish tests: $checks checks, $failures failures"
if ($failures) { exit 1 }
