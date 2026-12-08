param(
    [Parameter(Mandatory)] [string] $BaselineBin,
    [Parameter(Mandatory)] [string] $CandidateBin,
    [Parameter(Mandatory)] [string] $Output,
    [ValidateRange(1, 100)] [int] $Pairs = 10,
    [string[]] $Only,
    [switch] $CorrectnessOnly
)

$ErrorActionPreference = 'Stop'
$sides = @((Resolve-Path $BaselineBin), (Resolve-Path $CandidateBin))
$cases = @(
    @{Name='pcps_map'; Exe='ngene_acquisition_tests'; Args=@('--verify-pcps')},
    @{Name='gps_acquisition'; Exe='ngene_acquisition_tests'; Args=@()},
    @{Name='l1c_3tap'; Exe='ngene_tracking_throughput'; Args=@(10000000,9,4,150,1,0,0,0,1)},
    @{Name='l1c_9tap'; Exe='ngene_tracking_throughput'; Args=@(10000000,9,4,150,1,0,0,1,1)},
    @{Name='ci8_quantized'; Exe='ngene_tracking_throughput'; Args=@(10000000,9,4,150,1,0,0,0,0,0,8)},
    @{Name='native_ci16'; Exe='ngene_tracking_throughput'; Args=@(10000000,9,4,150,1,0,0,0,0,1)},
    @{Name='beidou_fixture'; Exe='ngene_beidou_bcnv1_tests'; Args=@()}
)
if ($Only) { $cases = @($cases | Where-Object { $_.Name -in $Only }) }
if (!$cases.Count) { throw 'No benchmark cases selected.' }
'case,pair,side,milliseconds' | Set-Content $Output
$lastPair = if ($CorrectnessOnly) { 0 } else { $Pairs }
foreach ($case in $cases) {
    for ($pair = 0; $pair -le $lastPair; $pair++) {
        $first = $pair % 2
        $firstSignature = $null
        foreach ($index in @($first, (1 - $first))) {
            $bin = $sides[$index]
            $argsForCase = $case.Args
            if ($CorrectnessOnly -and $case.Exe -eq 'ngene_tracking_throughput') {
                while ($argsForCase.Count -lt 12) { $argsForCase += 0 }
                $argsForCase += 1
            }
            $timer = [Diagnostics.Stopwatch]::StartNew()
            $result = & "$bin/$($case.Exe).exe" @argsForCase
            $timer.Stop()
            if ($LASTEXITCODE) { throw "$($case.Name) $index failed: $result" }
            $signature = "$result" -replace 'elapsed=\S+ real_time_ratio=\S+',''
            if ($null -eq $firstSignature) { $firstSignature = $signature }
            elseif ($firstSignature -cne $signature) { throw "Different $($case.Name) results: $firstSignature / $signature" }
            elseif ($CorrectnessOnly) { "$($case.Name) $signature" | Add-Content $Output }
            $duration = $timer.Elapsed.TotalMilliseconds
            if ("$result" -match 'elapsed=(\S+)s') {
                $duration = [double]::Parse($Matches[1], [Globalization.CultureInfo]::InvariantCulture) * 1000
            }
            if ($pair) {
                $time = $duration.ToString('F3', [Globalization.CultureInfo]::InvariantCulture)
                "$($case.Name),$pair,$index,$time" | Add-Content $Output
            }
        }
    }
    Write-Output "Completed $($case.Name)"
}
