<#
.SYNOPSIS
  Tests tools\worker.ps1 (the cfb-online Worker, server\online) on copies of it in isolated folders, with a recording npx in place of the real one on a PATH
  that holds nothing else of Node.js: no Wrangler runs and nothing is deployed. Covers the configuration checks, missing
  npx, the working directory, the arguments of both modes and the exit code.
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
$source = Join-Path $repo 'tools\worker.ps1'
$shell = (Get-Process -Id $PID).Path
$temp = [IO.Path]::GetFullPath([IO.Path]::GetTempPath())
$root = Join-Path $temp "cfb-worker-script-tests-$PID"
if ($root.StartsWith($repo, [StringComparison]::OrdinalIgnoreCase) -or $repo.StartsWith($root, [StringComparison]::OrdinalIgnoreCase) -or
    (Split-Path -Parent $root).TrimEnd('\') -ne $temp.TrimEnd('\')) {
    throw "unsafe test folder $root"
}
if (Test-Path -LiteralPath $root) { Remove-Item -LiteralPath $root -Recurse -Force }
$null = New-Item -ItemType Directory -Path $root

$fakeBin = Join-Path $root 'fakebin'
$null = New-Item -ItemType Directory -Path $fakeBin
Set-Content -LiteralPath (Join-Path $fakeBin 'npx.cmd') -Encoding ASCII -Value @(
    '@echo off',
    '>>"%FAKE_NPX_LOG%" echo CWD=%CD%',
    '>>"%FAKE_NPX_LOG%" echo ARGS=%*',
    'exit /b %FAKE_NPX_EXIT%')
$system = Join-Path $env:SystemRoot 'System32'

# A repository layout of its own: tools\worker.ps1 and server\online with the given configuration.
function New-Layout([string]$name, $config, [bool]$entry = $true, [bool]$folder = $true) {
    $base = Join-Path $root $name
    $null = New-Item -ItemType Directory -Path (Join-Path $base 'tools')
    Copy-Item -LiteralPath $source -Destination (Join-Path $base 'tools\worker.ps1')
    if ($folder) {
        $null = New-Item -ItemType Directory -Path (Join-Path $base 'server\online\src')
        if ($null -ne $config) { Set-Content -LiteralPath (Join-Path $base 'server\online\wrangler.toml') -Value $config -Encoding UTF8 }
        if ($entry) { Set-Content -LiteralPath (Join-Path $base 'server\online\src\worker.js') -Value 'export default {};' -Encoding UTF8 }
    }
    return $base
}

# Runs a layout's script in a child shell whose PATH holds `path` only; returns the exit code, output and npx's record.
function Invoke-Layout([string]$base, [string[]]$arguments, [string]$path, [int]$npxExit = 0, [string]$command = '') {
    $log = Join-Path $base 'npx.log'
    if (Test-Path -LiteralPath $log) { Remove-Item -LiteralPath $log }
    $saved = @{ PATH = $env:PATH; FAKE_NPX_LOG = $env:FAKE_NPX_LOG; FAKE_NPX_EXIT = $env:FAKE_NPX_EXIT }
    try {
        $env:PATH = $path
        $env:FAKE_NPX_LOG = $log
        $env:FAKE_NPX_EXIT = "$npxExit"
        $script = Join-Path $base 'tools\worker.ps1'
        if ($command) {
            $output = & $shell -NoProfile -NonInteractive -ExecutionPolicy Bypass -Command $command 2>&1 | Out-String
        } else {
            $output = & $shell -NoProfile -NonInteractive -ExecutionPolicy Bypass -File $script @arguments 2>&1 | Out-String
        }
        $code = $LASTEXITCODE
    } finally {
        $env:PATH = $saved.PATH
        $env:FAKE_NPX_LOG = $saved.FAKE_NPX_LOG
        $env:FAKE_NPX_EXIT = $saved.FAKE_NPX_EXIT
    }
    $record = if (Test-Path -LiteralPath $log) { Get-Content -Raw -LiteralPath $log } else { '' }
    return @{ Code = $code; Output = $output; Npx = $record }
}

$valid = "name = `"cfb-online`"`nmain = `"src/worker.js`"`ncompatibility_date = `"2025-09-01`"`n"
$fakePath = "$fakeBin;$system"

try {
    $saved = $env:PATH
    $env:PATH = $fakePath
    $resolved = (Get-Command npx -ErrorAction SilentlyContinue).Source
    $env:PATH = $saved
    Check ($resolved -eq (Join-Path $fakeBin 'npx.cmd')) "the recording npx is the only one on the test PATH ($resolved)"

    $base = New-Layout 'valid' $valid
    $run = Invoke-Layout $base @('-DryRun') $fakePath
    $workerDir = Join-Path $base 'server\online'
    Check ($run.Code -eq 0) "a valid dry run succeeds ($($run.Code)): $($run.Output)"
    Check ($run.Npx -match '(?m)^ARGS=--no-install wrangler deploy --dry-run\s*$') "a dry run passes exactly --no-install wrangler deploy --dry-run: $($run.Npx)"
    Check ($run.Npx -match "(?m)^CWD=$([regex]::Escape($workerDir))\s*$") "Wrangler runs in the Worker folder: $($run.Npx)"
    Check ($run.Output -match 'dry run, nothing uploaded') 'a dry run says nothing was uploaded'

    $run = Invoke-Layout $base @() $fakePath
    Check ($run.Code -eq 0) "the deploy mode succeeds with the recording npx ($($run.Code))"
    Check ($run.Npx -match '(?m)^ARGS=--no-install wrangler deploy\s*$') "the deploy mode passes exactly --no-install wrangler deploy: $($run.Npx)"

    $run = Invoke-Layout $base @('-DryRun') $fakePath 7
    Check ($run.Code -eq 7) "Wrangler's exit code comes back ($($run.Code))"
    Check ($run.Output -match 'wrangler exited with code 7') 'a failed run says so'
    Check ($run.Output -notmatch 'Worker bundle checked') 'a failed run never reports success'

    $caller = Join-Path $root 'caller'
    $null = New-Item -ItemType Directory -Path $caller
    $command = "Set-Location -LiteralPath '$caller'; & '$(Join-Path $base 'tools\worker.ps1')' -DryRun | Out-Null; " +
               "Write-Output ('LOC=' + (Get-Location).Path); Write-Output ('CODE=' + `$LASTEXITCODE)"
    $run = Invoke-Layout $base @() $fakePath 0 $command
    Check ($run.Output -match "LOC=$([regex]::Escape($caller))") "the caller's folder is kept: $($run.Output)"
    Check ($run.Output -match 'CODE=0') 'the exit code reaches a calling script'
    $run = Invoke-Layout $base @() $fakePath 5 $command
    Check ($run.Output -match "LOC=$([regex]::Escape($caller))" -and $run.Output -match 'CODE=5') "a failure keeps the caller's folder too: $($run.Output)"

    $run = Invoke-Layout $base @('-DryRun') $system
    Check ($run.Code -eq 1 -and $run.Output -match 'npx not found') "a missing npx is reported: $($run.Output)"

    foreach ($case in @(
            @{ Name = 'no-config'; Config = $null; Entry = $true; Folder = $true; Message = 'missing .*wrangler\.toml' },
            @{ Name = 'no-main'; Config = "name = `"cfb-online`"`n"; Entry = $true; Folder = $true; Message = 'names no main entry point' },
            @{ Name = 'no-name'; Config = "main = `"src/worker.js`"`n"; Entry = $true; Folder = $true; Message = 'does not name the cfb-online Worker' },
            @{ Name = 'old-reports'; Config = $valid.Replace('cfb-online', 'cfb-reports'); Entry = $true; Folder = $true; Message = 'does not name the cfb-online Worker' },
            @{ Name = 'old-lobby'; Config = $valid.Replace('cfb-online', 'cfb-lobby'); Entry = $true; Folder = $true; Message = 'does not name the cfb-online Worker' },
            @{ Name = 'no-entry'; Config = $valid; Entry = $false; Folder = $true; Message = 'missing .*worker\.js, the entry point' },
            @{ Name = 'outside'; Config = "name = `"cfb-online`"`nmain = `"../outside.js`"`n"; Entry = $true; Folder = $true; Message = 'is outside' },
            @{ Name = 'no-folder'; Config = $null; Entry = $false; Folder = $false; Message = 'missing folder' })) {
        $layout = New-Layout $case.Name $case.Config $case.Entry $case.Folder
        if ($case.Name -eq 'outside') { Set-Content -LiteralPath (Join-Path $layout 'server\outside.js') -Value '' }
        $run = Invoke-Layout $layout @('-DryRun') $fakePath
        Check ($run.Code -eq 1) "$($case.Name): refused ($($run.Code))"
        Check ($run.Output -match $case.Message) "$($case.Name): says why: $($run.Output)"
        Check ([string]::IsNullOrEmpty($run.Npx)) "$($case.Name): npx is never started"
    }

    $text = Get-Content -Raw -LiteralPath $source
    foreach ($secret in @('CLOUDFLARE_API_TOKEN', 'account_id', 'Bearer ', 'workers.dev', 'CFB_DASHBOARD_TOKEN =')) {
        Check (-not $text.Contains($secret)) "the script holds no $secret"
    }
    $config = Get-Content -Raw -LiteralPath (Join-Path $repo 'server\online\wrangler.toml')
    Check ($config -match '(?m)^name = "cfb-online"$') "the repository's Worker is Catherine's own, cfb-online"
    Check ($config -match '(?m)^main = "src/worker\.js"$') 'the repository Worker names its entry point'
    Check (Test-Path -LiteralPath (Join-Path $repo 'server\online\src\worker.js') -PathType Leaf) 'the entry point exists'
    Check (-not ($config -match '(?i)dcp|alienation|account_id|routes?\s*=|zone')) 'the Worker configuration names no other project, account or route'
    Check (-not (Test-Path -LiteralPath (Join-Path $repo 'tools\lobby-worker.ps1'))) 'one deployment script: tools\lobby-worker.ps1 is gone'
} finally {
    if ((Split-Path -Parent $root).TrimEnd('\') -eq $temp.TrimEnd('\') -and (Split-Path -Leaf $root) -like 'cfb-worker-script-tests-*') {
        Remove-Item -LiteralPath $root -Recurse -Force -ErrorAction SilentlyContinue
    }
}

Write-Host "$($script:Checks) checks, $($script:Failures) failures"
if ($script:Failures -ne 0) { exit 1 }
exit 0
