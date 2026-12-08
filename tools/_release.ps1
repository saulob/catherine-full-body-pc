# Release helpers shared by tools\package.ps1, tools\package-release.ps1 and tools\check-release-folder.ps1 (adapted
# from Alienation PC). Dot-sourced after _common.ps1.

. (Join-Path (Split-Path $PSScriptRoot -Parent) 'tests\support\test_temp_dir.ps1')

$script:ReleaseExe = 'catherine_full_body.exe'
$script:ReleasePrefix = 'CatherineFullBodyPC'
# Windows and the GPU driver provide these; a release never ships them.
$script:SystemProvidedDlls = @('vulkan-1.dll')

function Get-CfbVersion([string]$Root) {
    $cmake = Get-Content -LiteralPath (Join-Path $Root 'CMakeLists.txt') -Raw
    if ($cmake -notmatch '(?m)^set\(CFB_PORT_VERSION "([0-9]+\.[0-9]+\.[0-9]+)"\)') { throw 'set(CFB_PORT_VERSION "x.y.z") not found in CMakeLists.txt' }
    return $Matches[1]
}

function Get-ReleaseName([string]$Version) { "$script:ReleasePrefix-v$Version-windows-x64" }
# The Linux asset the AppImage updater downloads (launcher/update_config.cpp, tools/package-linux.sh).
function Get-LinuxReleaseName([string]$Version) { "$script:ReleasePrefix-v$Version-x86_64.AppImage" }

# The self-update helper, copied out of the installation by the launcher; it links no DLL of the release it replaces.
$script:UpdaterHelper = 'trg-updater.exe'

# The files launcher\update_config.cpp requires in every update package, as relative paths: the one list the launcher
# checks and every release must hold.
function Get-UpdaterRequiredFiles([string]$Root) {
    $source = Get-Content -LiteralPath (Join-Path $Root 'launcher\update_config.cpp') -Raw
    $executable = [regex]::Match($source, 'kReleaseExecutable\s*=\s*"([^"]+)"').Groups[1].Value
    $body = [regex]::Match($source, 'required_staged_files\s*=\s*\{([^}]*)\}').Groups[1].Value
    if (-not $executable -or -not $body) { throw 'required_staged_files not found in launcher\update_config.cpp' }
    foreach ($match in [regex]::Matches($body, '"([^"]+)"|(kReleaseExecutable)')) {
        if ($match.Groups[2].Success) { $executable } else { $match.Groups[1].Value }
    }
}

function Get-Imports([string]$Path, [string]$Objdump) {
    $out = & $Objdump -p $Path
    if ($LASTEXITCODE -ne 0) { throw "llvm-objdump failed on $Path" }
    foreach ($line in $out) { if ($line -match 'DLL Name:\s*(\S+)') { $Matches[1] } }
}

# The DLLs that $Exe loads from the folders in $Dir (the first that has a DLL wins), directly or through each other;
# Windows' own DLLs are not in them.
function Get-DllClosure([string]$Exe, [string[]]$Dir, [string]$Objdump) {
    $found = [ordered]@{}
    $queue = New-Object System.Collections.Generic.Queue[string]
    $queue.Enqueue($Exe)
    while ($queue.Count -gt 0) {
        foreach ($name in Get-Imports $queue.Dequeue() $Objdump) {
            $key = $name.ToLowerInvariant()
            if ($script:SystemProvidedDlls -contains $key -or $found.Contains($key)) { continue }
            foreach ($folder in $Dir) {
                $file = Join-Path $folder $name
                if (Test-Path -LiteralPath $file -PathType Leaf) {
                    $found[$key] = (Get-Item -LiteralPath $file).FullName
                    $queue.Enqueue($found[$key])
                    break
                }
            }
        }
    }
    return $found
}

