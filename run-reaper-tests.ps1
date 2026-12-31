#Requires -Version 7.6
# Runs src/reallm_test.lua inside a portable REAPER, one REAPER process per test.
# The portable folder needs a configured reaper.ini with a working audio device. The tests share that
# folder and device, so they run one after another.
param(
    [Parameter(Mandatory)] [string] $ReaperDir,
    [Parameter(Mandatory)] [string] $PluginPath,
    [string] $Filter = '*',
    [int] $TimeoutSeconds = 45
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true

$reaper = Join-Path $ReaperDir 'reaper.exe'
$config = Join-Path $ReaperDir 'reaper.ini'
$script = Join-Path $PSScriptRoot 'src/reallm_test.lua'
# REAPER falls back to the user's real profile when its config file is missing or empty.
if (-not (Test-Path $config) -or (Get-Item $config).Length -eq 0) {
    throw "$config is missing or empty; start this REAPER once with -cfgfile and configure it"
}

Copy-Item $PluginPath (Join-Path $ReaperDir 'UserPlugins')
Copy-Item (Join-Path $PSScriptRoot 'src/reallm_test.jsfx') (Join-Path $ReaperDir 'Effects/reallm_test.jsfx')
$workDir = Join-Path ([IO.Path]::GetTempPath()) "reallm-tests-$PID"
New-Item -ItemType Directory $workDir | Out-Null
$monitoringFx = Join-Path $ReaperDir 'reaper-hwoutfx.ini'
# Still there from an earlier run when that run was killed; then it is the file to put back.
$savedMonitoringFx = "$monitoringFx.saved"
if ((Test-Path $monitoringFx) -and -not (Test-Path $savedMonitoringFx)) {
    Move-Item $monitoringFx $savedMonitoringFx
}

# When REAPER was ended while it loaded monitoring FX, it asks at the next start whether to load them offline.
function Clear-MonitoringFxFailure {
    $text = [Text.Encoding]::Latin1.GetString((Get-Content -Raw -AsByteStream $config)) # keeps every byte
    if ($text -match '(?m)^hwfx_failed=1') {
        $text = $text -replace '(?m)^hwfx_failed=1', 'hwfx_failed=0'
        Set-Content -AsByteStream -Path $config -Value ([Text.Encoding]::Latin1.GetBytes($text))
    }
}

# Runs the script until it writes $OutputFile, then ends that REAPER without saving its config.
function Invoke-Reaper([string] $OutputFile, [int] $TimeoutSeconds) {
    # REAPER keeps the monitoring FX that a test adds.
    if (Test-Path $monitoringFx) {
        Remove-Item $monitoringFx
    }
    Clear-MonitoringFxFailure
    $arguments = '-newinst', '-nosplash', '-cfgfile', "`"$config`"", "`"$script`""
    $process = Start-Process $reaper -ArgumentList $arguments -WorkingDirectory $ReaperDir -WindowStyle Minimized -PassThru
    try {
        $deadline = (Get-Date).AddSeconds($TimeoutSeconds)
        while ((Get-Date) -lt $deadline) {
            if ((Test-Path $OutputFile) -and (Get-Item $OutputFile).Length -gt 0) {
                return Get-Content -Raw $OutputFile
            }
            if ($process.HasExited) {
                return 'CRASH exit code 0x{0:X8}' -f $process.ExitCode
            }
            Start-Sleep -Milliseconds 100
        }
        return "TIMEOUT after $TimeoutSeconds s (hang or crash dialog)"
    } finally {
        if (-not $process.HasExited) {
            $process.Kill($true) # with the child processes that scan plug-ins
            $process.WaitForExit()
        }
    }
}

try {
    $env:REALLM_TEST_DIR = $workDir
    $env:REALLM_TEST_LIST = Join-Path $workDir 'list.txt'
    $names = (Invoke-Reaper $env:REALLM_TEST_LIST $TimeoutSeconds) -split "\r?\n"
    $env:REALLM_TEST_LIST = $null

    $failed = 0
    $selected = @($names | Where-Object { $_ -like $Filter })
    if ($selected.Count -eq 0) {
        throw "No test matches '$Filter'. REAPER returned: $names"
    }
    foreach ($name in $selected) {
        $env:REALLM_TEST_NAME = $name
        $env:REALLM_TEST_RESULT = Join-Path $workDir "$name.txt"
        $result = Invoke-Reaper $env:REALLM_TEST_RESULT $TimeoutSeconds
        if ($result -ne 'PASS') {
            $failed++
        }
        Write-Output "$($name.PadRight(58)) $result"
    }
    Write-Output "$($selected.Count - $failed) of $($selected.Count) passed"
} finally {
    $env:REALLM_TEST_DIR = $env:REALLM_TEST_LIST = $env:REALLM_TEST_NAME = $env:REALLM_TEST_RESULT = $null
    if (Test-Path $savedMonitoringFx) {
        Move-Item -Force $savedMonitoringFx $monitoringFx
    } elseif (Test-Path $monitoringFx) {
        Remove-Item $monitoringFx
    }
    Clear-MonitoringFxFailure
    Remove-Item -Recurse -Force $workDir
}
exit [int]($failed -gt 0)
