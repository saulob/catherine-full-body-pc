<#
.SYNOPSIS
  Shows that CFB_REPORT_SERVICE_URL, once set on a build folder, stays set through later configurations, as tools\build.ps1
  and Ninja run them, and that a new build folder starts without one. Uses the exact cache line of launcher\CMakeLists.txt
  in a throwaway CMake project in an isolated temporary folder; the real build folders are not touched.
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
$launcherCmake = Get-Content -Raw -LiteralPath (Join-Path $repo 'launcher\CMakeLists.txt')
$line = [regex]::Match($launcherCmake, '(?m)^set\(CFB_REPORT_SERVICE_URL "" CACHE STRING "[^"]*"\)\s*$').Value.Trim()
Check ($line -ne '') 'launcher\CMakeLists.txt declares CFB_REPORT_SERVICE_URL as an empty cache string'
$buildScript = Get-Content -Raw -LiteralPath (Join-Path $repo 'tools\build.ps1')
Check (-not $buildScript.Contains('CFB_REPORT_SERVICE_URL')) 'tools\build.ps1 never resets the endpoint'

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
        'cmake_minimum_required(VERSION 3.20)', 'project(endpoint NONE)', $line, 'message(STATUS "endpoint=[${CFB_REPORT_SERVICE_URL}]")')
    $endpoint = 'https://cfb-reports.example.invalid'

    $out = & cmake -S $source -B $build -G Ninja 2>&1 | Out-String
    Check ($out -match 'endpoint=\[\]') "a new build folder has no endpoint: $out"
    $out = & cmake -S $source -B $build "-DCFB_REPORT_SERVICE_URL=$endpoint" 2>&1 | Out-String
    Check ($out -match [regex]::Escape("endpoint=[$endpoint]")) 'the endpoint is taken when set'
    $out = & cmake -S $source -B $build 2>&1 | Out-String
    Check ($out -match [regex]::Escape("endpoint=[$endpoint]")) 'a later configuration keeps it'
    Add-Content -LiteralPath (Join-Path $source 'CMakeLists.txt') -Value '# changed'
    $out = & ninja -C $build 2>&1 | Out-String
    Check ($out -match [regex]::Escape("endpoint=[$endpoint]")) "Ninja's own reconfiguration after a CMake change keeps it: $out"
    $cache = Get-Content -Raw -LiteralPath (Join-Path $build 'CMakeCache.txt')
    Check ($cache -match [regex]::Escape("CFB_REPORT_SERVICE_URL:STRING=$endpoint")) 'the cache holds it'
} finally {
    if ((Split-Path -Parent $root).TrimEnd('\') -eq $temp.TrimEnd('\') -and (Split-Path -Leaf $root) -like 'cfb-endpoint-config-tests-*') {
        Remove-Item -LiteralPath $root -Recurse -Force -ErrorAction SilentlyContinue
    }
}

Write-Host "$($script:Checks) checks, $($script:Failures) failures"
if ($script:Failures -ne 0) { exit 1 }
exit 0
