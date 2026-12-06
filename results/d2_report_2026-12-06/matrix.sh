#!/usr/bin/env bash
# Usage: matrix.sh <install_dir> <out_dir>
# Default suite (5 scenarios x seeds 1-3), two episodes at a time; one JSON line per run in summary.jsonl.
SP=$(cd "$(dirname "$0")" && pwd)
INST=$1; OUT=$2; mkdir -p $OUT; : > $OUT/summary.jsonl
i=0
for s in 1 2 3 4 5; do for seed in 1 2 3; do
  name="s${s}_seed${seed}"
  ( res=$($SP/run_bag.sh $INST $s $seed 0.0 3.0 0.02 $OUT/$name $((60 + i % 2)) | tail -1); echo "$name $res" >> $OUT/summary.jsonl ) &
  i=$((i+1))
  if (( i % 2 == 0 )); then wait; fi
done; done
wait
