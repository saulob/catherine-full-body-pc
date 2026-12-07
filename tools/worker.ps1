<#
.SYNOPSIS
  Deploys Catherine: Full Body PC's online service Worker, cfb (server\online: lobby, bug reports and their dashboard),
  with Wrangler, and sets its dashboard secret.
.DESCRIPTION
  The Wrangler configuration alone decides where it goes; this script holds no account, secret or address.
    .\tools\worker.ps1                    deploys, then sets CFB_DASHBOARD_TOKEN when the Worker has none, then checks the service
    .\tools\worker.ps1 -ConfigureSecret   only the secret and the check, for a Worker that is already deployed
    .\tools\worker.ps1 -DryRun            npx --no-install wrangler deploy --dry-run (bundles, uploads nothing)
  A missing secret is asked for here, not by Wrangler: masked, 16 characters or more, typed twice, and passed to
  wrangler secret put on its standard input (never an argument, a file, the output or the history). Without a terminal
  the two lines are read from the redirected standard input instead. An existing secret is never asked for or replaced.
  The console is UTF-8 while the script runs and restored afterwards. It uses the Wrangler already installed, never
  logs in, and keeps Wrangler's exit code. Other exit codes: 2 the secret is missing, 4 the service check failed.
#>
[CmdletBinding()]
param([switch]$DryRun, [switch]$ConfigureSecret)

$ErrorActionPreference = 'Stop'

$workerName = 'cfb'
$secretName = 'CFB_DASHBOARD_TOKEN'
$secretMinimum = 16
$exitSecretMissing = 2
$exitServiceCheck = 4
$utf8 = New-Object Text.UTF8Encoding($false)

function Stop-Worker([int]$code, [string]$message) {
    if ($message) { [Console]::Error.WriteLine("worker: $message") }
    throw "worker-exit:$code"
}

function Use-Utf8Console {
    $saved = @{ Input = $null; Output = $null; Powershell = $global:OutputEncoding }
    try {
        $saved.Input = [Console]::InputEncoding
        $saved.Output = [Console]::OutputEncoding
        [Console]::InputEncoding = $utf8
        [Console]::OutputEncoding = $utf8
    } catch [System.IO.IOException] {
    }
    $global:OutputEncoding = $utf8
    return $saved
}

function Restore-Console($saved) {
    try {
        if ($saved.Input) { [Console]::InputEncoding = $saved.Input }
        if ($saved.Output) { [Console]::OutputEncoding = $saved.Output }
    } catch [System.IO.IOException] {
    }
    $global:OutputEncoding = $saved.Powershell
}

function Invoke-Wrangler([string[]]$arguments) {
    Write-Host "worker: npx $($arguments -join ' ') in $workerDir"
    Push-Location -LiteralPath $workerDir
    try {
        & $npx.Source @arguments | Out-Host
        return $LASTEXITCODE
    } finally {
        Pop-Location
    }
}

function Get-SecretNames {
    $preference = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    Push-Location -LiteralPath $workerDir
    try {
        $listed = & $npx.Source --no-install wrangler secret list --name $workerName 2>&1 | Out-String
        $code = $LASTEXITCODE
    } finally {
        Pop-Location
        $ErrorActionPreference = $preference
    }
    if ($code -ne 0) {
        if ($listed.Trim()) { [Console]::Error.WriteLine($listed.TrimEnd()) }
        $kind = if ($listed -match '(?i)not authenticated|authentication|unauthorized|wrangler login|invalid api token|10000') {
            'authentication failure: run npx wrangler login, then run this script again'
        } else {
            "the secrets of $workerName could not be listed (secret-list failure); nothing was changed"
        }
        $exit = if ($code -gt 0) { $code } else { 1 }
        Stop-Worker $exit $kind
    }
    return @([regex]::Matches($listed, '"name"\s*:\s*"([^"]+)"') | ForEach-Object { $_.Groups[1].Value })
}

function Read-SecretChars([string]$prompt) {
    if ([Console]::IsInputRedirected) {
        Write-Host $prompt
        $line = New-Object 'System.Collections.Generic.List[char]'
        while (($next = [Console]::In.Read()) -ge 0 -and $next -ne 10) {
            if ($next -ne 13) { $line.Add([char]$next) }
        }
        $chars = $line.ToArray()
        $line.Clear()
        return , $chars
    }
    $secure = Read-Host -AsSecureString $prompt
    $pointer = [Runtime.InteropServices.Marshal]::SecureStringToGlobalAllocUnicode($secure)
    try {
        $chars = New-Object char[] $secure.Length
        [Runtime.InteropServices.Marshal]::Copy($pointer, $chars, 0, $chars.Length)
    } finally {
        [Runtime.InteropServices.Marshal]::ZeroFreeGlobalAllocUnicode($pointer)
        $secure.Dispose()
    }
    return , $chars
}

