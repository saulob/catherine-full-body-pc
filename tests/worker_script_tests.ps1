<#
.SYNOPSIS
  Tests tools\worker.ps1 (the cfb Worker, server\online) on copies of it in isolated folders, with a recording npx in
  place of the real one on a PATH that holds nothing else of Node.js, and a loopback listener in place of the service:
  no Wrangler runs, nothing is read from or deployed to Cloudflare, and every credential is synthetic. Covers the
  configuration checks, the first deployment with its dashboard secret entered through redirected standard input and
  passed to wrangler secret put on its standard input, rejected passwords, an existing secret, secret-list and
  secret-put failures, -ConfigureSecret, the service check, UTF-8 output in Windows PowerShell and PowerShell 7, the
  restored console encoding, exit codes, the dry run, and the absence of any migration, staging or transfer.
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
$windowsShell = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
$temp = [IO.Path]::GetFullPath([IO.Path]::GetTempPath())
$root = Join-Path $temp "cfb-worker-script-tests-$PID"
if ($root.StartsWith($repo, [StringComparison]::OrdinalIgnoreCase) -or $repo.StartsWith($root, [StringComparison]::OrdinalIgnoreCase) -or
    (Split-Path -Parent $root).TrimEnd('\') -ne $temp.TrimEnd('\')) {
    throw "unsafe test folder $root"
}
if (Test-Path -LiteralPath $root) { Remove-Item -LiteralPath $root -Recurse -Force }
$null = New-Item -ItemType Directory -Path $root
$utf8 = New-Object Text.UTF8Encoding($false)

$nodeExe = (Get-Command node -ErrorAction Stop).Source
$fakeBin = Join-Path $root 'Program Files\nodejs'
$null = New-Item -ItemType Directory -Path $fakeBin
Set-Content -LiteralPath (Join-Path $fakeBin 'fake-wrangler.js') -Encoding ASCII -Value @'
const fs = require('fs');
const [, , ...args] = process.argv;
fs.appendFileSync(process.env.FAKE_NPX_LOG, `CWD=${process.cwd()}\nARGS=${args.join(' ')}\n`);
const exit = (name) => process.exit(Number(process.env[name]));
if (args[2] === 'secret' && args[3] === 'put') {
  fs.writeFileSync(process.env.FAKE_NPX_STDIN, fs.readFileSync(0));
  exit('FAKE_NPX_PUT_EXIT');
}
if (args[2] === 'secret') {
  process.stdout.write(fs.readFileSync(process.env.FAKE_NPX_SECRETS));
  exit('FAKE_NPX_SECRETS_EXIT');
}
if (args[2] === 'deploy') process.stdout.write(fs.readFileSync(process.env.FAKE_NPX_BANNER));
exit('FAKE_NPX_EXIT');
'@
Set-Content -LiteralPath (Join-Path $fakeBin 'npx.cmd') -Encoding ASCII -Value @('@echo off', 'node "%~dp0fake-wrangler.js" %*', 'exit /b %ERRORLEVEL%')
Set-Content -LiteralPath (Join-Path $fakeBin 'npx.ps1') -Encoding ASCII -Value @(
    '$js = "$PSScriptRoot/fake-wrangler.js"',
    'if ($MyInvocation.ExpectingInput) { $input | & node $js $args } else { & node $js $args }',
    'exit $LASTEXITCODE')
$system = Join-Path $env:SystemRoot 'System32'
$fakePath = "$fakeBin;$(Split-Path -Parent $nodeExe);$system"

$listenerScript = @'
param([int]$Port, [int]$Service, [int]$Admin)
$listener = New-Object Net.HttpListener
$listener.Prefixes.Add("http://127.0.0.1:$Port/")
$listener.Start()
while ($true) {
    # Stop-Job cannot interrupt a blocking GetContext.
    $pending = $listener.GetContextAsync()
    while (-not $pending.Wait(100)) { }
    $context = $pending.Result
    $context.Response.StatusCode = if ($context.Request.Url.AbsolutePath -eq '/v1/service') { $Service } else { $Admin }
    $context.Response.Close()
}
'@
$listenerFile = Join-Path $root 'listener.ps1'
Set-Content -LiteralPath $listenerFile -Value $listenerScript -Encoding ASCII
$script:Listeners = @()

function Start-Service([int]$service, [int]$admin) {
    $probe = New-Object Net.Sockets.TcpListener([Net.IPAddress]::Loopback, 0)
    $probe.Start()
    $port = $probe.LocalEndpoint.Port
    $probe.Stop()
    $job = Start-Job -ScriptBlock { param($file, $port, $service, $admin) & $file -Port $port -Service $service -Admin $admin } -ArgumentList $listenerFile, $port, $service, $admin
    $script:Listeners += $job
    for ($i = 0; $i -lt 100; $i++) {
        $client = New-Object Net.Sockets.TcpClient
        try {
            $client.Connect('127.0.0.1', $port)
            $client.Close()
            return "http://127.0.0.1:$port"
        } catch {
            Start-Sleep -Milliseconds 100
        } finally {
            $client.Dispose()
        }
    }
    throw 'the test service did not start'
}

function New-Layout([string]$name, $config, [bool]$entry = $true, [bool]$folder = $true, [string]$package = '{"name": "cfb", "private": true}',
                    [string]$url = $script:serviceOk) {
    $base = Join-Path $root "repo with spaces $name"
    $null = New-Item -ItemType Directory -Path (Join-Path $base 'tools')
    Copy-Item -LiteralPath $source -Destination (Join-Path $base 'tools\worker.ps1')
    Set-Content -LiteralPath (Join-Path $base 'CMakeLists.txt') -Value "set(CFB_ONLINE_SERVICE_URL `"$url`" CACHE STRING `"service`")" -Encoding ASCII
    if ($folder) {
        $null = New-Item -ItemType Directory -Path (Join-Path $base 'server\online\src')
        if ($null -ne $config) { Set-Content -LiteralPath (Join-Path $base 'server\online\wrangler.toml') -Value $config -Encoding UTF8 }
        if ($entry) { Set-Content -LiteralPath (Join-Path $base 'server\online\src\worker.js') -Value 'export default {};' -Encoding UTF8 }
        if ($package) { Set-Content -LiteralPath (Join-Path $base 'server\online\package.json') -Value $package -Encoding UTF8 }
    }
    return $base
}

