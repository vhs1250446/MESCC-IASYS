#!/usr/bin/env bash
# Runs the episode list two at a time; one JSON line per run in summary.jsonl.
SP=$(cd "$(dirname "$0")" && pwd)
# Default output: rerun/ (never overwrites the saved runs/).
OUT=${1:-$SP/rerun}; mkdir -p $OUT; : > $OUT/summary.jsonl
# scenario seed shift traffic noise
RUNS=(
"1 1 0.0 3.0 0.02" "1 2 0.0 3.0 0.02" "1 3 0.0 3.0 0.02"
"2 1 0.0 3.0 0.02" "2 2 0.0 3.0 0.02" "2 3 0.0 3.0 0.02"
"3 1 0.0 3.0 0.02" "3 2 0.0 3.0 0.02" "3 3 0.0 3.0 0.02"
"4 1 0.0 3.0 0.02" "4 2 0.0 3.0 0.02" "4 3 0.0 3.0 0.02"
"5 1 0.0 3.0 0.02" "5 2 0.0 3.0 0.02" "5 3 0.0 3.0 0.02"
"5 1 -2.0 3.0 0.05" "5 2 2.0 3.0 0.05" "5 3 0.0 3.0 0.05" "5 4 0.0 3.0 0.0"
"3 1 0.0 2.0 0.05" "3 2 0.0 4.0 0.05" "3 3 -2.0 4.0 0.02" "3 4 2.0 2.0 0.0"
"1 4 -2.0 3.0 0.05" "1 5 2.0 3.0 0.05" "2 4 2.0 3.0 0.0" "4 4 -2.0 3.0 0.05" "4 5 2.0 3.0 0.0"
)
i=0
for r in "${RUNS[@]}"; do
  set -- $r
  name="s$1_seed$2_sh$3_ts$4_n$5"
  ( res=$($SP/run_episode.sh $1 $2 $3 $4 $5 $OUT/$name $((50 + i % 2)) | tail -1); echo "$name $res" >> $OUT/summary.jsonl ) &
  i=$((i+1))
  if (( i % 2 == 0 )); then wait; fi
done
wait
echo MATRIX_DONE >> $OUT/summary.jsonl
