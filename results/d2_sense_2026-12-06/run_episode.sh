#!/usr/bin/env bash
# Usage: run_episode.sh <scenario> <seed> <work_shift> <traffic_speed> <noise> <out_prefix> [domain_id]
# Runs one headless graded episode (challenge.launch.py, student:=true) and waits for the result JSON.
set +u
S=$1; SEED=$2; SHIFT=$3; TS=$4; NOISE=$5; OUT=$6; DOM=${7:-$((40 + RANDOM % 100))}
WS=$(cd "$(dirname "$0")/../.." && pwd)  # workspace root
source /opt/ros/jazzy/setup.bash
source $WS/install/setup.bash
export ROS_DOMAIN_ID=$DOM
rm -f "$OUT.json"
setsid ros2 launch roadwork_sim challenge.launch.py scenario:=$S seed:=$SEED work_shift:=$SHIFT \
  traffic_speed:=$TS noise:=$NOISE rviz:=false visualize:=false result_path:="$OUT.json" > "$OUT.log" 2>&1 &
PID=$!
for i in $(seq 1 420); do
  [ -s "$OUT.json" ] && break
  sleep 0.5
done
sleep 0.5
kill -INT -- -$PID 2>/dev/null; sleep 2; kill -KILL -- -$PID 2>/dev/null
if [ -s "$OUT.json" ]; then cat "$OUT.json"; else echo "{\"scenario\":$S,\"error\":\"no result\"}"; fi
