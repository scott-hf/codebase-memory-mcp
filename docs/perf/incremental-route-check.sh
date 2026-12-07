#!/bin/bash
export PATH=/e/msys64/clang64/bin:/e/msys64/usr/bin:$PATH
SW=C:/Users/scott/AppData/Local/Temp/hf-scratch/timing
export CBM_CACHE_DIR=$SW/cache CBM_RUNTIME_DIR=$SW/rt
F=$SW/rep/Script/Cruise/Camera/CruiseCameraConfig.as
cd /e/gitprojects/codebase-memory-mcp
E=build/c/codebase-memory-mcp.exe
$E daemon start >/dev/null 2>&1; sleep 3
for m in full fast fast moderate; do
  echo "// t$m$RANDOM" >> "$F"
  s=$(date +%s%N)
  $E cli index_repository "{\"repo_path\":\"$SW/rep\",\"mode\":\"$m\"}" >/dev/null 2>&1
  echo "$m edit: $(( ($(date +%s%N)-s)/1000000 )) ms"
done
$E daemon stop >/dev/null 2>&1
