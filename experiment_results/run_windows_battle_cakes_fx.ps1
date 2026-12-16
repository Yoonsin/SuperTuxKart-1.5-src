param([int[]]$Totals = @(80, 100, 120, 140), [string]$Fx = "0.1", [int]$Runs = 10)
# Windows, vsync on, display 144 Hz: battle mode (Free-For-All, stadium), 8 karts (all AI),
# only 8 bonus boxes, in the arena center. N cakes in all, spread over the karts
# 2 m behind every kart (rows from the kart back, cakes side by side in each row):
#   80: 10 each, rows 3,3,4          100: 12 each, rows 4,4,4 (+1 in a 4th row for 4 random karts)
#   120: 15 each, rows 5,5,5         140: 17 each, rows 5,5,5,2 (+1 in a 5th row for 4 random karts)
# 0.3x size (model and collision shape), 0.21 m apart, cake explosion brightness $Fx.
# Base 20 s, load 80 s. Output: windows_battle_cakes<N>_fx<Fx>/runNN, progress.log. Re-running resumes.
$ErrorActionPreference = "Continue"
$exe = Join-Path $PSScriptRoot "..\build\bin\Release\supertuxkart.exe"
$rows = @{ 80 = "3,3,4"; 100 = "4,4,4,1"; 120 = "5,5,5"; 140 = "5,5,5,2,1" }
foreach ($n in $Totals) {
    $root = "C:/logs/experiment_results/windows_battle_cakes${n}_fx$Fx"
    New-Item -ItemType Directory -Force $root | Out-Null
    $log = Join-Path $root "progress.log"
    for ($i = 1; $i -le $Runs; $i++) {
        $dir = Join-Path $root ("run{0:D2}" -f $i)
        if (Get-ChildItem $dir -Filter "*.csv" -ErrorAction SilentlyContinue) { continue }
        New-Item -ItemType Directory -Force $dir | Out-Null
        $start = Get-Date
        $p = Start-Process $exe -WorkingDirectory (Split-Path $exe) -PassThru -ArgumentList `
            "--race-now --frame-load-arena=stadium --numkarts=8 --frame-load-log --frame-load-total-cakes=$n --frame-load-per-kart-rows=$($rows[$n]) --frame-load-cake-scale=0.3 --frame-load-per-kart-gap=0.21 --frame-load-center-boxes=8 --frame-load-cake-fx=$Fx --frame-load-sec=80 --frame-load-log-dir=$dir"
        if (-not $p.WaitForExit(300000)) { $p.Kill(); $status = "KILLED" } else { $status = "exit $($p.ExitCode)" }
        "$(Get-Date -Format s)  $dir  $status  $([int]((Get-Date) - $start).TotalSeconds)s" | Add-Content $log
    }
    "$(Get-Date -Format s)  ALL DONE" | Add-Content $log
}
