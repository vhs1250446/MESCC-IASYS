#!/usr/bin/env bash
# Usage: run_bag.sh <install_dir> <scenario> <seed> <work_shift> <traffic_speed> <noise> <out_prefix> <domain_id>
# One headless graded episode, as run_episode.sh, plus a rosbag of the internal topics.
set +u
INST=$1; S=$2; SEED=$3; SHIFT=$4; TS=$5; NOISE=$6; OUT=$7; DOM=$8
source /opt/ros/jazzy/setup.bash
source $INST/setup.bash
export ROS_DOMAIN_ID=$DOM
rm -rf "$OUT.json" "$OUT.bag"
setsid ros2 bag record -s mcap -o "$OUT.bag" /vehicle/odometry /vehicle/command \
  /solution/scene /solution/plan_status /solution/act_status > "$OUT.bag.log" 2>&1 &
BAG=$!
sleep 2
setsid ros2 launch roadwork_sim challenge.launch.py scenario:=$S seed:=$SEED work_shift:=$SHIFT \
  traffic_speed:=$TS noise:=$NOISE rviz:=false visualize:=false result_path:="$OUT.json" > "$OUT.log" 2>&1 &
PID=$!
for i in $(seq 1 420); do
  [ -s "$OUT.json" ] && break
  sleep 0.5
done
sleep 0.5
kill -TERM -- -$BAG 2>/dev/null; kill -INT -- -$PID 2>/dev/null
for i in $(seq 1 20); do [ -f "$OUT.bag/metadata.yaml" ] && break; sleep 0.5; done
kill -KILL -- -$PID -$BAG 2>/dev/null
if [ -s "$OUT.json" ]; then cat "$OUT.json"; else echo "{\"scenario\":$S,\"error\":\"no result\"}"; fi
