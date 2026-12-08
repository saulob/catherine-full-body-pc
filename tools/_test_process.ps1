# Runs the test executables of tools\test.ps1 so that a suite which fails, crashes, times out or never starts is named, with
# its exit code and last output, and never ends the script without a result. Each program gets a temporary folder of its
# own in TMP, TEMP and TMPDIR. Works in Windows PowerShell 5.1 and PowerShell 7.

. (Join-Path (Split-Path $PSScriptRoot -Parent) 'tests\support\test_temp_dir.ps1')

$script:DefaultTestSeconds = 600
$script:TestTailLines = 40

$script:ExceptionNames = @{
    'C0000005' = 'access violation'
    'C000001D' = 'illegal instruction'
    'C0000025' = 'noncontinuable exception'
    'C0000094' = 'integer divide by zero'
    'C00000FD' = 'stack overflow'
    'C0000135' = 'a required DLL was not found'
    'C0000139' = 'entry point not found in a DLL'
    'C0000142' = 'DLL initialization failed'
    'C0000374' = 'heap corruption'
    'C0000409' = 'fast fail (stack buffer overrun or abort)'
    'C000013A' = 'interrupted (Ctrl+C)'
    '80000003' = 'breakpoint'
}

function Format-ExitCode([long]$Code) {
    $unsigned = [uint32]($Code -band 0xFFFFFFFFL)
    $text = 'exit code {0}, 0x{1:X8}' -f $Code, $unsigned
    $key = '{0:X8}' -f $unsigned
    if ($script:ExceptionNames.ContainsKey($key)) { $text += ' (Windows exception: ' + $script:ExceptionNames[$key] + ')' }
    $text
}

function ConvertTo-TestArgumentString([string[]]$Arguments) {
    ($Arguments | ForEach-Object { if ($_ -match '[\s"]' -or $_ -eq '') { '"' + ($_ -replace '(\\*)"', '$1$1\"' -replace '(\\+)$', '$1$1') + '"' } else { $_ } }) -join ' '
}

# Only the processes this run started: the test and everything it started.
function Stop-TestProcessTree([System.Diagnostics.Process]$Process) {
    try { if (-not $Process.HasExited) { & taskkill.exe /PID $Process.Id /T /F *> $null } } catch { $null = $_ }
    try { if (-not $Process.HasExited) { $Process.Kill() } } catch { $null = $_ }
}

# A folder the cleanup refuses (a link or a locked file left inside) is kept and named.
function Remove-RunTemporaryFolder($Temporary) {
    if (-not (Test-Path -LiteralPath $Temporary.Path)) { return }
    try { Remove-TestTempDirectory $Temporary }
    catch { Write-Host "  temporary folder kept: $($Temporary.Path) ($($_.Exception.Message))" -ForegroundColor Yellow }
}