$present = '[{"name":"CFB_DASHBOARD_TOKEN","type":"secret_text"}]'
$absent = '[{"name":"OTHER_SECRET","type":"secret_text"}]'
$synthetic = 'synthetic-Dashboard-Pass-0123'
$accented = "synth$([char]0xE9)tico-S$([char]0xE3)o-Pass-$([char]0x4E2D)-0123"

# Runs a layout's script in a child shell with the given standard input and a finite wait. The child has redirected
# input, so the password comes from it, as under any non-interactive wrapper.
function Invoke-Layout([string]$base, [string[]]$arguments = @(), [string]$path = $fakePath, [hashtable]$options = @{}) {
    $o = @{ NpxExit = 0; Secrets = $present; SecretsExit = 0; PutExit = 0; Stdin = ''; Exe = $shell; Command = ''; Banner = 'banner' }
    foreach ($key in $options.Keys) { $o[$key] = $options[$key] }
    $log = Join-Path $base 'npx.log'
    $stdinFile = Join-Path $base 'put-stdin.txt'
    $bannerFile = Join-Path $base 'banner.txt'
    $secretsFile = Join-Path $base 'secrets.txt'
    foreach ($file in $log, $stdinFile) { if (Test-Path -LiteralPath $file) { Remove-Item -LiteralPath $file } }
    [IO.File]::WriteAllText($secretsFile, $o.Secrets, $utf8)
    [IO.File]::WriteAllText($bannerFile, $o.Banner, $utf8)
    $info = New-Object Diagnostics.ProcessStartInfo
    $info.FileName = $o.Exe
    $script = Join-Path $base 'tools\worker.ps1'
    $invocation = if ($o.Command) { @('-Command', "`"$($o.Command)`"") } else { @('-File', "`"$script`"") + $arguments }
    $info.Arguments = (@('-NoProfile', '-ExecutionPolicy', 'Bypass') + $invocation) -join ' '
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.RedirectStandardInput = $true
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    $info.StandardOutputEncoding = $utf8
    $info.StandardErrorEncoding = $utf8
    $environment = $info.EnvironmentVariables
    $environment['PATH'] = $path
    $environment['FAKE_NPX_LOG'] = $log
    $environment['FAKE_NPX_STDIN'] = $stdinFile
    $environment['FAKE_NPX_BANNER'] = $bannerFile
    $environment['FAKE_NPX_EXIT'] = "$($o.NpxExit)"
    $environment['FAKE_NPX_SECRETS'] = $secretsFile
    $environment['FAKE_NPX_SECRETS_EXIT'] = "$($o.SecretsExit)"
    $environment['FAKE_NPX_PUT_EXIT'] = "$($o.PutExit)"
    $process = [Diagnostics.Process]::Start($info)
    $out = $process.StandardOutput.ReadToEndAsync()
    $err = $process.StandardError.ReadToEndAsync()
    $stdinBytes = $utf8.GetBytes($o.Stdin)
    $process.StandardInput.BaseStream.Write($stdinBytes, 0, $stdinBytes.Length)
    $process.StandardInput.Close()
    $code = -1
    if ($process.WaitForExit(120000)) {
        $code = $process.ExitCode
    } else {
        & taskkill /F /T /PID $process.Id | Out-Null
    }
    $output = $out.Result + $err.Result
    $process.Dispose()
    $record = if (Test-Path -LiteralPath $log) { Get-Content -Raw -LiteralPath $log } else { '' }
    $putBytes = if (Test-Path -LiteralPath $stdinFile) { , [IO.File]::ReadAllBytes($stdinFile) } else { $null }
    $put = if ($null -ne $putBytes) { $utf8.GetString($putBytes) } else { $null }
    return @{
        Code = $code; Output = $output; Npx = $record; PutInput = $put; PutBytes = $putBytes
        Deployed = $record -match '(?m)^ARGS=--no-install wrangler deploy\s*$'
        Put = $record -match '(?m)^ARGS=--no-install wrangler secret put CFB_DASHBOARD_TOKEN --name cfb\s*$'
        Listed = $record -match '(?m)^ARGS=--no-install wrangler secret list --name cfb\s*$'
    }
}

$valid = "name = `"cfb`"`nmain = `"src/worker.js`"`ncompatibility_date = `"2025-09-01`"`n"

try {
    $script:serviceOk = Start-Service 200 401
    $serviceNoSecret = Start-Service 200 503
    $serviceDown = Start-Service 500 401

    $saved = $env:PATH
    $env:PATH = $fakePath
    $resolved = (Get-Command npx -ErrorAction SilentlyContinue).Source
    $env:PATH = $saved
    Check ($resolved -eq (Join-Path $fakeBin 'npx.ps1')) "npx.ps1 takes precedence over npx.cmd on the test PATH, as in a Node.js installation ($resolved)"

    $base = New-Layout 'valid' $valid
    $workerDir = Join-Path $base 'server\online'

    $run = Invoke-Layout $base @('-DryRun')
    Check ($run.Code -eq 0) "a valid dry run succeeds ($($run.Code)): $($run.Output)"
    Check ($run.Npx -match '(?m)^ARGS=--no-install wrangler deploy --dry-run\s*$') "a dry run passes exactly --no-install wrangler deploy --dry-run: $($run.Npx)"
    Check ($run.Npx -match "(?m)^CWD=$([regex]::Escape($workerDir))\s*$") "Wrangler runs in the Worker folder: $($run.Npx)"
    Check ($run.Output -match 'dry run, nothing uploaded') 'a dry run says nothing was uploaded'
    Check (-not $run.Deployed -and -not $run.Put -and $run.Npx -notmatch 'secret') 'a dry run deploys nothing and touches no secret'
    $run = Invoke-Layout $base @('-DryRun') $fakePath @{ NpxExit = 7 }
    Check ($run.Code -eq 7 -and $run.Output -match 'wrangler exited with code 7' -and $run.Output -notmatch 'bundle checked') "Wrangler's exit code comes back from a dry run ($($run.Code))"
    $run = Invoke-Layout $base @('-DryRun', '-ConfigureSecret')
    Check ($run.Code -eq 1 -and $run.Output -match 'choose one of' -and [string]::IsNullOrEmpty($run.Npx)) 'the dry run and -ConfigureSecret do not combine'

    $run = Invoke-Layout $base
    Check ($run.Code -eq 0 -and $run.Deployed -and $run.Listed) "an existing secret: deploys and lists ($($run.Code)): $($run.Output)"
    Check (-not $run.Put -and $null -eq $run.PutInput -and $run.Output -match 'deployed and verified') 'an existing secret is never asked for or replaced'
    Check ($run.Npx -notmatch '--config' -and $run.Output -match 'Worker deployment successful') 'the deployment passes no other configuration and says it succeeded'
    Check ($run.Npx.IndexOf('wrangler deploy') -lt $run.Npx.IndexOf('secret list')) 'the secret is checked after the deployment'

    $first = Invoke-Layout $base @() $fakePath @{ Secrets = $absent; Stdin = "$synthetic`r`n$synthetic`r`n" }
    Check ($first.Code -eq 0 -and $first.Deployed -and $first.Listed -and $first.Put) "first deployment with a missing secret sets it ($($first.Code)): $($first.Output)"
    Check ($first.Npx.IndexOf('wrangler deploy') -lt $first.Npx.IndexOf('secret list') -and $first.Npx.IndexOf('secret list') -lt $first.Npx.IndexOf('secret put')) 'deploy, then list, then put'
    Check ($null -ne $first.PutInput -and $first.PutInput.Trim() -eq $synthetic) "wrangler secret put receives the password on its standard input: $($first.PutInput)"
    $bytes = $first.PutBytes
    $expectedBytes = $utf8.GetBytes($synthetic)
    $same = $bytes.Length -ge $expectedBytes.Length -and $bytes.Length -le $expectedBytes.Length + 2
    for ($i = 0; $same -and $i -lt $expectedBytes.Length; $i++) { if ($bytes[$i] -ne $expectedBytes[$i]) { $same = $false } }
    Check $same 'the bytes reaching the node process are the password in UTF-8, without a byte order mark'
    $accentedRun = Invoke-Layout $base @() $fakePath @{ Secrets = $absent; Stdin = "$accented`n$accented`n" }
    Check ($accentedRun.Code -eq 0 -and $accentedRun.PutInput.Trim() -eq $accented) "a password with non-ASCII characters arrives intact: $($accentedRun.Output)"
    Check ($first.Npx -notmatch [regex]::Escape($synthetic) -and $first.Output -notmatch [regex]::Escape($synthetic)) 'the password is in no argument, record or output'
    Check ($first.Output -match 'configured on cfb' -and $first.Output -match 'deployed and verified') "the run reports the secret and then the verified service: $($first.Output)"
    $leaks = @(Get-ChildItem -LiteralPath $base -Recurse -File | Where-Object { $_.Name -ne 'put-stdin.txt' } | Select-String -Pattern ([regex]::Escape($synthetic)) -List)
    Check ($leaks.Count -eq 0) 'the password is written nowhere in the layout except the stand-in npx record of its own input'

    foreach ($case in @(
            @{ Name = 'mismatch'; Stdin = "$synthetic`n${synthetic}x`n"; Message = 'the two entries differ' },
            @{ Name = 'short'; Stdin = "short-pass`nshort-pass`n"; Message = 'fewer than 16' },
            @{ Name = 'empty'; Stdin = "`n`n"; Message = 'password is empty' },
            @{ Name = 'no input'; Stdin = ''; Message = 'password is empty' },
            @{ Name = 'spaces'; Stdin = "synthetic pass 01234567`nsynthetic pass 01234567`n"; Message = 'spaces or control' })) {
        $run = Invoke-Layout $base @() $fakePath @{ Secrets = $absent; Stdin = $case.Stdin }
        Check ($run.Code -eq 2 -and $run.Deployed -and -not $run.Put -and $null -eq $run.PutInput) "$($case.Name): no secret is put, exit 2 ($($run.Code)): $($run.Output)"
        Check ($run.Output -match $case.Message -and $run.Output -match 'administrative secret is missing' -and $run.Output -match '-ConfigureSecret') "$($case.Name): says why and names -ConfigureSecret: $($run.Output)"
        Check ($run.Output -notmatch 'deployed and verified' -and $run.Output -notmatch 'configured on cfb') "$($case.Name): never reports completion"
    }

    $run = Invoke-Layout $base @() $fakePath @{ Secrets = $absent; Stdin = "$synthetic`n$synthetic`n"; PutExit = 9 }
    Check ($run.Code -eq 9 -and $run.Put -and $run.Output -match 'secret-put failure' -and $run.Output -notmatch 'deployed and verified') "a failed secret put keeps Wrangler's code and is named: $($run.Output)"
    Check ($run.Output -notmatch [regex]::Escape($synthetic) -and $run.Npx -notmatch [regex]::Escape($synthetic)) 'a failed put still shows no password'

    $run = Invoke-Layout $base @() $fakePath @{ Secrets = 'Error: something broke'; SecretsExit = 1 }
    Check ($run.Code -eq 1 -and $run.Deployed -and -not $run.Put -and $run.Output -match 'secret-list failure' -and $run.Output -match 'something broke') "a failed secret list is not a missing secret: $($run.Output)"
    $run = Invoke-Layout $base @() $fakePath @{ Secrets = 'You are not authenticated. Run wrangler login.'; SecretsExit = 3; Stdin = "$synthetic`n$synthetic`n" }
    Check ($run.Code -eq 3 -and -not $run.Put -and $run.Output -match 'authentication failure' -and $run.Output -notmatch 'secret-list failure') "an authentication failure is named and puts nothing: $($run.Output)"

    $run = Invoke-Layout $base @() $fakePath @{ NpxExit = 7 }
    Check ($run.Code -eq 7 -and $run.Output -match 'wrangler exited with code 7' -and $run.Npx -notmatch 'secret' -and $run.Output -notmatch 'deployment successful') "a failed deployment keeps Wrangler's code and touches no secret ($($run.Code))"

    $run = Invoke-Layout $base @('-ConfigureSecret') $fakePath @{ Secrets = $absent; Stdin = "$synthetic`n$synthetic`n" }
    Check ($run.Code -eq 0 -and -not $run.Deployed -and $run.Put -and $run.PutInput.Trim() -eq $synthetic) "-ConfigureSecret sets the secret without deploying ($($run.Code)): $($run.Output)"
    Check ($run.Output -match 'secret configured and service verified' -and $run.Output -notmatch 'deployment successful') '-ConfigureSecret reports only the secret'
    $run = Invoke-Layout $base @('-ConfigureSecret')
    Check ($run.Code -eq 0 -and -not $run.Deployed -and -not $run.Put -and $run.Output -match 'already configured' -and $run.Output -match 'left unchanged') "-ConfigureSecret never replaces an existing secret: $($run.Output)"
    $run = Invoke-Layout $base @('-ConfigureSecret') $fakePath @{ Secrets = 'boom'; SecretsExit = 1 }
    Check ($run.Code -eq 1 -and -not $run.Put -and $run.Output -match 'secret-list failure') '-ConfigureSecret stops on a failed list'
    $run = Invoke-Layout $base @('-ConfigureSecret') $fakePath @{ Secrets = $absent; Stdin = "$synthetic`n$synthetic`n"; PutExit = 5 }
    Check ($run.Code -eq 5 -and $run.Output -match 'secret-put failure') '-ConfigureSecret keeps the failing code of the put'

    $noSecret = New-Layout 'service-no-secret' $valid $true $true '{"name": "cfb", "private": true}' $serviceNoSecret
    $run = Invoke-Layout $noSecret
    Check ($run.Code -eq 4 -and $run.Output -match 'service verification failure' -and $run.Output -match 'secret is not active' -and $run.Output -notmatch 'deployed and verified') "a dashboard still answering 503 fails the check ($($run.Code)): $($run.Output)"
    $down = New-Layout 'service-down' $valid $true $true '{"name": "cfb", "private": true}' $serviceDown
    $run = Invoke-Layout $down
    Check ($run.Code -eq 4 -and $run.Output -match 'service verification failure' -and $run.Output -match '/v1/service answered 500') "an unhealthy service fails the check: $($run.Output)"

    $run = Invoke-Layout $base @() $fakePath @{ Secrets = 'npm error npx canceled due to missing packages and no YES option'; SecretsExit = 1 }
    Check ($run.Code -eq 1 -and -not $run.Put -and $run.Output -match 'secret-list failure' -and $run.Output -match 'missing packages') "a missing Wrangler package is reported as a failed list: $($run.Output)"

    $wranglerHere = $false
    $previousMetrics = $env:WRANGLER_SEND_METRICS
    $env:WRANGLER_SEND_METRICS = 'false'
    $realRoot = Join-Path $repo 'server\online\.wrangler'
    $hadCache = Test-Path -LiteralPath $realRoot
    try {
        Push-Location -LiteralPath (Join-Path $repo 'server\online')
        try { $null = & npx --no-install wrangler --version 2>&1; $wranglerHere = $LASTEXITCODE -eq 0 } catch { } finally { Pop-Location }
        foreach ($shellCase in @(@{ Name = 'PowerShell 7'; Exe = $shell }, @{ Name = 'Windows PowerShell 5.1'; Exe = $windowsShell })) {
            if (-not $wranglerHere -or -not (Test-Path -LiteralPath $shellCase.Exe)) { Write-Host "skipped: real Wrangler in $($shellCase.Name)"; continue }
            $real = "`$n = Get-Command npx; Set-Location -LiteralPath '$(Join-Path $repo 'server\online')'; " +
                    "'synthetic-stdin' | & `$n.Source --no-install wrangler --version; Write-Output ('CODE=' + `$LASTEXITCODE + ' SRC=' + `$n.Source)"
            $run = Invoke-Layout $base @() $env:PATH @{ Exe = $shellCase.Exe; Command = $real }
            Check ($run.Output -match '\d+\.\d+\.\d+' -and $run.Output -match 'CODE=0 ') "$($shellCase.Name): the installed Wrangler starts through the call operator with piped input: $($run.Output)"
            $dry = "& '$(Join-Path $repo 'tools\worker.ps1')' -DryRun; Write-Output ('CODE=' + `$LASTEXITCODE)"
            $run = Invoke-Layout $base @() $env:PATH @{ Exe = $shellCase.Exe; Command = $dry }
            Check ($run.Output -match 'CODE=0' -and $run.Output -match 'bundle checked') "$($shellCase.Name): worker.ps1 -DryRun runs the installed Wrangler for real, uploading nothing: $($run.Output)"
        }
        if (-not $hadCache -and (Test-Path -LiteralPath $realRoot) -and [IO.Path]::GetFullPath($realRoot) -eq (Join-Path $repo 'server\online\.wrangler')) {
            Remove-Item -LiteralPath $realRoot -Recurse -Force
        }
    } finally {
        $env:WRANGLER_SEND_METRICS = $previousMetrics
    }

    foreach ($shellCase in @(@{ Name = 'PowerShell 7'; Exe = $shell }, @{ Name = 'Windows PowerShell 5.1'; Exe = $windowsShell })) {
        if (-not (Test-Path -LiteralPath $shellCase.Exe)) { Write-Host "skipped: $($shellCase.Name) is not installed"; continue }
        $banner = "$([char]0x26C5)$([char]0xFE0F) wrangler 4 $([char]0x2500)$([char]0x2500) ca$([char]0xE7)$([char]0xE3)o $([char]::ConvertFromUtf32(0x1F510))`n"
        $run = Invoke-Layout $base @('-DryRun') $fakePath @{ Exe = $shellCase.Exe; Banner = $banner }
        Check ($run.Code -eq 0 -and $run.Output.Contains($banner.TrimEnd())) "$($shellCase.Name): the UTF-8 banner reaches the terminal unchanged: $($run.Output)"
        $first = Invoke-Layout $base @() $fakePath @{ Exe = $shellCase.Exe; Secrets = $absent; Stdin = "$accented`n$accented`n" }
        Check ($first.Code -eq 0 -and $first.Put -and $first.PutInput.Trim() -eq $accented) "$($shellCase.Name): the first deployment sets the secret through standard input ($($first.Code)): $($first.Output)"
        $command = "[Console]::OutputEncoding = [Text.Encoding]::GetEncoding(437); `$global:OutputEncoding = [Text.Encoding]::ASCII; " +
                   "& '$(Join-Path $base 'tools\worker.ps1')' -DryRun | Out-Null; " +
                   "Write-Output ('OUT=' + [Console]::OutputEncoding.CodePage + ' PS=' + `$global:OutputEncoding.CodePage + ' CODE=' + `$LASTEXITCODE)"
        $run = Invoke-Layout $base @() $fakePath @{ Exe = $shellCase.Exe; Command = $command }
        Check ($run.Output -match 'OUT=437 PS=20127 CODE=0') "$($shellCase.Name): the encodings and the exit code are restored: $($run.Output)"
    }

    $caller = Join-Path $root 'caller'
    $null = New-Item -ItemType Directory -Path $caller
    $command = "Set-Location -LiteralPath '$caller'; & '$(Join-Path $base 'tools\worker.ps1')' -DryRun | Out-Null; " +
               "Write-Output ('LOC=' + (Get-Location).Path); Write-Output ('CODE=' + `$LASTEXITCODE)"
    $run = Invoke-Layout $base @() $fakePath @{ Command = $command }
    Check ($run.Output -match "LOC=$([regex]::Escape($caller))" -and $run.Output -match 'CODE=0') "the caller's folder is kept and the exit code reaches a calling script: $($run.Output)"
    $run = Invoke-Layout $base @() $fakePath @{ Command = $command; NpxExit = 5 }
    Check ($run.Output -match "LOC=$([regex]::Escape($caller))" -and $run.Output -match 'CODE=5') "a failure keeps the caller's folder too: $($run.Output)"

    $run = Invoke-Layout $base @('-DryRun') $system
    Check ($run.Code -eq 1 -and $run.Output -match 'npx not found') "a missing npx is reported: $($run.Output)"

    foreach ($flag in @('-Stage', '-AcceptTransfer', '-Status', '-Sync')) {
        $arguments = if ($flag -eq '-Stage') { @('-Stage', '1') } else { @($flag) }
        $run = Invoke-Layout $base $arguments
        Check ($run.Code -ne 0 -and [string]::IsNullOrEmpty($run.Npx)) "$flag no longer exists and starts nothing"
    }

    $transfer = $valid + "`n[[migrations]]`ntag = `"cfb-v1`"`n`n  [[migrations.transferred_classes]]`n  from = `"CfbReportsObject`"`n  from_script = `"cfb-reports`"`n  to = `"CfbReportsObject`"`n"
    foreach ($case in @(
            @{ Name = 'no-config'; Config = $null; Entry = $true; Folder = $true; Message = 'missing .*wrangler\.toml' },
            @{ Name = 'no-main'; Config = "name = `"cfb`"`n"; Entry = $true; Folder = $true; Message = 'names no main entry point' },
            @{ Name = 'no-name'; Config = "main = `"src/worker.js`"`n"; Entry = $true; Folder = $true; Message = 'does not name the cfb Worker' },
            @{ Name = 'old-online'; Config = $valid.Replace('"cfb"', '"cfb-online"'); Entry = $true; Folder = $true; Message = 'does not name the cfb Worker' },
            @{ Name = 'old-reports'; Config = $valid.Replace('"cfb"', '"cfb-reports"'); Entry = $true; Folder = $true; Message = 'does not name the cfb Worker' },
            @{ Name = 'old-lobby'; Config = $valid.Replace('"cfb"', '"cfb-lobby"'); Entry = $true; Folder = $true; Message = 'does not name the cfb Worker' },
            @{ Name = 'transfer'; Config = $transfer; Entry = $true; Folder = $true; Message = 'transfers, renames or deletes' },
            @{ Name = 'no-entry'; Config = $valid; Entry = $false; Folder = $true; Message = 'missing .*worker\.js, the entry point' },
            @{ Name = 'outside'; Config = "name = `"cfb`"`nmain = `"../outside.js`"`n"; Entry = $true; Folder = $true; Message = 'is outside' },
            @{ Name = 'no-package'; Config = $valid; Entry = $true; Folder = $true; Package = ''; Message = 'missing .*package\.json' },
            @{ Name = 'dependencies'; Config = $valid; Entry = $true; Folder = $true; Package = '{"dependencies": {"left-pad": "1.0.0"}}'; Message = 'declares dependencies' },
            @{ Name = 'no-folder'; Config = $null; Entry = $false; Folder = $false; Message = 'missing folder' })) {
        $package = if ($case.ContainsKey('Package')) { $case.Package } else { '{"name": "cfb", "private": true}' }
        $layout = New-Layout $case.Name $case.Config $case.Entry $case.Folder $package
        if ($case.Name -eq 'outside') { Set-Content -LiteralPath (Join-Path $layout 'server\outside.js') -Value '' }
        $run = Invoke-Layout $layout
        Check ($run.Code -eq 1) "$($case.Name): refused ($($run.Code))"
        Check ($run.Output -match $case.Message) "$($case.Name): says why: $($run.Output)"
        Check ([string]::IsNullOrEmpty($run.Npx)) "$($case.Name): npx is never started"
    }

    $text = Get-Content -Raw -LiteralPath $source
    foreach ($secret in @('CLOUDFLARE_API_TOKEN', 'account_id', 'Bearer ', 'workers.dev', 'CFB_DASHBOARD_TOKEN =')) {
        Check (-not $text.Contains($secret)) "the script holds no $secret"
    }
    foreach ($obsolete in @('AcceptTransfer', 'Stage', 'Sync', 'deploy_status', 'node ')) {
        Check (-not $text.Contains($obsolete)) "the script holds no $obsolete"
    }
    Check ($text.Contains('$text | & $npx.Source @arguments') -and $text.Contains('''secret'', ''put'', $secretName, ''--name'', $workerName')) 'the secret goes to wrangler secret put through standard input, with no value argument'
    Check ($text -notmatch 'ProcessStartInfo|Process\]::Start') 'no direct process start: npx.ps1 is run by the call operator, as the deployment is'
    Check ($text -notmatch '(?i)--value|\bConvertFrom-SecureString|Set-Content|Out-File|Add-Content|Start-Transcript') 'the script writes and prints no password'
    $config = Get-Content -Raw -LiteralPath (Join-Path $repo 'server\online\wrangler.toml')
    Check ($config -match '(?m)^name = "cfb"$') "the repository's Worker is Catherine's own, cfb"
    Check ($config -match '(?m)^main = "src/worker\.js"$') 'the repository Worker names its entry point'
    Check ($config -match '(?m)^new_sqlite_classes = \["CfbLobbyObject", "CfbReportsObject"\]$') 'both Durable Object classes are created fresh and SQLite-backed'
    Check (Test-Path -LiteralPath (Join-Path $repo 'server\online\src\worker.js') -PathType Leaf) 'the entry point exists'
    $body = $config -replace '(?m)^#.*$', ''
    Check (-not ($body -match '(?i)dcp|alienation|account_id|routes?\s*=|zone|transferred_classes|from_script|ARCHIVE|cfb-online|cfb-reports|DASHBOARD_TOKEN')) 'the Worker configuration names no other project, account, route, transfer or secret'
    $cmake = Get-Content -Raw -LiteralPath (Join-Path $repo 'CMakeLists.txt')
    Check ($cmake -match '(?m)^set\(CFB_ONLINE_SERVICE_URL\s+"https://[^"/]+"') 'CMakeLists.txt gives the service address the script checks'
    Check (-not (Test-Path -LiteralPath (Join-Path $repo 'tools\lobby-worker.ps1'))) 'one deployment script: tools\lobby-worker.ps1 is gone'
    foreach ($gone in 'server\online\wrangler.stage1.toml', 'server\online\wrangler.stage2.toml', 'server\online\tools\migrate.mjs', 'server\online\tools\deploy_status.mjs', 'server\online\src\reports\migration.js') {
        Check (-not (Test-Path -LiteralPath (Join-Path $repo $gone))) "$gone is gone"
    }
} finally {
    foreach ($job in $script:Listeners) {
        Stop-Job -Job $job -ErrorAction SilentlyContinue
        Remove-Job -Job $job -Force -ErrorAction SilentlyContinue
    }
    if ((Split-Path -Parent $root).TrimEnd('\') -eq $temp.TrimEnd('\') -and (Split-Path -Leaf $root) -like 'cfb-worker-script-tests-*') {
        Remove-Item -LiteralPath $root -Recurse -Force -ErrorAction SilentlyContinue
    }
}

Write-Host "$($script:Checks) checks, $($script:Failures) failures"
if ($script:Failures -ne 0) { exit 1 }
exit 0
