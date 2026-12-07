#!/bin/bash
# usage: prof.sh <exe> <outdir> [modes...]
export PATH=/e/msys64/clang64/bin:/e/msys64/usr/bin:$PATH
R=${CBM_PROFILE_ROOT:-C:/Users/scott/AppData/Local/Temp/hf-scratch/timing}
export CBM_CACHE_DIR=$R/cache CBM_RUNTIME_DIR=$R/rt CBM_PROFILE=1 CBM_LOG_TS=1
F=$R/rep/Script/Cruise/Camera/CruiseCameraConfig.as
E=$1; O=$2; shift 2
mkdir -p $O; rm -f $O/*
L=$R/cache/logs/cbm-daemon.log
$E daemon start >/dev/null 2>&1; sleep 3
n=0
for m in "$@"; do
  n=$((n+1))
  [ "$m" != noop ] && echo "// t$m$RANDOM" >> "$F"
  mm=$m; [ "$m" = noop ] && mm=fast
  lines0=$(wc -l < $L)
  s=$(date +%s%N)
  CBM_LOG_LEVEL=info $E cli index_repository "{\"repo_path\":\"$R/rep\",\"mode\":\"$mm\"}" >$O/$n-$m.out 2>$O/$n-$m.cli.err
  e=$(date +%s%N)
  echo "$n $m wall $(( (e-s)/1000000 )) ms start=$(( s/1000 )) end=$(( e/1000 ))" | tee -a $O/summary.txt
  sleep 0.5
  tail -n +$((lines0+1)) $L > $O/$n-$m.daemon.log
  wl=$(grep -ao 'profile_log log=[^ ]*' $O/$n-$m.daemon.log | tail -1 | sed 's/profile_log log=//')
  [ -n "$wl" ] && cp "$wl" $O/$n-$m.worker.log 2>/dev/null
done
$E daemon stop >/dev/null 2>&1
