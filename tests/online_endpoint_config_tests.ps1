<#
.SYNOPSIS
  Shows how a build folder gets its online service: CFB_ONLINE_SERVICE_URL starts at the production cfb Worker,
  moves a folder that kept the former cfb-online default to it, keeps a value it was given through later configurations and Ninja, can be emptied, and an older folder's
  CFB_REPORT_SERVICE_URL is removed with a warning while a retired Worker's address stops the configuration. Uses the
  exact lines of the root CMakeLists.txt in a throwaway CMake project in an isolated temporary folder; the real build
  folders are not touched.
#>
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$script:Failures = 0
$script:Checks = 0

function Check([bool]$condition, [string]$what) {
    $script:Checks++
    if (-not $condition) {
        $script:Failures++
        Write-Host "FAIL $what" -ForegroundColor Red
    }
}

$repo = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$rootCmake = Get-Content -Raw -LiteralPath (Join-Path $repo 'CMakeLists.txt')
$block = [regex]::Match($rootCmake, '(?s)set\(CFB_ONLINE_SERVICE_URL .*?FATAL_ERROR.*?\nendif\(\)').Value
Check ($block -ne '') 'CMakeLists.txt declares CFB_ONLINE_SERVICE_URL with its obsolete-setting checks'
Check ($block.Contains('"https://cfb.saulobenigno.workers.dev" CACHE STRING')) 'the default is the cfb Worker'
$launcherCmake = Get-Content -Raw -LiteralPath (Join-Path $repo 'launcher\CMakeLists.txt')
Check (-not $launcherCmake.Contains('CFB_REPORT_SERVICE_URL')) 'the launcher has no report endpoint of its own'
$buildScript = Get-Content -Raw -LiteralPath (Join-Path $repo 'tools\build.ps1')
Check (-not $buildScript.Contains('SERVICE_URL')) 'tools\build.ps1 never resets the endpoint'

# Windows PowerShell 5.1 ends the script when a native program writes to a redirected stderr under 'Stop'.
function Invoke-Tool([string]$Exe, [string[]]$Arguments) {
    $ErrorActionPreference = 'Continue'
    & $Exe @Arguments 2>&1 | ForEach-Object { "$_" } | Out-String
}

$temp = [IO.Path]::GetFullPath([IO.Path]::GetTempPath())
$root = Join-Path $temp "cfb-endpoint-config-tests-$PID"
if ($root.StartsWith($repo, [StringComparison]::OrdinalIgnoreCase) -or (Split-Path -Parent $root).TrimEnd('\') -ne $temp.TrimEnd('\')) {
    throw "unsafe test folder $root"
}
if (Test-Path -LiteralPath $root) { Remove-Item -LiteralPath $root -Recurse -Force }
$null = New-Item -ItemType Directory -Path (Join-Path $root 'source')
try {
    $source = Join-Path $root 'source'
    $build = Join-Path $root 'build'
    Set-Content -LiteralPath (Join-Path $source 'CMakeLists.txt') -Encoding ASCII -Value @(
        'cmake_minimum_required(VERSION 3.20)', 'project(endpoint NONE)', $block, 'message(STATUS "endpoint=[${CFB_ONLINE_SERVICE_URL}]")')
    $production = 'https://cfb.saulobenigno.workers.dev'
    $former = 'https://cfb-online.saulobenigno.workers.dev'
    $development = 'https://cfb-online-dev.example.invalid'

    $out = Invoke-Tool cmake @('-S', $source, '-B', $build, '-G', 'Ninja')
    Check ($out -match [regex]::Escape("endpoint=[$production]")) "a new build folder uses the cfb Worker: $out"
    $out = Invoke-Tool cmake @('-S', $source, '-B', $build, "-DCFB_ONLINE_SERVICE_URL=$development")
    Check ($out -match [regex]::Escape("endpoint=[$development]")) 'another service is taken when set'
    $out = Invoke-Tool cmake @('-S', $source, '-B', $build)
    Check ($out -match [regex]::Escape("endpoint=[$development]")) 'a later configuration keeps it'
    Add-Content -LiteralPath (Join-Path $source 'CMakeLists.txt') -Value '# changed'
    $out = Invoke-Tool ninja @('-C', $build)
    Check ($out -match [regex]::Escape("endpoint=[$development]")) "Ninja's own reconfiguration after a CMake change keeps it: $out"
    $out = Invoke-Tool cmake @('-S', $source, '-B', $build, '-DCFB_ONLINE_SERVICE_URL=')
    Check ($out -match 'endpoint=\[\]') 'an empty value turns the online services off'

    $out = Invoke-Tool cmake @('-S', $source, '-B', $build, "-DCFB_REPORT_SERVICE_URL=https://cfb-reports.saulobenigno.workers.dev", "-DCFB_ONLINE_SERVICE_URL=$production")
    Check ($out -match 'CFB_REPORT_SERVICE_URL is obsolete') "an older folder's report endpoint is named: $out"
    $cache = Get-Content -Raw -LiteralPath (Join-Path $build 'CMakeCache.txt')
    Check (-not $cache.Contains('CFB_REPORT_SERVICE_URL')) 'and removed from the cache'
    Check ($out -match [regex]::Escape("endpoint=[$production]")) 'the build keeps the one online service'

    $out = Invoke-Tool cmake @('-S', $source, '-B', $build, "-DCFB_ONLINE_SERVICE_URL=$former")
    Check ($LASTEXITCODE -eq 0 -and $out -match 'former default cfb-online is replaced') "the former default is named: $out"
    Check ($out -match [regex]::Escape("endpoint=[$production]")) 'and replaced by the cfb Worker'
    $cache = Get-Content -Raw -LiteralPath (Join-Path $build 'CMakeCache.txt')
    Check ($cache.Contains("CFB_ONLINE_SERVICE_URL:STRING=$production")) 'the cache keeps the cfb Worker'
    $out = Invoke-Tool cmake @('-S', $source, '-B', $build)
    Check ($out -notmatch 'former default' -and $out -match [regex]::Escape("endpoint=[$production]")) 'a later configuration has nothing left to move'

    foreach ($retired in 'https://cfb-reports.saulobenigno.workers.dev', 'https://cfb-lobby.saulobenigno.workers.dev',
                         'wss://cfb-online.saulobenigno.workers.dev', 'https://cfb-online.saulobenigno.workers.dev/') {
        $out = Invoke-Tool cmake @('-S', $source, '-B', $build, "-DCFB_ONLINE_SERVICE_URL=$retired")
        Check ($LASTEXITCODE -ne 0 -and $out -match 'names a retired Worker') "$retired stops the configuration"
    }
} finally {
    if ((Split-Path -Parent $root).TrimEnd('\') -eq $temp.TrimEnd('\') -and (Split-Path -Leaf $root) -like 'cfb-endpoint-config-tests-*') {
        Remove-Item -LiteralPath $root -Recurse -Force -ErrorAction SilentlyContinue
    }
}

Write-Host "$($script:Checks) checks, $($script:Failures) failures"
if ($script:Failures -ne 0) { exit 1 }
exit 0
