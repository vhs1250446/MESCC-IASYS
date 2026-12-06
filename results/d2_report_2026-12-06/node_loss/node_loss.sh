#!/usr/bin/env bash
# Usage: node_loss.sh <install_dir> <sense_node|plan_node|act_node> <domain_id>
# S1 seed 1; kills the node 9 s after launch and prints the speed before, 3 s and 6 s after.
set +u
INST=$1; NODE=$2; OUT=$(cd "$(dirname "$0")" && pwd)
source /opt/ros/jazzy/setup.bash; source $INST/setup.bash
export ROS_DOMAIN_ID=$3
setsid ros2 launch roadwork_sim challenge.launch.py scenario:=1 seed:=1 rviz:=false visualize:=false result_path:=$OUT/kill_$NODE.json > $OUT/kill_$NODE.log 2>&1 &
PID=$!
speed() { timeout 5 ros2 topic echo --once --qos-reliability best_effort /vehicle/odometry nav_msgs/msg/Odometry 2>/dev/null | grep -A1 -E "^  pose:|linear:" | grep -E "x:" | tr -s ' ' | tr '\n' ' '; echo; }
sleep 9
echo "$NODE before kill (pose.x, twist.x): $(speed)"
kill $(pgrep -x $NODE)
sleep 3
echo "$NODE 3 s after kill: $(speed)"
sleep 3
echo "$NODE 6 s after kill: $(speed)"
kill -INT -- -$PID; sleep 2; kill -KILL -- -$PID 2>/dev/null
grep -o -E "Plan [A-Z_]+ -> [A-Z_]+ \(reason [A-Z_]+|Act state [A-Z_]+ -> [A-Z_]+ \(reason [A-Z_]+\)" $OUT/kill_$NODE.log | tail -4