function Test-SecretRule([char[]]$chars) {
    if ($chars.Length -eq 0) { return 'the password is empty' }
    if ($chars.Length -lt $secretMinimum) { return "the password has fewer than $secretMinimum characters" }
    foreach ($c in $chars) { if ([char]::IsWhiteSpace($c) -or [char]::IsControl($c)) { return 'the password contains spaces or control characters' } }
    return ''
}

function Clear-Chars([char[]]$chars) {
    if ($chars) { [Array]::Clear($chars, 0, $chars.Length) }
}

function Read-NewSecret {
    $attempts = if ([Console]::IsInputRedirected) { 1 } else { 3 }
    for ($attempt = 1; $attempt -le $attempts; $attempt++) {
        $first = Read-SecretChars "Dashboard password for $workerName ($secretMinimum characters or more)"
        $second = $null
        try {
            $problem = Test-SecretRule $first
            if (-not $problem) {
                $second = Read-SecretChars 'Type it again to confirm'
                $same = $first.Length -eq $second.Length
                for ($i = 0; $same -and $i -lt $first.Length; $i++) { if ($first[$i] -ne $second[$i]) { $same = $false } }
                if ($same) { return , $first }
                $problem = 'the two entries differ'
            }
            [Console]::Error.WriteLine("worker: $problem")
        } finally {
            Clear-Chars $second
        }
        Clear-Chars $first
    }
    return $null
}

function Set-DashboardSecret {
    Write-Host "worker: $workerName has no $secretName; set it now"
    $chars = Read-NewSecret
    if (-not $chars) {
        Stop-Worker $exitSecretMissing "Worker deployed but the administrative secret is missing: the dashboard stays closed (503). Run .\tools\worker.ps1 -ConfigureSecret in a terminal"
    }
    $arguments = @('--no-install', 'wrangler', 'secret', 'put', $secretName, '--name', $workerName)
    Write-Host "worker: npx $($arguments -join ' ') in $workerDir (the password goes through standard input)"
    $text = $null
    Push-Location -LiteralPath $workerDir
    try {
        $text = [string]::new($chars)
        $text | & $npx.Source @arguments | Out-Host
        $code = $LASTEXITCODE
    } finally {
        $text = $null
        Pop-Location
        Clear-Chars $chars
    }
    if ($code -ne 0) {
        Stop-Worker $code "secret-put failure: wrangler exited with code $code; $workerName has no $secretName and the dashboard stays closed (503). Run .\tools\worker.ps1 -ConfigureSecret"
    }
    Write-Host "worker: $secretName configured on $workerName"
}

function Get-ServiceBase {
    $cmake = Join-Path $repoRoot 'CMakeLists.txt'
    $text = if (Test-Path -LiteralPath $cmake -PathType Leaf) { Get-Content -Raw -LiteralPath $cmake } else { '' }
    if ($text -notmatch '(?m)^set\(CFB_ONLINE_SERVICE_URL\s+"(https://[^"/]+|http://(127\.0\.0\.1|localhost)(:\d+)?)"') {
        Stop-Worker $exitServiceCheck 'service verification failure: CMakeLists.txt names no CFB_ONLINE_SERVICE_URL to check'
    }
    return $Matches[1]
}

function Get-HttpStatus([string]$url) {
    $request = [Net.WebRequest]::Create($url)
    $request.Timeout = 20000
    $request.AllowAutoRedirect = $false
    try {
        $response = $request.GetResponse()
    } catch [Net.WebException] {
        if (-not $_.Exception.Response) { return 0 }
        $response = $_.Exception.Response
    }
    $status = [int]$response.StatusCode
    $response.Close()
    return $status
}

