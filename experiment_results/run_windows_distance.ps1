# Windows, vsync on, display 144 Hz: experiment 2 in race mode (lighthouse), 100 cakes, 80 s load,
# 10 runs per condition, conditions interleaved run by run.
# f8..f15: cakes D m in front of the kart; b8/b10: D m behind (out of view).
# Output: windows_distance\<cond>\exp2_frame_load\items100\runNN, progress.log
# No CSV -> one retry; first run below MIN_FPS -> stop. Re-running resumes.
$ErrorActionPreference = "Continue"
$root    = "C:/logs/experiment_results/windows_distance"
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

$conds = @(
    @{ name = "f8";  extra = "--frame-load-distance=8"  },
    @{ name = "f10"; extra = "--frame-load-distance=10" },
    @{ name = "f12"; extra = "--frame-load-distance=12" },
    @{ name = "f15"; extra = "--frame-load-distance=15" },
    @{ name = "b8";  extra = "--frame-load-hidden --frame-load-distance=8"  },
    @{ name = "b10"; extra = "--frame-load-hidden --frame-load-distance=10" })
$check = $true
for ($i = 1; $i -le $runs; $i++) {
    foreach ($c in $conds) {
        $dir = Join-Path $root ("{0}\exp2_frame_load\items100\run{1:D2}" -f $c.name, $i)
        if (Get-ChildItem $dir -Filter "*.csv" -ErrorAction SilentlyContinue) { continue }   # resume
        $fps = 0
        for ($try = 1; $try -le 2 -and $fps -eq 0; $try++) {
            if (Test-Path $dir) { Remove-Item -Recurse -Force $dir }
            New-Item -ItemType Directory -Force $dir | Out-Null
            $start = Get-Date
            $p = Start-Process $exe -WorkingDirectory (Split-Path $exe) -PassThru -ArgumentList `
                "--race-now --track=lighthouse --numkarts=8 --laps=10 --frame-load-log --frame-load-items=100 --frame-load-sec=80 $($c.extra) --frame-load-log-dir=$dir"
            if (-not $p.WaitForExit(300000)) { $p.Kill(); $status = "KILLED" } else { $status = "exit $($p.ExitCode)" }
            $fps = [math]::Round((Get-Fps $dir), 2)
            Log "$dir  $status  $([int]((Get-Date) - $start).TotalSeconds)s  fps=$fps  try=$try"
        }
        if ($check -and $fps -lt $min_fps) { Log "STOPPED: first run fps=$fps"; exit 1 }
        $check = $false
    }
}
Log "ALL DONE"
