# Integration test for sosip --headless --register against a fake registrar.
# All traffic is 127.0.0.1 only. Passwords are fed via stdin, never argv.
#   pwsh -File tests/integration/register.ps1 [-Mode 200|401|403|unreachable]
# With no -Mode, runs all cases and exits non-zero if any case fails.
param(
    [ValidateSet('200', '401', '403', 'unreachable')]
    [string]$Mode = ''
)

$ErrorActionPreference = 'Stop'
$Root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$Exe = Join-Path $Root 'build\sosip.exe'
$Fake = Join-Path $PSScriptRoot 'fake_registrar.py'
$Python = (Get-Command python -ErrorAction SilentlyContinue).Source
if (-not $Python) { $Python = (Get-Command python3 -ErrorAction SilentlyContinue).Source }
$LogDir = Join-Path $Root '.dev\register'
New-Item -ItemType Directory -Force -Path $LogDir | Out-Null

if (-not (Test-Path $Exe)) {
    Write-Host "FAIL: $Exe not found. Build first with build.ps1."
    exit 1
}
if (-not $Python) {
    Write-Host 'FAIL: python not found on PATH.'
    exit 1
}

$Password = 'test-password-123'
$RegistrarPort = 5071
$ListenPort = 5060
$failures = 0

function Run-Case {
    param([string]$Name, [string]$Mode, [int]$RegistrarPort, [int]$ListenPort,
          [int]$ExpectedExit, [string]$ExpectPattern)
    $server = $null
    try {
        if ($Mode -ne 'unreachable') {
            $server = Start-Process -FilePath $Python -ArgumentList @($Fake, $Mode, "$RegistrarPort") `
                -PassThru -NoNewWindow -RedirectStandardOutput (Join-Path $LogDir "$Name.out.log") `
                -RedirectStandardError (Join-Path $LogDir "$Name.err.log")
            Start-Sleep -Milliseconds 700
            if ($server.HasExited) {
                Write-Host "FAIL ${Name}: fake registrar exited early ($($server.ExitCode))"
                $script:failures = 1
                return
            }
        }
        $argsList = @('--headless', '--register',
                      '--server', '127.0.0.1', '--port', "$RegistrarPort",
                      '--login', 'alice', '--password-stdin',
                      '--listen-port', "$ListenPort", '--timeout-ms', '8000')
        $output = $Password | & $Exe @argsList 2>&1 | Out-String
        $exit = $LASTEXITCODE
        $joined = ($output -join "`n")
        Write-Host "${Name}: exit=$exit"
        if ($joined) { Write-Host $joined.TrimEnd() }
        $ok = ($exit -eq $ExpectedExit)
        if ($ExpectPattern -and $joined -notmatch $ExpectPattern) {
            Write-Host "FAIL ${Name}: output does not match /$ExpectPattern/"
            $ok = $false
        }
        if ($joined -match [regex]::Escape($Password)) {
            Write-Host "FAIL ${Name}: password leaked into output"
            $ok = $false
        }
        if ($ok) { Write-Host "PASS $Name" } else {
            Write-Host "FAIL $Name (expected exit $ExpectedExit)"
            $script:failures = 1
        }
    } finally {
        if ($server -and -not $server.HasExited) { Stop-Process -Id $server.Id }
        Start-Sleep -Milliseconds 300
    }
}

$cases = @(
    @{ Name = 'mode-200'; Mode = '200'; RegistrarPort = 5071; ListenPort = 5060; ExpectedExit = 0; ExpectPattern = '' },
    @{ Name = 'mode-401'; Mode = '401'; RegistrarPort = 5072; ListenPort = 5061; ExpectedExit = 1; ExpectPattern = 'AuthFailed' },
    @{ Name = 'mode-403'; Mode = '403'; RegistrarPort = 5073; ListenPort = 5062; ExpectedExit = 1; ExpectPattern = 'AuthFailed' },
    @{ Name = 'unreachable'; Mode = 'unreachable'; RegistrarPort = 5074; ListenPort = 5063; ExpectedExit = 1; ExpectPattern = 'Timeout|NetworkUnreachable' }
)
$selected = if ($Mode) { $cases | Where-Object { $_.Mode -eq $Mode } } else { $cases }
foreach ($case in $selected) {
    Run-Case @case
}
if ($script:failures -ne 0) {
    Write-Host 'FAIL: one or more register cases failed.'
    exit 1
}
Write-Host 'PASS: all register cases passed.'
exit 0
