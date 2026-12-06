#!/bin/bash
# P6 52-class stand-in (12-06): 5340 DK net core, M/CB interleaved A/B/A/B/A.
PY=/c/ncs/toolchains/dcbdc366a1/opt/bin/python.exe
cd /c/wt_bate2/build
OUT=p56_runs
for x in T1:p56_53_m TCB1:p56_53_cb T2:p56_53_m TCB2:p56_53_cb T3:p56_53_m; do
  "$PY" -u p56_arm.py "${x%%:*}" "${x#*:}" $OUT --board 5340net --seconds 600 || echo "ARM ${x} FAILED"
done
"$PY" p56_summary.py $OUT $OUT/p56_summary53.json T1 TCB1 T2 TCB2 T3
echo SEQ_DONE