function Get-PeProtectionProblems([string]$Path, [switch]$RequireHighEntropy, [switch]$RequireAsInvoker) {
    $name = Split-Path $Path -Leaf
    $bytes = [IO.File]::ReadAllBytes($Path)
    $pe = if ($bytes.Length -ge 0x40) { [BitConverter]::ToInt32($bytes, 0x3c) } else { -1 }
    if ($pe -le 0 -or $pe + 24 -gt $bytes.Length -or [BitConverter]::ToUInt32($bytes, $pe) -ne 0x4550) {
        return @("${name}: not a PE file")
    }
    $optional = $pe + 24
    $sectionTable = $optional + [BitConverter]::ToUInt16($bytes, $pe + 20)
    $sectionCount = [BitConverter]::ToUInt16($bytes, $pe + 6)
    if ($optional + 72 -gt $bytes.Length -or [BitConverter]::ToUInt16($bytes, $optional) -ne 0x20B -or
        $sectionTable + 40 * $sectionCount -gt $bytes.Length) {
        return @("${name}: not a complete PE32+ header")
    }
    $problems = New-Object System.Collections.Generic.List[string]
    $characteristics = [BitConverter]::ToUInt16($bytes, $optional + 70)
    if (-not ($characteristics -band 0x40)) { $problems.Add("${name}: ASLR (DYNAMIC_BASE) is off") }
    if (-not ($characteristics -band 0x100)) { $problems.Add("${name}: DEP (NX_COMPAT) is off") }
    if ($RequireHighEntropy -and -not ($characteristics -band 0x20)) { $problems.Add("${name}: high-entropy ASLR is off") }
    $subsystem = [BitConverter]::ToUInt16($bytes, $optional + 68)
    if ($subsystem -ne 2) { $problems.Add("${name}: not a Windows GUI program (PE subsystem ${subsystem}): it would open a console window") }
    if ($RequireAsInvoker -and -not [Text.Encoding]::ASCII.GetString($bytes).Contains('requestedExecutionLevel level="asInvoker" uiAccess="false"')) {
        $problems.Add("${name}: its manifest does not declare requestedExecutionLevel asInvoker")
    }
    for ($i = 0; $i -lt $sectionCount; $i++) {
        $at = $sectionTable + 40 * $i
        $flags = [BitConverter]::ToUInt32($bytes, $at + 36)
        if (($flags -band 0x20000000L) -and ($flags -band 0x80000000L)) {
            $section = [Text.Encoding]::ASCII.GetString($bytes, $at, 8).TrimEnd([char]0)
            $problems.Add("${name}: section $section is writable and executable")
        }
    }
    return $problems.ToArray()
}

# No debug section, long section name, COFF symbol or string table, or data after the last section (an Authenticode
# signature excepted).
function Get-PeDebugMetadataProblems([string]$Path) {
    $name = Split-Path $Path -Leaf
    $bytes = [IO.File]::ReadAllBytes($Path)
    $pe = if ($bytes.Length -ge 0x40) { [BitConverter]::ToInt32($bytes, 0x3c) } else { -1 }
    if ($pe -le 0 -or $pe + 24 -gt $bytes.Length -or [BitConverter]::ToUInt32($bytes, $pe) -ne 0x4550) {
        return @("${name}: not a PE file")
    }
    $optional = $pe + 24
    $sectionTable = $optional + [BitConverter]::ToUInt16($bytes, $pe + 20)
    $sectionCount = [BitConverter]::ToUInt16($bytes, $pe + 6)
    if ($optional + 112 -gt $bytes.Length -or [BitConverter]::ToUInt16($bytes, $optional) -ne 0x20B -or
        $sectionTable + 40 * $sectionCount -gt $bytes.Length) {
        return @("${name}: not a complete PE32+ header")
    }
    $problems = New-Object System.Collections.Generic.List[string]
    $directories = [BitConverter]::ToUInt32($bytes, $optional + 108)
    $certificateOffset = 0; $certificateSize = 0
    if ($directories -gt 4 -and $optional + 152 -le $bytes.Length) {
        $certificateOffset = [BitConverter]::ToUInt32($bytes, $optional + 144)
        $certificateSize = [BitConverter]::ToUInt32($bytes, $optional + 148)
    }
    if ([BitConverter]::ToUInt32($bytes, $pe + 12) -ne 0) { $problems.Add("${name}: it has a COFF symbol or string table") }
    $end = [int64]$sectionTable + 40 * $sectionCount
    for ($i = 0; $i -lt $sectionCount; $i++) {
        $at = $sectionTable + 40 * $i
        $section = [Text.Encoding]::ASCII.GetString($bytes, $at, 8).TrimEnd([char]0)
        if ($section.StartsWith('/') -or $section.StartsWith('.debug') -or $section.StartsWith('.gnu_deb')) {
            $problems.Add("${name}: it has the debug section $section")
        }
        $raw = [BitConverter]::ToUInt32($bytes, $at + 16)
        if ($raw) { $end = [Math]::Max($end, [int64][BitConverter]::ToUInt32($bytes, $at + 20) + $raw) }
    }
    if ($certificateSize -and [int64]$certificateOffset -ge $end -and [int64]$certificateOffset - $end -lt 8 -and
        [int64]$certificateOffset + $certificateSize -eq $bytes.Length) {
        $end = $bytes.Length
    }
    if ($bytes.Length -gt $end) { $problems.Add("${name}: it has $($bytes.Length - $end) bytes after its last section") }
    return $problems.ToArray()
}