# Output goes to the console as it arrives. Result: Name, Code, Status (passed, failed, crashed, timeout, not started),
# Seconds, Tail (the last lines), Detail.
function Invoke-TestProcess([string]$Name, [string]$File, [string[]]$Arguments = @(), [int]$TimeoutSeconds = $script:DefaultTestSeconds,
                            [string]$WorkingDirectory = '') {
    $clock = [System.Diagnostics.Stopwatch]::StartNew()
    $tail = New-Object System.Collections.Generic.Queue[string]
    $result = [pscustomobject]@{ Name = $Name; Code = -1; Status = 'not started'; Seconds = 0.0; Tail = @(); Detail = '' }
    if (-not (Test-Path -LiteralPath $File -PathType Leaf) -and -not (Get-Command $File -ErrorAction SilentlyContinue)) {
        $result.Detail = "the program was not found: $File"
        return $result
    }
    $info = New-Object System.Diagnostics.ProcessStartInfo
    $info.FileName = $File
    $info.Arguments = ConvertTo-TestArgumentString $Arguments
    if ($WorkingDirectory) { $info.WorkingDirectory = $WorkingDirectory }
    $info.UseShellExecute = $false
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    $info.CreateNoWindow = $true
    try { $temporary = New-TestTempDirectory 'cfb-run' (Split-Path $PSScriptRoot -Parent) }
    catch {
        $result.Detail = "no isolated temporary folder: $($_.Exception.Message)"
        return $result
    }
    foreach ($variable in 'TMP', 'TEMP', 'TMPDIR') { $info.EnvironmentVariables[$variable] = $temporary.Path }
    try { $process = [System.Diagnostics.Process]::Start($info) }
    catch {
        $result.Detail = "could not start ${File}: $($_.Exception.Message)"
        Remove-RunTemporaryFolder $temporary
        return $result
    }
    $readers = @($process.StandardOutput, $process.StandardError)
    $pending = @($readers[0].ReadLineAsync(), $readers[1].ReadLineAsync())
    $timedOut = $false
    try {
        while ($pending[0] -or $pending[1]) {
            foreach ($slot in 0, 1) {
                while ($pending[$slot] -and $pending[$slot].IsCompleted) {
                    $line = $pending[$slot].Result
                    if ($null -eq $line) { $pending[$slot] = $null; break }
                    $pending[$slot] = $readers[$slot].ReadLineAsync()
                    Write-Host $line
                    $tail.Enqueue($line)
                    while ($tail.Count -gt $script:TestTailLines) { $null = $tail.Dequeue() }
                }
            }
            if ($clock.Elapsed.TotalSeconds -ge $TimeoutSeconds) { $timedOut = $true; break }
            $active = @($pending | Where-Object { $_ })
            if ($active.Count) { $null = [System.Threading.Tasks.Task]::WaitAny([System.Threading.Tasks.Task[]]$active, 200) }
        }
        if (-not $timedOut) {
            $remaining = [int][Math]::Max(1000, ($TimeoutSeconds - $clock.Elapsed.TotalSeconds) * 1000)
            if (-not $process.WaitForExit($remaining)) { $timedOut = $true }
        }
    } finally {
        if ($timedOut -or -not $process.HasExited) { Stop-TestProcessTree $process }
    }
    $result.Seconds = [Math]::Round($clock.Elapsed.TotalSeconds, 1)
    $result.Tail = $tail.ToArray()
    if ($timedOut) {
        $null = $process.WaitForExit(5000)
        $result.Status = 'timeout'
        $result.Detail = "no result within $TimeoutSeconds s; the process and its children were stopped"
    } else {
        $process.WaitForExit()
        $result.Code = $process.ExitCode
        $unsigned = [uint32]($result.Code -band 0xFFFFFFFFL)
        $result.Status = if ($result.Code -eq 0) { 'passed' } elseif ($unsigned -ge [uint32]3221225472 -or $unsigned -eq [uint32]2147483651) { 'crashed' } else { 'failed' }
        $result.Detail = Format-ExitCode $result.Code
    }
    $process.Dispose()
    Remove-RunTemporaryFolder $temporary
    $result
}

function Write-TestFailure($Result) {
    Write-Host ''
    Write-Host "TEST SUITE $($Result.Status.ToUpperInvariant()): $($Result.Name) - $($Result.Detail) after $($Result.Seconds) s" -ForegroundColor Red
    if ($Result.Tail.Count) {
        Write-Host '  last output:' -ForegroundColor Red
        foreach ($line in $Result.Tail | Select-Object -Last 15) { Write-Host "    $line" -ForegroundColor Red }
    } else {
        Write-Host '  the suite printed nothing' -ForegroundColor Red
    }
}

# Every suite with its outcome, then the overall result. Returns 0 only when every suite passed.
function Write-TestSummary($Results) {
    $all = New-Object System.Collections.Generic.List[object]
    foreach ($item in $Results) { $all.Add($item) }
    $bad = @($all | Where-Object { $_.Status -ne 'passed' })
    Write-Host ''
    Write-Host "==> Test suites: $($all.Count - $bad.Count) of $($all.Count) passed"
    foreach ($item in $bad) { Write-Host "  [$($item.Status)] $($item.Name): $($item.Detail)" -ForegroundColor Red }
    if ($bad.Count) { Write-Host "TEST RESULT: FAILED ($($bad.Count) of $($all.Count) suites did not pass)" -ForegroundColor Red; return 1 }
    Write-Host "TEST RESULT: ALL $($all.Count) SUITES PASSED" -ForegroundColor Green
    return 0
}
