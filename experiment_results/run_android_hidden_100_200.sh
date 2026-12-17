#!/bin/bash
# Android (vsync, display 60 Hz): experiment 2, 100/150/200 cakes hidden behind the kart (--frame-load-hidden), 80 s load,
# phase (--frame-load-sec=80), 10 runs per item count. Each run's output is
# pulled into android_load80\exp2_frame_load\items<N>\runNN.
# Progress: android_load80\progress.log
# Re-running resumes: runs whose folder already has a CSV are skipped.
# Optional $1: output folder name instead of android_load80.
export MSYS_NO_PATHCONV=1
ROOT=C:/logs/experiment_results/${1:-android_load80_hidden_100_200}   # $1: output folder name
PKG=org.supertuxkart.stk
D=/storage/emulated/0/Android/data/$PKG/files/supertuxkart/home/supertuxkart/config-0.10
RUNS=10
mkdir -p "$ROOT"
LOG="$ROOT/progress.log"
log() { echo "$(date +%FT%T)  $*" >> "$LOG"; }

[ -f "$ROOT/config_backup.xml" ] || cp "$(dirname "$ROOT")/android/config_backup.xml" "$ROOT/" 2>/dev/null || adb pull $D/config.xml "$ROOT/config_backup.xml" >/dev/null
temp() { adb shell dumpsys battery | tr -d '\r' | awk '/temperature/{print $2/10; exit}'; }
battery() { adb shell dumpsys battery | tr -d '\r' | awk '/ level:/{l=$2} /status:/{s=$2} END{print l"%" (s==2?" charging":"")}'; }

# run <out dir> <exp> <commandline>
run() {
    local out=$1 exp=$2 args=$3
    ls "$out"/*.csv >/dev/null 2>&1 && return 0   # done in an earlier session
    local try=0 lost
    while [ $try -lt 2 ]; do
        # USB dropped: wait until the phone is back, then redo this run
        adb get-state >/dev/null 2>&1 || { log "phone disconnected, waiting"; adb wait-for-device; }
        try=$((try + 1)); lost=""
        rm -rf "$out"; mkdir -p "$out"
        adb shell am force-stop $PKG
        adb shell "rm -rf $D/frame_load_*.csv $D/battle_load_*.csv $D/battle_load_profile"
        sed "s|<commandline value=\"[^\"]*\"|<commandline value=\"$args\"|" "$ROOT/config_backup.xml" > "$ROOT/config_run.xml"
        adb push "$ROOT/config_run.xml" $D/config.xml >/dev/null
        local t0=$(temp) start=$SECONDS
        adb shell input keyevent KEYCODE_WAKEUP
        adb shell monkey -p $PKG -c android.intent.category.LAUNCHER 1 >/dev/null 2>&1
        sleep 5
        # the test ends STK's main loop but the Android process stays alive:
        # wait for the result CSV (max 5 min), then give it time to finish writing
        # a disconnect during the run discards it (redone, not counted as a try)
        until adb shell "ls $D" | grep -qE '^(frame|battle)_load_.*\.csv' || [ $((SECONDS - start)) -ge 300 ]; do
            adb get-state >/dev/null 2>&1 || { lost=1; break; }
            sleep 2
        done
        if [ -n "$lost" ]; then log "$out  disconnected during run, redo"; try=$((try - 1)); continue; fi
        sleep 5; adb shell am force-stop $PKG
        for f in $(adb shell "ls $D" | tr -d '\r' | grep -E '^(frame|battle)_load_.*\.csv$'); do adb pull $D/$f "$out/" >/dev/null; done
        adb shell "[ -d $D/battle_load_profile ]" && adb pull $D/battle_load_profile "$out/" >/dev/null
        local csv=$(ls "$out"/*.csv 2>/dev/null | head -1) fps=0
        if [ -n "$csv" ]; then
            if [ $exp = 2 ]; then fps=$(awk -F, '$2=="base"{n++} END{printf "%.2f", n/20}' "$csv")
            else fps=$(awk -F, 'NR==2{f=$2;s=$1} NR>1&&$1<60{l=$2;e=$1} END{printf "%.2f", (l-f)/(e-s)}' "$csv"); fi
        fi
        log "$out  $((SECONDS - start))s  fps=$fps  temp=${t0}->$(temp)C  try=$try  battery=$(battery)"
        [ "$fps" != 0 ] && return 0
    done
    return 1
}

for items in 100 150 200; do
    for i in $(seq -w 1 $RUNS); do
        run "$ROOT/exp2_frame_load/items$items/run$i" 2 \
            "--race-now --track=lighthouse --numkarts=8 --frame-load-log --frame-load-items=$items --frame-load-sec=80 --frame-load-hidden --laps=10"
    done
done
adb push "$ROOT/config_backup.xml" $D/config.xml >/dev/null
log "ALL DONE"
