# Loopback integration test for sosip --headless.
# Starts a callee on 127.0.0.1:5061 and a caller on 127.0.0.1:5060 as two
# sosip.exe processes, waits for both to exit, and checks exit codes.
# All addresses are 127.0.0.1 only. Run from the repo root with pwsh:
#   pwsh -File tests/integration/loopback.ps1 [-Audio wasapi|ausine]
param(
    [ValidateSet('wasapi', 'ausine')]
    [string]$Audio = 'wasapi',
    [int]$TimeoutMs = 10000,
    [string]$CallerSource = '',
    [string]$CallerPlayer = '',
    [string]$CalleeSource = '',
    [string]$CalleePlayer = '',
    # Negative case: pass a bogus caller source and require the
    # fallback warning in the caller log while the call still passes.
    [switch]$BogusCallerSource
)

$ErrorActionPreference = 'Stop'
$Root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$Exe = Join-Path $Root 'build\sosip.exe'

if (-not (Test-Path $Exe)) {
    Write-Host "FAIL: $Exe not found. Build first with build.ps1."
    exit 1
}

$LogDir = Join-Path $Root '.dev\loopback'
New-Item -ItemType Directory -Force -Path $LogDir | Out-Null
$Stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$CalleeLog = Join-Path $LogDir "callee-$Audio-$Stamp.log"
$CallerLog = Join-Path $LogDir "caller-$Audio-$Stamp.log"
$CalleeErr = Join-Path $LogDir "callee-$Audio-$Stamp.err.log"
$CallerErr = Join-Path $LogDir "caller-$Audio-$Stamp.err.log"

if ($BogusCallerSource) { $CallerSource = 'bogus-id' }
if ($Audio -eq 'ausine' -and ($CallerSource -or $CallerPlayer -or $CalleeSource -or $CalleePlayer)) {
    Write-Host 'FAIL: device parameters require -Audio wasapi.'
    exit 1
}
$calleeArgs = @('--headless', '--role', 'callee', '--port', '5061',
                '--peer', 'sip:alice@127.0.0.1:5060',
                '--timeout-ms', "$TimeoutMs", '--audio', $Audio)
if ($CalleeSource) { $calleeArgs += @('--audio-source', $CalleeSource) }
if ($CalleePlayer) { $calleeArgs += @('--audio-player', $CalleePlayer) }
$callerArgs = @('--headless', '--role', 'caller', '--port', '5060',
                '--peer', 'sip:bob@127.0.0.1:5061',
                '--timeout-ms', "$TimeoutMs", '--audio', $Audio)
if ($CallerSource) { $callerArgs += @('--audio-source', $CallerSource) }
if ($CallerPlayer) { $callerArgs += @('--audio-player', $CallerPlayer) }

$callee = $null
$caller = $null
try {
    Write-Host "Starting callee (127.0.0.1:5061, audio=$Audio) ..."
    $callee = Start-Process -FilePath $Exe -ArgumentList $calleeArgs `
        -RedirectStandardOutput $CalleeLog -RedirectStandardError $CalleeErr `
        -PassThru -NoNewWindow
    # Give the callee a moment to bind before the caller dials.
    Start-Sleep -Milliseconds 500

    Write-Host "Starting caller (127.0.0.1:5060, audio=$Audio) ..."
    $caller = Start-Process -FilePath $Exe -ArgumentList $callerArgs `
        -RedirectStandardOutput $CallerLog -RedirectStandardError $CallerErr `
        -PassThru -NoNewWindow

    $deadline = (Get-Date).AddSeconds(($TimeoutMs / 1000) + 30)
    while (-not ($caller.HasExited -and $callee.HasExited)) {
        if ((Get-Date) -gt $deadline) {
            Write-Host 'FAIL: processes did not exit within the deadline.'
            foreach ($p in @($caller, $callee)) {
                if ($p -and -not $p.HasExited) { Stop-Process -Id $p.Id }
            }
            exit 1
        }
        Start-Sleep -Milliseconds 200
    }
} catch {
    Write-Host "FAIL: $($_.Exception.Message)"
    foreach ($p in @($caller, $callee)) {
        if ($p -and -not $p.HasExited) { Stop-Process -Id $p.Id }
    }
    exit 1
}

Write-Host "Callee exit code: $($callee.ExitCode) (log: $CalleeLog)"
Write-Host "Caller exit code: $($caller.ExitCode) (log: $CallerLog)"
foreach ($log in @($CalleeLog, $CallerLog, $CalleeErr, $CallerErr)) {
    if (Test-Path $log) {
        Write-Host "--- $log ---"
        Get-Content $log
    }
}

# Assertions on the logs: exit 0 on both sides, no WASAPI GetDevice
# failure, and RTP established on both sides. The bogus-source case
# additionally requires the fallback warning in the caller log.
$allLogs = @()
foreach ($log in @($CalleeLog, $CallerLog, $CalleeErr, $CallerErr)) {
    if (Test-Path $log) { $allLogs += Get-Content $log -Raw }
}
$combined = ($allLogs -join "`n")
$failures = @()
if ($caller.ExitCode -ne 0 -or $callee.ExitCode -ne 0) {
    $failures += "exit codes caller=$($caller.ExitCode) callee=$($callee.ExitCode)"
}
if ($combined -match 'GetDevice failed') { $failures += '"GetDevice failed" found in logs' }
if (-not ((Get-Content $CallerLog -Raw) -match 'BEVENT_CALL_RTPESTAB')) { $failures += 'caller log missing BEVENT_CALL_RTPESTAB' }
if (-not ((Get-Content $CalleeLog -Raw) -match 'BEVENT_CALL_RTPESTAB')) { $failures += 'callee log missing BEVENT_CALL_RTPESTAB' }
if ($BogusCallerSource -and -not ((Get-Content $CallerLog -Raw) -match 'WARNING: unknown audio device bogus-id .*falling back to default')) {
    $failures += 'caller log missing fallback warning for bogus-id'
}

if ($failures.Count -eq 0) {
    Write-Host "PASS: loopback call with audio=$Audio succeeded."
    exit 0
}
Write-Host "FAIL: loopback call with audio=$Audio failed: $($failures -join '; ')"
exit 1
