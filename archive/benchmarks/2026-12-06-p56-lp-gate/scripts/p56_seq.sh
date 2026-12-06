#!/bin/bash
# P5/P6 sequence: L15 interleaved, then 52840 A/B/A.
PY=C:/ncs/toolchains/dcbdc366a1/opt/bin/python.exe
cd C:/wt_bate2/build
OUT=C:/wt_bate2/build/p56_runs
for x in M1:p56_m BASE:p56_base H1:p56_h1 M2:p56_m H2:p56_h2 CB:p56_cb M3:p56_m ALL:p56_all M4:p56_m; do
  "$PY" -u p56_arm.py "${x%%:*}" "${x#*:}" $OUT --seconds 600 || echo "ARM ${x} FAILED"
done
for x in N1:p56_52_m NCB:p56_52_cb N2:p56_52_m; do
  "$PY" -u p56_arm.py "${x%%:*}" "${x#*:}" $OUT --board 52840 --seconds 600 || echo "ARM ${x} FAILED"
done
"$PY" p56_summary.py $OUT $OUT/p56_summary.json M1 BASE H1 M2 H2 CB M3 ALL M4 N1 NCB N2
echo SEQ_DONE
