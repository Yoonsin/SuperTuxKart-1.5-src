# Windows, vsync on, display 144 Hz: experiment 2, 100 cakes 30 m in front of the kart (--frame-load-distance=30), 80 s load,
# load phase (--frame-load-sec=80), 10 runs per item count, each run in
#   windows_load80\exp2_frame_load\items<N>\runNN
# No CSV -> one retry; first run below MIN_FPS -> stop. Progress: windows_load80\progress.log
$ErrorActionPreference = "Continue"
$root    = "C:/logs/experiment_results/windows_load80_front30"
$exe     = Join-Path $PSScriptRoot "..\build\bin\Release\supertuxkart.exe"
$runs    = 10
$min_fps = 130
New-Item -ItemType Directory -Force $root | Out-Null
$log     = Join-Path $root "progress.log"

function Log($text) { "$(Get-Date -Format s)  $text" | Add-Content $log }

# Real fps of the 20 s base phase, 0: no CSV
function Get-Fps($dir) {
    $csv = Get-ChildItem $dir -Filter "*.csv" | Select-Object -First 1
    if (-not $csv) { return 0 }
    return @(Import-Csv $csv.FullName | Where-Object phase -eq "base").Count / 20.0
}

$check = $true
foreach ($items in 100) {
    for ($i = 1; $i -le $runs; $i++) {
        $dir = Join-Path $root ("exp2_frame_load\items{0}\run{1:D2}" -f $items, $i)
        if (Get-ChildItem $dir -Filter "*.csv" -ErrorAction SilentlyContinue) { continue }   # resume
        $fps = 0
        for ($try = 1; $try -le 2 -and $fps -eq 0; $try++) {
            if (Test-Path $dir) { Remove-Item -Recurse -Force $dir }
            New-Item -ItemType Directory -Force $dir | Out-Null
            $start = Get-Date
            $p = Start-Process $exe -WorkingDirectory (Split-Path $exe) -PassThru -ArgumentList `
                "--race-now --track=lighthouse --numkarts=8 --laps=10 --frame-load-log --frame-load-items=$items --frame-load-sec=80 --frame-load-distance=30 --frame-load-log-dir=$dir"
            if (-not $p.WaitForExit(300000)) { $p.Kill(); $status = "KILLED" } else { $status = "exit $($p.ExitCode)" }
            $fps = [math]::Round((Get-Fps $dir), 2)
            Log "$dir  $status  $([int]((Get-Date) - $start).TotalSeconds)s  fps=$fps  try=$try"
        }
        if ($check -and $fps -lt $min_fps) { Log "STOPPED: first run fps=$fps"; exit 1 }
        $check = $false
    }
}
Log "ALL DONE"