# Problems that make build\cmake\clang64-release unusable for an official package: another configuration, a program
# linked with a time stamp (the same sources would not give the same bytes), or work Ninja would still do.
function Get-ReleaseBuildProblems([string]$BuildDirectory) {
    $problems = New-Object System.Collections.Generic.List[string]
    $cache = Join-Path $BuildDirectory 'CMakeCache.txt'
    $manifest = Join-Path $BuildDirectory 'build.ninja'
    if (-not (Test-Path -LiteralPath $cache -PathType Leaf) -or -not (Test-Path -LiteralPath $manifest -PathType Leaf)) {
        $problems.Add("no configured build in $BuildDirectory (run .\tools\build.ps1 -Release first)")
        return $problems.ToArray()
    }
    $typeLine = Select-String -LiteralPath $cache -Pattern '^CMAKE_BUILD_TYPE:STRING=(.+)$' | Select-Object -First 1
    $type = if ($typeLine) { $typeLine.Matches[0].Groups[1].Value.Trim() } else { '' }
    if ($type -ne 'Release') { $problems.Add("CMAKE_BUILD_TYPE is '$type', not 'Release'") }
    $ninja = Get-Command ninja -ErrorAction SilentlyContinue
    if (-not $ninja) {
        $problems.Add('ninja was not found')
        return $problems.ToArray()
    }
    $commands = & $ninja.Source -C $BuildDirectory -t commands catherine_full_body 2>&1 | Out-String
    $links = @($commands -split "`r?`n" | Where-Object { $_ -notmatch '\s-c\s' -and $_ -match 'bin[\\/](catherine_full_body|trg-updater)\.exe' })
    if (-not $links.Count -or @($links | Where-Object { $_ -notmatch '--no-insert-timestamp' }).Count) {
        $problems.Add('a Windows link command has no --no-insert-timestamp')
    }
    $plan = [IO.Path]::GetTempFileName()
    try {
        Copy-Item -LiteralPath $manifest -Destination $plan -Force
        $dry = & $ninja.Source -C $BuildDirectory -f $plan -n catherine_full_body 2>&1 | Out-String
        if ($LASTEXITCODE -ne 0) { $problems.Add('the pending-work plan could not be read') }
        elseif ($dry -match '(?m)^\s*\[[0-9]+/[0-9]+\]') { $problems.Add('the build has pending work; package only after a completed build') }
    } finally {
        Remove-Item -LiteralPath $plan -Force -ErrorAction SilentlyContinue
    }
    if (-not (Test-Path -LiteralPath (Join-Path $BuildDirectory "bin\$script:ReleaseExe") -PathType Leaf)) {
        $problems.Add("missing bin\$script:ReleaseExe")
    }
    return $problems.ToArray()
}

# Publishing into dist: a release is built and checked in a staging folder of this run and moved into place only then.
# Nothing already there is removed unless it is proven to be a copy of what an earlier packaging put there.

$script:StagingFolder = '.staging'
$script:StagingOwner = 'owner.txt'
$script:PublishJournal = 'publish.txt'

