# Release helpers shared by tools\package.ps1, tools\package-release.ps1 and tools\check-release-folder.ps1 (adapted
# from Alienation PC). Dot-sourced after _common.ps1.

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

function Get-PeProtectionProblems([string]$Path) {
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
    $subsystem = [BitConverter]::ToUInt16($bytes, $optional + 68)
    if ($subsystem -ne 2) { $problems.Add("${name}: not a Windows GUI program (PE subsystem ${subsystem}): it would open a console window") }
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

# Problems that make build\cmake\clang64-release unusable for an official package: another configuration, or work
# Ninja would still do.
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
