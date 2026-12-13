[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$ConfigDirectory,
    [string]$StopFile
)

$ErrorActionPreference = 'Stop'
$Config = (Resolve-Path -LiteralPath $ConfigDirectory).ProviderPath
$Logs = [IO.Directory]::CreateDirectory((Join-Path $Config 'logs')).FullName
$StopPath = if ($StopFile) { $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($StopFile) }
if ($StopPath -and (Test-Path -LiteralPath $StopPath)) { throw 'Use a new stop file path for each run.' }

$Processes = [Collections.Generic.List[Diagnostics.Process]]::new()
try {
    foreach ($Role in 'turn', 'hub') {
        $Executable = (Get-Item -LiteralPath (Join-Path $PSScriptRoot "bin\lanremote-$Role.exe")).FullName
        $Settings = (Get-Item -LiteralPath (Join-Path $Config "$Role.conf")).FullName
        $Worker = Start-Process -FilePath $Executable -ArgumentList ('--config "' + $Settings + '"') `
            -WorkingDirectory $Config -WindowStyle Hidden -PassThru `
            -RedirectStandardOutput (Join-Path $Logs "$Role.stdout.log") `
            -RedirectStandardError (Join-Path $Logs "$Role.stderr.log")
        $null = $Worker.Handle
        $Processes.Add($Worker)
    }
    Write-Host "LanRemote Hub and TURN launched. Logs are in $Logs. Press Ctrl+C to stop."
    while (!$StopPath -or !(Test-Path -LiteralPath $StopPath)) {
        foreach ($Worker in $Processes) {
            if ($Worker.HasExited) {
                throw "$($Worker.Id) exited with code $($Worker.ExitCode). See $Logs."
            }
        }
        Start-Sleep -Milliseconds 250
    }
} finally {
    for ($Index = $Processes.Count - 1; $Index -ge 0; --$Index) {
        $Worker = $Processes[$Index]
        try {
            if (!$Worker.HasExited) {
                $Worker.Kill()
                $Worker.WaitForExit()
            }
        } catch {
            Write-Warning "Could not stop process $($Worker.Id). $($_.Exception.Message)"
        } finally {
            $Worker.Dispose()
        }
    }
}