# Test-ReleaseCandidate and Remove-ReleaseCandidate are God of War: Sons of Sparta PC's (tools\_stage_zip.ps1).
function Get-ReleaseFullPath([string]$Path) {
    return [IO.Path]::GetFullPath($Path).TrimEnd('\', '/')
}

function Test-ReleaseCandidate([string]$Dist, [string]$Path, [string]$Stem) {
    if (-not $Dist -or -not $Path -or -not $Stem -or $Stem.IndexOfAny([IO.Path]::GetInvalidFileNameChars()) -ge 0) { return $false }
    $distFull = Get-ReleaseFullPath $Dist
    $full = Get-ReleaseFullPath $Path
    if ([IO.Path]::GetPathRoot($distFull + '\').TrimEnd('\') -eq $distFull) { return $false }
    $parent = [IO.Path]::GetDirectoryName($full)
    if (-not $parent -or -not $parent.Equals($distFull, [StringComparison]::OrdinalIgnoreCase)) { return $false }
    return @($Stem, "$Stem-symbols", "$Stem.zip", "$Stem.zip.sha256") -ccontains [IO.Path]::GetFileName($full)
}

function Remove-ReleaseCandidate([string]$Dist, [string]$Path, [string]$Stem) {
    if (-not (Test-ReleaseCandidate $Dist $Path $Stem)) { throw "Refusing to remove '$Path': it is not a Windows release candidate directly inside '$Dist'" }
    if (-not (Test-Path -LiteralPath $Path)) { return }
    $item = Get-Item -LiteralPath $Path -Force
    if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw "Refusing to remove '$Path': it is a link" }
    Remove-Item -LiteralPath $Path -Recurse -Force
}

# The repository's dist folder, or a folder below the temporary one; no part of it may be a link.
function Resolve-ReleaseDist([string]$Root, [string]$Dist) {
    $own = Join-Path (Get-ReleaseFullPath $Root) 'dist'
    if ($Dist.TrimEnd('\', '/') -eq $own) {
        if (-not (Test-Path -LiteralPath $own)) { New-Item -ItemType Directory -Path $own | Out-Null }
    } else {
        $reason = Get-ForbiddenWorkFolder $Dist $Root
        if ($reason) { throw "Refusing the output folder '$Dist': $reason" }
        $temporary = Get-ReleaseFullPath (Get-TestTemporaryParent $Root).FullName
        if (-not (Test-PathWithin $Dist $temporary) -or (Get-ReleaseFullPath $Dist) -eq $temporary) {
            throw "Refusing the output folder '$Dist': it is neither the repository's dist nor a folder below $temporary"
        }
    }
    return (Get-CanonicalTestDirectory $Dist).FullName.TrimEnd('\')
}

# Everything in $Folder that its ZIP did not put there: player data, settings, logs, links or changed files.
function Get-ReleaseFolderDifferences([string]$Folder, [string]$Zip, [string]$Name) {
    $item = Get-Item -LiteralPath $Folder -Force
    if (-not $item.PSIsContainer -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) { return 'it is a link or not a folder' }
    if (-not (Test-Path -LiteralPath $Zip -PathType Leaf)) { return "there is no $(Split-Path $Zip -Leaf) to prove what it holds" }
    Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
    $files = @{}
    $folders = @{}
    $sha = [Security.Cryptography.SHA256]::Create()
    $archive = [IO.Compression.ZipFile]::OpenRead($Zip)
    try {
        foreach ($entry in $archive.Entries) {
            if (-not $entry.FullName.StartsWith("$Name/") -or $entry.FullName.EndsWith('/')) { continue }
            $relative = $entry.FullName.Substring($Name.Length + 1).Replace('/', '\')
            $stream = $entry.Open()
            try { $files[$relative] = [BitConverter]::ToString($sha.ComputeHash($stream)).Replace('-', '') } finally { $stream.Dispose() }
            for ($parent = [IO.Path]::GetDirectoryName($relative); $parent; $parent = [IO.Path]::GetDirectoryName($parent)) { $folders[$parent] = $true }
        }
    } finally {
        $archive.Dispose()
        $sha.Dispose()
    }
    $skip = $item.FullName.TrimEnd('\').Length + 1
    $pending = [Collections.Generic.Stack[string]]::new()
    $pending.Push($item.FullName)
    while ($pending.Count) {
        foreach ($child in Get-ChildItem -LiteralPath ($pending.Pop()) -Force -ErrorAction Stop) {
            $relative = $child.FullName.Substring($skip)
            if ($child.Attributes -band [IO.FileAttributes]::ReparsePoint) { "link $relative" }
            elseif ($child.PSIsContainer) {
                if ($folders.ContainsKey($relative)) { $pending.Push($child.FullName) } else { "folder $relative" }
            }
            elseif (-not $files.ContainsKey($relative)) { "file $relative" }
            elseif ((Get-FileHash -LiteralPath $child.FullName -Algorithm SHA256).Hash -ne $files[$relative]) { "changed $relative" }
        }
    }
}

function Assert-ReleaseFolderReplaceable([string]$Dist, [string]$Name) {
    $folder = Join-Path $Dist $Name
    if (-not (Test-Path -LiteralPath $folder)) { return }
    $differences = @(Get-ReleaseFolderDifferences $folder (Join-Path $Dist "$Name.zip") $Name)
    if ($differences.Count) {
        throw ("'$folder' is not replaced: it holds what the packaging did not put there ($(($differences | Select-Object -First 5) -join '; ')). " +
            'Nothing was changed. Keep or move that folder yourself, then package again.')
    }
}

function New-ReleaseStaging([string]$Dist) {
    $parent = Join-Path $Dist $script:StagingFolder
    if (-not (Test-Path -LiteralPath $parent)) { New-Item -ItemType Directory -Path $parent | Out-Null }
    $parent = (Get-CanonicalTestDirectory $parent).FullName
    $id = [guid]::NewGuid().ToString('N')
    $path = Join-Path $parent $id
    New-Item -ItemType Directory -Path $path -ErrorAction Stop | Out-Null
    [IO.File]::WriteAllText((Join-Path $path $script:StagingOwner), "$id $PID")
    return [pscustomobject]@{ Dist = $Dist; Path = $path; Id = $id }
}

function Test-ReleaseStagingOwned($Staging) {
    if ($Staging.Id -notmatch '^[0-9a-f]{32}$' -or
        $Staging.Path -ne (Join-Path (Join-Path $Staging.Dist $script:StagingFolder) $Staging.Id)) { return $false }
    $owner = Join-Path $Staging.Path $script:StagingOwner
    return (Test-Path -LiteralPath $owner -PathType Leaf) -and [IO.File]::ReadAllText($owner) -eq "$($Staging.Id) $PID"
}

# Removes this run's staging folder, unless it still holds a file of the previous release or a link.
function Remove-ReleaseStaging($Staging) {
    if (-not (Test-Path -LiteralPath $Staging.Path)) { return }
    if (-not (Test-ReleaseStagingOwned $Staging)) { throw "Not the staging folder of this run: $($Staging.Path)" }
    $retired = Join-Path $Staging.Path 'retired'
    $links = @(Get-ChildItem -LiteralPath $Staging.Path -Recurse -Force | Where-Object { $_.Attributes -band [IO.FileAttributes]::ReparsePoint })
    if ($links.Count -or ((Test-Path -LiteralPath $retired) -and @(Get-ChildItem -LiteralPath $retired -Force).Count)) {
        Write-Host "  kept: $($Staging.Path) (it holds files of the previous release or a link)" -ForegroundColor Yellow
        return
    }
    Remove-Item -LiteralPath $Staging.Path -Recurse -Force
    $parent = Join-Path $Staging.Dist $script:StagingFolder
    if (-not @(Get-ChildItem -LiteralPath $parent -Force).Count) { [IO.Directory]::Delete($parent) }
}

# Folder, ZIP, checksum: they leave in the reverse of this order, so a checksum never stands beside another ZIP.
function Get-ReleaseItems([string]$Name) { $Name, "$Name.zip", "$Name.zip.sha256" }

function Move-ReleaseItem([string]$Source, [string]$Target) {
    if (Test-Path -LiteralPath $Target) { throw "Refusing to move onto $Target" }
    if (Test-Path -LiteralPath $Source -PathType Container) { [IO.Directory]::Move($Source, $Target) }
    else { [IO.File]::Move($Source, $Target) }
}

function Restore-ReleasePublication([string]$Dist, [string]$Path) {
    $journal = @(Get-Content -LiteralPath (Join-Path $Path $script:PublishJournal))
    if (-not $journal.Count -or $journal[0] -notmatch '^name (.+)$') { throw "Unreadable publish journal in $Path" }
    $name = $Matches[1]
    $items = @(Get-ReleaseItems $name)
    foreach ($item in $items) {
        if (-not (Test-ReleaseCandidate $Dist (Join-Path $Dist $item) $name)) { throw "Unsafe publish journal in $Path" }
    }
    for ($i = $items.Count - 1; $i -ge 0; $i--) {
        $target = Join-Path $Dist $items[$i]
        $new = Join-Path $Path $items[$i]
        $replaced = $journal -ccontains "had $($items[$i])"
        $isNew = (Test-Path -LiteralPath $target) -and -not (Test-Path -LiteralPath $new) -and
            (-not $replaced -or (Test-Path -LiteralPath (Join-Path $Path "retired\$($items[$i])")))
        if ($isNew) { Move-ReleaseItem $target $new }
    }
    foreach ($item in $items) {
        $retired = Join-Path $Path "retired\$item"
        if (Test-Path -LiteralPath $retired) { Move-ReleaseItem $retired (Join-Path $Dist $item) }
    }
}

# Puts back the previous release of a packaging that was stopped while publishing.
function Restore-InterruptedReleases([string]$Dist) {
    $parent = Join-Path $Dist $script:StagingFolder
    if (-not (Test-Path -LiteralPath $parent)) { return }
    $parent = (Get-CanonicalTestDirectory $parent).FullName
    foreach ($run in Get-ChildItem -LiteralPath $parent -Directory -Force) {
        $owner = Join-Path $run.FullName $script:StagingOwner
        $journal = Join-Path $run.FullName $script:PublishJournal
        if (($run.Attributes -band [IO.FileAttributes]::ReparsePoint) -or $run.Name -notmatch '^[0-9a-f]{32}$' -or
            -not (Test-Path -LiteralPath $owner -PathType Leaf) -or -not (Test-Path -LiteralPath $journal -PathType Leaf) -or
            @(Get-Content -LiteralPath $journal) -ccontains 'committed') { continue }
        if ([IO.File]::ReadAllText($owner) -notmatch "^$($run.Name) ([0-9]+)$") { continue }
        $process = [int]$Matches[1]
        if ($process -ne $PID -and (Get-Process -Id $process -ErrorAction SilentlyContinue)) {
            throw "Process $process may still be packaging in $($run.FullName)"
        }
        Restore-ReleasePublication $Dist $run.FullName
        Write-Host "  an interrupted packaging was undone: $($run.FullName)" -ForegroundColor Yellow
    }
}

# Deletes a folder file by file only while it holds nothing but what its ZIP put there.
function Remove-VerifiedReleaseFolder([string]$Folder, [string]$Zip, [string]$Name) {
    if (@(Get-ReleaseFolderDifferences $Folder $Zip $Name).Count) { return $false }
    $items = @(Get-ChildItem -LiteralPath $Folder -Recurse -Force)
    foreach ($file in $items | Where-Object { -not $_.PSIsContainer }) { Remove-Item -LiteralPath $file.FullName -Force }
    foreach ($directory in $items | Where-Object { $_.PSIsContainer } | Sort-Object { $_.FullName.Length } -Descending) {
        [IO.Directory]::Delete($directory.FullName)
    }
    [IO.Directory]::Delete($Folder)
    return $true
}

# $BeforeStep is for tests: it runs before each move and may fail it.
function Publish-ReleaseCandidate($Staging, [string]$Name, [scriptblock]$BeforeStep) {
    if (-not (Test-ReleaseStagingOwned $Staging)) { throw "Not the staging folder of this run: $($Staging.Path)" }
    $items = @(Get-ReleaseItems $Name)
    foreach ($item in $items) {
        if (-not (Test-Path -LiteralPath (Join-Path $Staging.Path $item))) { throw "Nothing to publish: $item is missing from the staging folder" }
        $target = Join-Path $Staging.Dist $item
        if (-not (Test-ReleaseCandidate $Staging.Dist $target $Name)) { throw "Not a release path: $target" }
        if (-not (Test-Path -LiteralPath $target)) { continue }
        $existing = Get-Item -LiteralPath $target -Force
        if (($existing.Attributes -band [IO.FileAttributes]::ReparsePoint) -or $existing.PSIsContainer -ne ($item -ceq $Name)) {
            throw "Unexpected item in the release folder: $target"
        }
    }
    Assert-ReleaseFolderReplaceable $Staging.Dist $Name
    $had = @($items | Where-Object { Test-Path -LiteralPath (Join-Path $Staging.Dist $_) })
    $retired = Join-Path $Staging.Path 'retired'
    New-Item -ItemType Directory -Path $retired | Out-Null
    $journal = Join-Path $Staging.Path $script:PublishJournal
    [IO.File]::WriteAllLines($journal, [string[]](@("name $Name") + @($had | ForEach-Object { "had $_" })))
    try {
        for ($i = $items.Count - 1; $i -ge 0; $i--) {
            if ($had -notcontains $items[$i]) { continue }
            if ($BeforeStep) { & $BeforeStep "retire $($items[$i])" }
            Move-ReleaseItem (Join-Path $Staging.Dist $items[$i]) (Join-Path $retired $items[$i])
        }
        foreach ($item in $items) {
            if ($BeforeStep) { & $BeforeStep "place $item" }
            Move-ReleaseItem (Join-Path $Staging.Path $item) (Join-Path $Staging.Dist $item)
        }
        [IO.File]::AppendAllText($journal, "committed`r`n")
    } catch {
        Restore-ReleasePublication $Staging.Dist $Staging.Path
        throw
    }
    if ($had -contains $Name -and -not (Remove-VerifiedReleaseFolder (Join-Path $retired $Name) (Join-Path $retired "$Name.zip") $Name)) { return }
    foreach ($item in $had | Where-Object { $_ -cne $Name }) { Remove-ReleaseCandidate $retired (Join-Path $retired $item) $Name }
}
