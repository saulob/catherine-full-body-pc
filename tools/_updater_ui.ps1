# tools\test.ps1 -UpdaterUI: a manual look at the self-update in a throwaway installation under the temporary folder,
# with a synthetic 0.1.2 package served on 127.0.0.1. It opens the launcher, so only a person runs it. Dot-sourced after
# _common.ps1, _high_refresh.ps1, _release.ps1 and _test_modes.ps1.

$script:UpdaterUiVersion = '0.1.2'
$script:UpdaterUiPrefix = 'cfb-updater-ui-'
$script:UpdaterUiIni = @("# Updater UI test: the player's settings", 'updater_ui_test = keep')

function Write-UpdaterUiText([string]$Path, [string]$Text) {
    New-Item -ItemType Directory -Force (Split-Path $Path -Parent) | Out-Null
    [IO.File]::WriteAllText($Path, $Text, (New-Object Text.UTF8Encoding $false))
}

function New-UpdaterUiFolder([string]$Parent) {
    $temp = [IO.Path]::GetFullPath($Parent).TrimEnd('\')
    $repo = [IO.Path]::GetFullPath($script:RepoRoot).TrimEnd('\')
    if (-not (Test-Path -LiteralPath $temp -PathType Container) -or $temp -match '\\\.(git|claude)(\\|$)' -or
        "$temp\".StartsWith("$repo\", [StringComparison]::OrdinalIgnoreCase)) { throw "Unsafe temporary folder '$temp'." }
    $folder = Join-Path $temp ($script:UpdaterUiPrefix + [guid]::NewGuid().ToString('N'))
    New-Item -ItemType Directory -Path $folder | Out-Null
    return $folder
}

# Removes only a folder New-UpdaterUiFolder made directly in $Parent, and never through a link.
function Remove-UpdaterUiFolder([string]$Folder, [string]$Parent) {
    if (-not $Folder) { return $false }
    $full = [IO.Path]::GetFullPath($Folder).TrimEnd('\')
    $temp = [IO.Path]::GetFullPath($Parent).TrimEnd('\')
    if ((Split-Path $full -Leaf) -notmatch "^$($script:UpdaterUiPrefix)[0-9a-f]{32}$" -or (Split-Path $full -Parent) -ne $temp -or
        -not (Test-Path -LiteralPath $full -PathType Container)) { return $false }
    $items = @(Get-Item -LiteralPath $full -Force) + @(Get-ChildItem -LiteralPath $full -Recurse -Force)
    if (@($items | Where-Object { $_.Attributes -band [IO.FileAttributes]::ReparsePoint }).Count) { return $false }
    for ($attempt = 0; $attempt -lt 20; $attempt++) {
        try { Remove-Item -LiteralPath $full -Recurse -Force -ErrorAction Stop; return $true } catch { Start-Sleep -Milliseconds 250 }
    }
    return $false
}

# Relative path to source file: what a release holds, taken from this build and checkout (read only).
function Get-UpdaterUiFiles([string]$BuildDir, [string[]]$DllFolders, [string]$Objdump) {
    $bin = Join-Path $BuildDir 'bin'
    $program = Join-Path $bin 'cfb-updater-ui.exe'
    $files = [ordered]@{
        $script:ReleaseExe = $program
        $script:UpdaterHelper = Join-Path $bin $script:UpdaterHelper
        'LICENSE.txt' = Join-Path $script:RepoRoot 'LICENSE'
        'README.txt' = Join-Path $script:RepoRoot 'packaging\README.txt'
        'assets/launcher/header-art.png' = Join-Path $script:RepoRoot 'assets\launcher\header-art.png'
        'assets/launcher/sponsor-heart.png' = Join-Path $script:RepoRoot 'assets\launcher\sponsor-heart.png'
    }
    foreach ($dll in (Get-DllClosure $program $DllFolders $Objdump).Values) { $files[(Split-Path $dll -Leaf)] = $dll }
    $missing = @(Get-UpdaterRequiredFiles $script:RepoRoot | Where-Object { -not $files.Contains($_) })
    if ($missing.Count) { throw "The test package would miss $($missing -join ', ')." }
    foreach ($source in $files.Values) { if (-not (Test-Path -LiteralPath $source -PathType Leaf)) { throw "Missing $source." } }
    return $files
}

function Copy-UpdaterUiFiles($Files, [string]$Target, [string]$Version) {
    foreach ($name in $Files.Keys) {
        $path = Join-Path $Target $name
        if ($name -eq 'README.txt') {
            Write-UpdaterUiText $path ([IO.File]::ReadAllText($Files[$name]).Replace('@VERSION@', $Version))
        } else {
            New-Item -ItemType Directory -Force (Split-Path $path -Parent) | Out-Null
            Copy-Item -LiteralPath $Files[$name] -Destination $path
        }
    }
}

function Get-UpdaterUiHashes([string]$Root, [string[]]$Names) {
    $hashes = @{}
    foreach ($name in $Names) {
        $path = Join-Path $Root $name
        $hashes[$name] = if (Test-Path -LiteralPath $path -PathType Leaf) { (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash } else { '' }
    }
    return $hashes
}

function New-UpdaterUiInstall([string]$Folder, $Files, [string]$Version) {
    $install = Join-Path $Folder 'install'
    Copy-UpdaterUiFiles $Files $install $Version
    Write-UpdaterUiText (Join-Path $install 'updater-ui-test.txt') "Prepared by tools\test.ps1 -UpdaterUI.`r`n"
    $player = @('user\savedata\1\CUSA14836\SAVE0.DAT', 'user\trophy\updater-ui\keep.bin', 'game\updater-ui-player-file.bin',
        'logs\updater-ui-older.log')
    foreach ($name in $player) { Write-UpdaterUiText (Join-Path $install $name) "synthetic player data: $name`r`n" }
    Write-UpdaterUiText (Join-Path $install 'user\cfb.ini') (($script:UpdaterUiIni -join "`r`n") + "`r`n")
    return @{ Path = $install; Player = Get-UpdaterUiHashes $install $player }
}

function New-UpdaterUiPackage([string]$Folder, $Files, [string]$Version) {
    $name = Get-ReleaseName $Version
    $stage = Join-Path $Folder "package\$name"
    Copy-UpdaterUiFiles $Files $stage $Version
    # Bytes after a program's image are ignored by Windows, so the updated launcher runs and differs from the old one.
    $stream = [IO.File]::Open((Join-Path $stage $script:ReleaseExe), [IO.FileMode]::Append)
    try { $mark = [Text.Encoding]::ASCII.GetBytes("`0updater ui $Version"); $stream.Write($mark, 0, $mark.Length) } finally { $stream.Dispose() }
    Write-UpdaterUiText (Join-Path $stage "UPDATED-TO-$Version.txt") "Installed by the updater.`r`n"
    $names = @($Files.Keys) + "UPDATED-TO-$Version.txt"

    Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
    $zip = Join-Path $Folder "package\$name.zip"
    $output = [IO.File]::Open($zip, [IO.FileMode]::CreateNew)
    try {
        $archive = New-Object IO.Compression.ZipArchive($output, [IO.Compression.ZipArchiveMode]::Create)
        try {
            foreach ($entry in $names) {
                [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($archive, (Join-Path $stage $entry),
                    "$name/$($entry.Replace('\', '/'))", [IO.Compression.CompressionLevel]::Fastest)
            }
        } finally { $archive.Dispose() }
    } finally { $output.Dispose() }
    return @{
        Zip = $zip; Name = "$name.zip"; Sha256 = (Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash.ToLowerInvariant()
        Installed = Get-UpdaterUiHashes $stage $names
    }
}

function Write-UpdaterUiRelease([string]$Path, $Package, [string]$Base, [string]$Version) {
    $release = [ordered]@{
        tag_name = "v$Version"; draft = $false; prerelease = $false; html_url = "$Base/notes"
        assets = @([ordered]@{ name = $Package.Name; browser_download_url = "$Base/$($Package.Name)"; size = (Get-Item -LiteralPath $Package.Zip).Length })
    }
    Write-UpdaterUiText $Path (ConvertTo-Json $release -Depth 4)
}

# Answers one waiting connection. The package is paced over $Seconds so the progress bar can be watched.
function Invoke-UpdaterUiRequest($Listener, $Package, [hashtable]$Requests, [double]$Seconds) {
    $client = $Listener.AcceptTcpClient()
    try {
        $client.ReceiveTimeout = 2000
        $client.SendTimeout = 10000
        $stream = $client.GetStream()
        $buffer = New-Object byte[] 8192
        $request = ''
        while ($request -notmatch "`r`n`r`n" -and $request.Length -lt 32768) {
            $read = $stream.Read($buffer, 0, $buffer.Length)
            if ($read -le 0) { return }
            $request += [Text.Encoding]::ASCII.GetString($buffer, 0, $read)
        }
        if ($request -notmatch '^(GET|HEAD) (\S+) ') { return }
        $method = $Matches[1]
        $path = $Matches[2]
        $status = '200 OK'
        $type = 'application/octet-stream'
        $pace = 0.0
        if ($path -eq "/$($Package.Name)") {
            $body = [IO.File]::ReadAllBytes($Package.Zip)
            $pace = $Seconds
        } elseif ($path -eq '/notes') {
            $type = 'text/html; charset=utf-8'
            $body = [Text.Encoding]::UTF8.GetBytes("<!doctype html><title>Synthetic release notes</title><h1>Version $($script:UpdaterUiVersion)</h1>" +
                '<p>Synthetic release notes for the manual updater test. Nothing here was published.</p>')
        } else {
            $status = '404 Not Found'
            $body = New-Object byte[] 0
        }
        $Requests[$path] = 1 + [int]$Requests[$path]
        $head = [Text.Encoding]::ASCII.GetBytes("HTTP/1.1 $status`r`nContent-Type: $type`r`nContent-Length: $($body.Length)`r`nConnection: close`r`n`r`n")
        $stream.Write($head, 0, $head.Length)
        if ($method -eq 'HEAD') { return }
        $chunk = [Math]::Max(1, [int][Math]::Ceiling($body.Length / 100.0))
        for ($at = 0; $at -lt $body.Length; $at += $chunk) {
            $stream.Write($body, $at, [Math]::Min($chunk, $body.Length - $at))
            if ($pace) { Start-Sleep -Milliseconds ([int]($pace * 10)) }
        }
        $stream.Flush()
    } catch [IO.IOException] {
        Write-Host '  a connection was closed before its answer was complete'
    } finally {
        $client.Close()
    }
}

# This run's processes, told apart by its unique folder name: the launcher, the helper and the restarted launcher.
function Get-UpdaterUiProcesses([string]$Folder) {
    $leaf = Split-Path $Folder -Leaf
    # By name: reading the path of every process takes seconds, and the local server waits meanwhile.
    $names = @($script:ReleaseExe, $script:UpdaterHelper | ForEach-Object { [IO.Path]::GetFileNameWithoutExtension($_) })
    @(Get-Process -Name $names -ErrorAction SilentlyContinue | Where-Object { $_.Path -and $_.Path -like "*\$leaf\*" })
}

function Test-UpdaterUiResult($Context) {
    $install = $Context.Install.Path
    $result = [ordered]@{}
    $result['package downloaded from the local server'] = [int]$Context.Requests["/$($Context.Package.Name)"] -gt 0
    $installed = Get-UpdaterUiHashes $install @($Context.Package.Installed.Keys)
    $result["installation holds every file of the $($script:UpdaterUiVersion) package"] =
        @($Context.Package.Installed.Keys | Where-Object { $installed[$_] -ne $Context.Package.Installed[$_] }).Count -eq 0
    $logs = @(Get-ChildItem -LiteralPath (Join-Path $Context.Folder 'temp') -Recurse -Filter 'trg-updater.log' -File |
        ForEach-Object { [IO.File]::ReadAllText($_.FullName) })
    $result['update helper finished and restarted the launcher'] =
        @($logs | Where-Object { $_.Contains('restart complete') -and $_.Contains('exit code: 0') }).Count -gt 0
    $player = Get-UpdaterUiHashes $install @($Context.Install.Player.Keys)
    $result['save data, trophies, game folder and earlier log unchanged'] =
        @($Context.Install.Player.Keys | Where-Object { $player[$_] -ne $Context.Install.Player[$_] }).Count -eq 0
    $ini = Join-Path $install 'user\cfb.ini'
    $lines = if (Test-Path -LiteralPath $ini -PathType Leaf) { @(Get-Content -LiteralPath $ini) } else { @() }
    $result["player's settings kept"] = @($script:UpdaterUiIni | Where-Object { $lines -notcontains $_ }).Count -eq 0
    return $result
}

# Prints every check and returns the names of those that failed.
function Write-UpdaterUiResult($Context) {
    $result = Test-UpdaterUiResult $Context
    foreach ($name in $result.Keys) { if ($result[$name]) { Write-Ok $name } else { Write-Bad $name } }
    return @($result.Keys | Where-Object { -not $result[$_] })
}

function Show-UpdaterUiSteps([string]$Folder) {
    Write-Host ''
    Write-Host 'MANUAL UPDATER TEST' -ForegroundColor Green
    Write-Host "  Throwaway installation: $Folder\install"
    Write-Host '  In the launcher that opens now, check:'
    Write-Host "    1. the banner: Update available, Version $($script:UpdaterUiVersion), and its Release notes link (a local page)"
    Write-Host '    2. UPDATE NOW: the download progress, then the verification (it can be very brief)'
    Write-Host '    3. RESTART TO UPDATE: the launcher closes and opens again by itself'
    Write-Host "    4. close the reopened launcher and wait: the results are printed here a few seconds later"
    Write-Host '  The reopened launcher still shows the current version in its header: the test package reuses the same build.'
    Write-Host '  Its log says "The update address is not secure": expected, this test build refuses everything but this PC.'
    Write-Host '  Do not use Play, Online or Bug Report in this test. Ctrl+C abandons the test: it fails and keeps its folder.'
    Write-Host ''
}

# Hooks replace the dependency preparation, the build, the launch and the process list in the script tests.
function Invoke-UpdaterUi([int]$Jobs, [string]$BuildDir, [hashtable]$Hooks = @{}) {
    function Stop-Tool([string]$Text) { throw [System.InvalidOperationException]::new($Text) }
    $prepare = if ($Hooks.ContainsKey('Prepare')) { $Hooks['Prepare'] } else {
        { param($buildDir)
            $dependencies = Initialize-BuildDependencies
            $null = Initialize-CMakeBuild 'RelWithDebInfo' $buildDir $dependencies.FFmpegPrefix
            Install-FFmpegRuntime $dependencies.FFmpegPrefix (Join-Path $buildDir 'bin')
            @{ DllFolders = @((Join-Path $dependencies.FFmpegPrefix 'bin'), $dependencies.Toolchain.Bin)
                Objdump = Join-Path $dependencies.Toolchain.Bin 'llvm-objdump.exe' } }
    }
    $build = if ($Hooks.ContainsKey('Build')) { $Hooks['Build'] } else { { param($buildDir, $jobs, $targets) Invoke-Ninja $buildDir $jobs $targets $false } }
    $start = if ($Hooks.ContainsKey('Start')) { $Hooks['Start'] } else {
        { param($context) $null = Start-Process -FilePath (Join-Path $context.Install.Path $script:ReleaseExe) -ArgumentList '--launcher' -WorkingDirectory $context.Install.Path }
    }
    $processes = if ($Hooks.ContainsKey('Processes')) { $Hooks['Processes'] } else { { param($folder) Get-UpdaterUiProcesses $folder } }
    $parent = if ($Hooks.ContainsKey('Temp')) { $Hooks['Temp'] } else { [IO.Path]::GetTempPath() }
    $limit = if ($Hooks.ContainsKey('Minutes')) { $Hooks['Minutes'] } else { 30 }
    $quiet = if ($Hooks.ContainsKey('QuietSeconds')) { $Hooks['QuietSeconds'] } else { 5 }

    $saved = Save-TestEnvironment
    $folder = $null
    $listener = $null
    $context = $null
    $passed = $false
    $checked = $false
    # Stays when nothing else sets it: a stopped pipeline runs only the finally block.
    $reason = 'the run was stopped before the checks (Ctrl+C or a closed terminal)'
    try {
        $tools = & $prepare $BuildDir
        Write-Step "Building trg-updater and cfb-updater-ui (only what is out of date)"
        $built = & $build $BuildDir $Jobs @('trg-updater', 'cfb-updater-ui')
        Write-Host $built.Text
        if ($built.TimedOut -or $built.Exit -ne 0) { throw "The build failed (exit $($built.Exit))." }

        Write-Step 'Preparing the throwaway installation and the synthetic release'
        $folder = New-UpdaterUiFolder $parent
        $files = Get-UpdaterUiFiles $BuildDir $tools.DllFolders $tools.Objdump
        $current = Get-CfbVersion $script:RepoRoot
        $listener = New-Object Net.Sockets.TcpListener([Net.IPAddress]::Loopback, 0)
        $listener.Start()
        $context = @{
            Folder = $folder; Requests = @{}; Install = New-UpdaterUiInstall $folder $files $current
            Package = New-UpdaterUiPackage $folder $files $script:UpdaterUiVersion
        }
        $release = Join-Path $folder 'release.json'
        Write-UpdaterUiRelease $release $context.Package "http://127.0.0.1:$($listener.LocalEndpoint.Port)" $script:UpdaterUiVersion
        $childTemp = Join-Path $folder 'temp'
        New-Item -ItemType Directory -Path $childTemp | Out-Null

        # The launcher gets no CFB_ variable of this shell (it could point at the real game) and its own TEMP.
        foreach ($entry in @(Get-ChildItem Env: | Where-Object { $_.Name -like 'CFB_*' })) { Remove-Item -LiteralPath "Env:$($entry.Name)" }
        $env:CFB_UPDATE_TEST = '1'
        $env:CFB_UPDATE_TEST_CURRENT_VERSION = $current
        $env:CFB_UPDATE_TEST_RELEASE_JSON = $release
        $env:CFB_UPDATE_TEST_ASSET_SHA256 = $context.Package.Sha256
        $env:TMP = $childTemp
        $env:TEMP = $childTemp
        $env:PATH = "$env:SystemRoot\System32;$env:SystemRoot"
        Show-UpdaterUiSteps $folder
        & $start $context
        Restore-TestEnvironment $saved

        $deadline = [DateTime]::UtcNow.AddMinutes($limit)
        $idleSince = $null
        while ($true) {
            while ($listener.Pending()) { Invoke-UpdaterUiRequest $listener $context.Package $context.Requests 8 }
            if (@(& $processes $folder).Count) { $idleSince = $null }
            elseif (-not $idleSince) {
                $idleSince = [DateTime]::UtcNow
                Write-Host "  No launcher is running; the checks follow in $quiet s."
            }
            elseif (([DateTime]::UtcNow - $idleSince).TotalSeconds -ge $quiet) { break }
            if ([DateTime]::UtcNow -ge $deadline) { throw "The launcher was still open after $limit minutes." }
            Start-Sleep -Milliseconds 100
        }

        Write-Host ''
        $failed = @(Write-UpdaterUiResult $context)
        $checked = $true
        $passed = $failed.Count -eq 0
        if (-not $passed) { $reason = "failed checks: $($failed -join '; ')" }
    } catch {
        $reason = $_.Exception.Message
        Write-Bad $reason
    } finally {
        Restore-TestEnvironment $saved
        if ($listener) { $listener.Stop() }
        if ($folder) {
            foreach ($process in @(& $processes $folder)) { Stop-Process -InputObject $process -Force -ErrorAction SilentlyContinue }
            if ($context -and -not $checked) {
                Write-Host ''
                Write-Host '  The installation as the run left it:'
                try { $null = Write-UpdaterUiResult $context } catch { Write-Bad "the checks could not run: $($_.Exception.Message)" }
            }
            if ($passed -and -not (Remove-UpdaterUiFolder $folder $parent)) {
                $passed = $false
                $reason = 'every check passed, but the folder could not be removed (a file in use or a link)'
            }
            if (-not $passed) {
                Write-Host "  The test folder was kept for inspection: $folder"
                Write-Host "  Reason: $reason"
            }
        }
    }
    Write-Host ''
    if ($passed) { Write-Host 'UPDATER UI TEST: AUTOMATIC CHECKS PASSED' -ForegroundColor Green; return 0 }
    Write-Host 'UPDATER UI TEST: FAILED' -ForegroundColor Red
    return 1
}