function Test-Service {
    $base = Get-ServiceBase
    $service = 0
    $admin = 0
    for ($attempt = 1; $attempt -le 3; $attempt++) {
        $service = Get-HttpStatus "$base/v1/service"
        $admin = Get-HttpStatus "$base/admin/api/summary"
        if ($service -eq 200 -and $admin -eq 401) { return }
        if ($attempt -lt 3) { Start-Sleep -Seconds 2 }
    }
    $reason = if ($service -ne 200) { "/v1/service answered $service, not 200" }
              elseif ($admin -eq 503) { '/admin answered 503: the dashboard secret is not active' }
              else { "/admin/api/summary answered $admin without a token, not 401" }
    Stop-Worker $exitServiceCheck "service verification failure: $reason (checked $base)"
}

function Invoke-Main {
    $script:repoRoot = Split-Path -Parent $PSScriptRoot
    $script:workerDir = Join-Path $repoRoot 'server\online'
    $config = Join-Path $workerDir 'wrangler.toml'

    if ($DryRun -and $ConfigureSecret) { Stop-Worker 1 'choose one of -DryRun and -ConfigureSecret' }
    if (-not (Test-Path -LiteralPath $workerDir -PathType Container)) { Stop-Worker 1 "missing folder $workerDir" }
    if (-not (Test-Path -LiteralPath $config -PathType Leaf)) { Stop-Worker 1 "missing $config, the Wrangler configuration" }
    $configText = Get-Content -Raw -LiteralPath $config
    if ($configText -notmatch '(?m)^\s*name\s*=\s*"cfb"\s*$') { Stop-Worker 1 "$config does not name the cfb Worker" }
    if ($configText -notmatch '(?m)^\s*main\s*=\s*"([^"]+)"\s*$') { Stop-Worker 1 "$config names no main entry point" }
    $entry = [IO.Path]::GetFullPath((Join-Path $workerDir $Matches[1]))
    $root = [IO.Path]::GetFullPath($workerDir).TrimEnd('\') + '\'
    if (-not $entry.StartsWith($root, [StringComparison]::OrdinalIgnoreCase)) { Stop-Worker 1 "the entry point $entry is outside $workerDir" }
    if (-not (Test-Path -LiteralPath $entry -PathType Leaf)) { Stop-Worker 1 "missing $entry, the entry point named by wrangler.toml" }
    if ($configText -match '(?m)^\s*\[\[migrations\.(transferred|renamed|deleted)_classes\]\]') {
        Stop-Worker 1 "$config transfers, renames or deletes Durable Object classes; the Worker starts from new_sqlite_classes only"
    }
    $package = Join-Path $workerDir 'package.json'
    if (-not (Test-Path -LiteralPath $package -PathType Leaf)) { Stop-Worker 1 "missing $package" }
    $dependencies = (Get-Content -Raw -LiteralPath $package | ConvertFrom-Json).dependencies
    if ($dependencies -and @($dependencies.PSObject.Properties).Count -gt 0) { Stop-Worker 1 "$package declares dependencies; the Worker is built without any" }
    $script:npx = Get-Command npx -ErrorAction SilentlyContinue
    if (-not $npx) { Stop-Worker 1 'npx not found; install Node.js (https://nodejs.org) and open a new terminal' }

    if ($DryRun) {
        $code = Invoke-Wrangler @('--no-install', 'wrangler', 'deploy', '--dry-run')
        if ($code -ne 0) { Stop-Worker $code "wrangler exited with code $code" }
        Write-Host 'cfb Worker bundle checked (dry run, nothing uploaded).'
        return
    }
    if (-not $ConfigureSecret) {
        $code = Invoke-Wrangler @('--no-install', 'wrangler', 'deploy')
        if ($code -ne 0) { Stop-Worker $code "wrangler exited with code $code" }
        Write-Host 'worker: Worker deployment successful.'
    }
    if ((Get-SecretNames) -contains $secretName) {
        if ($ConfigureSecret) { Write-Host "worker: $secretName is already configured on $workerName and was left unchanged" }
    } else {
        Set-DashboardSecret
    }
    Test-Service
    Write-Host $(if ($ConfigureSecret) { 'cfb Worker secret configured and service verified.' } else { 'cfb Worker deployed and verified.' })
}

$console = Use-Utf8Console
$exitCode = 0
try {
    Invoke-Main
} catch {
    if ($_.Exception.Message -match '^worker-exit:(\d+)$') {
        $exitCode = [int]$Matches[1]
    } else {
        [Console]::Error.WriteLine("worker: $($_.Exception.Message)")
        $exitCode = 1
    }
} finally {
    Restore-Console $console
}
exit $exitCode
