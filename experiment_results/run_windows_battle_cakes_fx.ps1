param([int[]]$Totals = @(80, 120, 160, 200), [string]$Fx = "0.1", [int]$Runs = 10)
# Stadium Free-For-All, eight Tux karts on a fixed path and no pickup items.
# Cakes are placed in rows of five behind each kart.
# 0.3x size (model and collision shape), 0.21 m apart, cake explosion brightness $Fx.
# Base 20 s, load 80 s. Each run has its own output folder and can be resumed.
$ErrorActionPreference = "Continue"
$exe = Join-Path $PSScriptRoot "..\build\bin\Release\supertuxkart.exe"
foreach ($n in $Totals) {
    $root = "C:/logs/experiment_results/windows_battle_cakes${n}_fx${Fx}_fixed_path"
    New-Item -ItemType Directory -Force $root | Out-Null
    $log = Join-Path $root "progress.log"
    for ($i = 1; $i -le $Runs; $i++) {
        $dir = Join-Path $root ("run{0:D2}" -f $i)
        if (Get-ChildItem $dir -Filter "*.csv" -ErrorAction SilentlyContinue) { continue }
        New-Item -ItemType Directory -Force $dir | Out-Null
        $start = Get-Date
        $testArguments = @(
            "--race-now", "--frame-load-arena=stadium", "--frame-load-fixed-path",
            "--numkarts=8", "--kart=tux", "--ai=tux,tux,tux,tux,tux,tux,tux",
            "--frame-load-log", "--frame-load-total-cakes=$n", "--frame-load-per-kart-rows=5,5,5,5,5",
            "--frame-load-cake-scale=0.3", "--frame-load-per-kart-gap=0.21", "--frame-load-cake-fx=$Fx",
            "--frame-load-sec=80", "--frame-load-log-dir=$dir"
        )
        $p = Start-Process $exe -WorkingDirectory (Split-Path $exe) -PassThru -ArgumentList $testArguments
        if (-not $p.WaitForExit(300000)) { $p.Kill(); $status = "KILLED" } else { $status = "exit $($p.ExitCode)" }
        "$(Get-Date -Format s)  $dir  $status  $([int]((Get-Date) - $start).TotalSeconds)s" | Add-Content $log
    }
    "$(Get-Date -Format s)  ALL DONE" | Add-Content $log
}
