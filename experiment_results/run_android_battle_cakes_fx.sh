#!/bin/bash
# Stadium Free-For-All, eight Tux karts on a fixed path and no pickup items.
# Cakes are placed in rows of five behind each kart.
# Usage: bash run_android_battle_cakes_fx.sh [N ...]   (default: 80 120 160 200)
# Base 20 s, load 80 s, 10 runs per N; before each run it waits (max 10 min) until the phone
# is at most COOL_C. Each run has its own output folder and can be resumed.
export MSYS_NO_PATHCONV=1
PKG=org.supertuxkart.stk
D=/storage/emulated/0/Android/data/$PKG/files/supertuxkart/home/supertuxkart/config-0.10
DEVICE_LOGS=$D/frame_load_fixed_path
RUNS=${RUNS:-10}   # env RUNS: runs per count
log() { echo "$(date +%FT%T)  $*" >> "$LOG"; }

setup_root() {
mkdir -p "$ROOT"; LOG="$ROOT/progress.log"
[ -f "$ROOT/config_backup.xml" ] || cp "$(dirname "$ROOT")/android/config_backup.xml" "$ROOT/" 2>/dev/null || adb pull $D/config.xml "$ROOT/config_backup.xml" >/dev/null
}
temp() { adb shell dumpsys battery | tr -d '\r' | awk '/temperature/{print $2/10; exit}'; }
battery() { adb shell dumpsys battery | tr -d '\r' | awk '/^  level:/&&!l{l=$2} /^  status:/&&!s{s=$2} END{print l"%" (s==2?" charging":"")}'; }

# run <out dir> <commandline>
run() {
    local out=$1 args=$2
    ls "$out"/*.csv >/dev/null 2>&1 && return 0   # done in an earlier session
    local try=0 lost
    while [ $try -lt 2 ]; do
        # USB dropped: wait until the phone is back, then redo this run
        adb get-state >/dev/null 2>&1 || { log "phone disconnected, waiting"; adb wait-for-device; }
        try=$((try + 1)); lost=""
        mkdir -p "$out"
        adb shell am force-stop $PKG
        adb shell "rm -f $DEVICE_LOGS/frame_load_*.csv"
        sed "s|<commandline value=\"[^\"]*\"|<commandline value=\"$args\"|" "$ROOT/config_backup.xml" > "$ROOT/config_run.xml"
        adb push "$ROOT/config_run.xml" $D/config.xml >/dev/null
        local t0=$(temp) start=$SECONDS
        adb shell input keyevent KEYCODE_WAKEUP
        adb shell monkey -p $PKG -c android.intent.category.LAUNCHER 1 >/dev/null 2>&1
        sleep 5
        # the test ends STK's main loop but the Android process stays alive:
        # wait for the result CSV (max 5 min), then give it time to finish writing
        # a disconnect during the run discards it (redone, not counted as a try)
        until adb shell "ls $DEVICE_LOGS 2>/dev/null" | grep -qE '^frame_load_.*\.csv' || [ $((SECONDS - start)) -ge 300 ]; do
            adb get-state >/dev/null 2>&1 || { lost=1; break; }
            sleep 2
        done
        if [ -n "$lost" ]; then log "$out  disconnected during run, redo"; try=$((try - 1)); continue; fi
        sleep 5; adb shell am force-stop $PKG
        for f in $(adb shell "ls $DEVICE_LOGS 2>/dev/null" | tr -d '\r' | grep -E '^frame_load_.*\.csv$'); do adb pull "$DEVICE_LOGS/$f" "$out/" >/dev/null; done
        local csv=$(ls "$out"/*.csv 2>/dev/null | head -1) fps=0
        if [ -n "$csv" ]; then
            fps=$(awk -F, 'NR==1{for(i=1;i<=NF;i++) if($i=="main_loop_ms") ms=i} ms && $2=="base"{n++; t+=$ms} END{print (t>0 ? 1000*n/t : 0)}' "$csv")
        fi
        log "$out  $((SECONDS - start))s  fps=$fps  temp=${t0}->$(temp)C  try=$try  battery=$(battery)"
        [ "$fps" != 0 ] && return 0
    done
    return 1
}

COOL_C=35
cool() {
    local s=$SECONDS t
    while :; do
        t=$(temp)
        awk -v t="$t" -v c=$COOL_C 'BEGIN{exit !(t<=c)}' && break
        [ $((SECONDS - s)) -ge 600 ] && { log "cool-down timeout at ${t}C"; break; }
        sleep 15
    done
}
[ "$#" -gt 0 ] || set -- 80 120 160 200
for N in "$@"; do
ROOT=C:/logs/experiment_results/android_battle_cakes${N}_fx0.1_fixed_path${TAG}   # env TAG: folder suffix
setup_root
A="--race-now --frame-load-arena=stadium --frame-load-fixed-path --numkarts=8 --kart=tux --ai=tux,tux,tux,tux,tux,tux,tux"
A="$A --frame-load-log --frame-load-sec=80 --frame-load-total-cakes=$N --frame-load-per-kart-rows=5,5,5,5,5"
A="$A --frame-load-cake-scale=0.3 --frame-load-per-kart-gap=0.21 --frame-load-cake-fx=0.1 --frame-load-log-dir=$DEVICE_LOGS"
for i in $(seq -f %02g 1 $RUNS); do
    out="$ROOT/run$i"
    ls "$out"/*.csv >/dev/null 2>&1 && continue
    cool
    run "$out" "$A"
done
adb push "$ROOT/config_backup.xml" $D/config.xml >/dev/null
log "ALL DONE"
done
