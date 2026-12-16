#requires -Version 5.1
# No GUI or product processes. Measure-WindowsWorkspace only defines its functions.
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot '../../../Scripts/Measure-WindowsWorkspace.ps1')

$Log = [IO.Path]::GetTempFileName()
$Writer = $null
$Cuts = 0
try {
    $Writer = [IO.File]::Open($Log, [IO.FileMode]::Truncate, [IO.FileAccess]::Write, [IO.FileShare]::Read)
    $Expected = [Collections.Generic.List[string]]::new()
    for ($I = 0; $I -lt 16; ++$I) {
        $Line = "sample $I $([char](0x6587 + $I))"
        $Eol = if ($I % 2) { [Environment]::NewLine } else { [string][char]10 }
        $Bytes = [Text.Encoding]::UTF8.GetBytes($Line + $Eol)
        for ($J = 0; $J -lt $Bytes.Length; ++$J) {
            $Writer.WriteByte($Bytes[$J])
            $Writer.Flush()
            if ($J + 1 -eq $Bytes.Length) { $Expected.Add($Line) }
            $Read = @(Read-ProductLog $Log)
            $Last = @(Read-ProductLog $Log -LastLine)
            if ($Read.Count -ne $Expected.Count -or ($Read -join '|') -cne ($Expected -join '|') -or
                $Last.Count -ne [math]::Min(1, $Expected.Count) -or
                ($Last.Count -and $Last[0] -cne $Expected[$Expected.Count - 1])) {
                throw "Log read crossed an incomplete line at $I/$J"
            }
            ++$Cuts
        }
    }
} finally {
    if ($Writer) { $Writer.Dispose() }
    Remove-Item -LiteralPath $Log -Force
}

$Random = [Random]::new(0x4c523532)
$Trials = [Collections.Generic.List[object]]::new()
$Valid = [Collections.Generic.List[int]]::new()
$Round = 0
foreach ($A in 'foreground','background','mixed') {
    foreach ($B in 'foreground','background','mixed') {
        ++$Round
        $Trials.Add([ordered]@{round=$Round; variant='candidate'; foreground=$A})
        $Trials.Add([ordered]@{round=$Round; variant='legacy'; foreground=$B})
        if ($A -eq $B -and $A -ne 'mixed') { $Valid.Add($Round) }
    }
}
foreach ($Count in 1,2,3) {
    ++$Round
    for ($I = 0; $I -lt $Count; ++$I) {
        $Trials.Add([ordered]@{round=$Round; variant='candidate'; foreground='foreground'})
    }
}
for ($Trial = 0; $Trial -lt 64; ++$Trial) {
    for ($I = $Trials.Count - 1; $I -gt 0; --$I) {
        $J = $Random.Next($I + 1)
        $Trials[$I], $Trials[$J] = $Trials[$J], $Trials[$I]
    }
    $Matched = @(Get-MatchedIdleTrials $Trials)
    if ($Matched.Count -ne 2 * $Valid.Count) { throw "Unexpected pair count in shuffle $Trial" }
    foreach ($Variant in 'candidate','legacy') {
        $Rounds = @($Matched | Where-Object { $_.variant -eq $Variant } | ForEach-Object { $_.round } | Sort-Object)
        if (($Rounds -join ',') -ne ($Valid -join ',')) { throw "Mispaired $Variant at shuffle $Trial" }
    }
    $Numbers = @(0..$Trial | Sort-Object { $Random.Next() })
    if ((Get-ProductMedian $Numbers) -ne ($Trial / 2)) { throw "Median of 0..$Trial" }
}
"PowerShell $($PSVersionTable.PSVersion): $Cuts partial byte writes, 64 ordered-dictionary shuffles and medians passed"
