<#
.SYNOPSIS
  Deploys Catherine: Full Body PC's online service Worker, cfb-online (server\online: lobby, bug reports and their
  dashboard), with Wrangler.
.DESCRIPTION
  server\online\wrangler.toml alone decides where it goes; this script holds no account, secret or address.
    .\tools\worker.ps1 -DryRun    npx --no-install wrangler deploy --dry-run (bundles and checks, uploads nothing)
    .\tools\worker.ps1            npx --no-install wrangler deploy
  It uses the Wrangler already installed and never downloads one, never logs in, and keeps Wrangler's exit code.
  The dashboard secret is set apart, once, with: npx wrangler secret put CFB_DASHBOARD_TOKEN (run in server\online).
  Nothing runs this script automatically.
#>
[CmdletBinding()]
param([switch]$DryRun)

$ErrorActionPreference = 'Stop'

function Fail([string]$message) {
    [Console]::Error.WriteLine("worker: $message")
    exit 1
}

$repoRoot = Split-Path -Parent $PSScriptRoot
$workerDir = Join-Path $repoRoot 'server\online'
$config = Join-Path $workerDir 'wrangler.toml'

if (-not (Test-Path -LiteralPath $workerDir -PathType Container)) { Fail "missing folder $workerDir" }
if (-not (Test-Path -LiteralPath $config -PathType Leaf)) { Fail "missing $config, the Wrangler configuration" }
$configText = Get-Content -Raw -LiteralPath $config
if ($configText -notmatch '(?m)^\s*name\s*=\s*"cfb-online"\s*$') { Fail "$config does not name the cfb-online Worker" }
if ($configText -notmatch '(?m)^\s*main\s*=\s*"([^"]+)"\s*$') { Fail "$config names no main entry point" }
$entry = [IO.Path]::GetFullPath((Join-Path $workerDir $Matches[1]))
$root = [IO.Path]::GetFullPath($workerDir).TrimEnd('\') + '\'
if (-not $entry.StartsWith($root, [StringComparison]::OrdinalIgnoreCase)) { Fail "the entry point $entry is outside $workerDir" }
if (-not (Test-Path -LiteralPath $entry -PathType Leaf)) { Fail "missing $entry, the entry point named by wrangler.toml" }
$npx = Get-Command npx -ErrorAction SilentlyContinue
if (-not $npx) { Fail 'npx not found; install Node.js (https://nodejs.org) and open a new terminal' }

$wrangler = @('--no-install', 'wrangler', 'deploy')
if ($DryRun) { $wrangler += '--dry-run' }
# A dry run must never reach a live deployment, whatever changes above.
if ($DryRun -and $wrangler[-1] -ne '--dry-run') { Fail 'internal error: the dry run lost --dry-run' }

Write-Host "worker: npx $($wrangler -join ' ') in $workerDir"
Push-Location -LiteralPath $workerDir
try {
    & $npx.Source @wrangler
    $code = $LASTEXITCODE
} finally {
    Pop-Location
}

if ($code -ne 0) {
    [Console]::Error.WriteLine("worker: wrangler exited with code $code")
    exit $code
}
Write-Host ($(if ($DryRun) { 'cfb-online Worker bundle checked (dry run, nothing uploaded).' } else { 'cfb-online Worker deployed.' }))
exit 0
