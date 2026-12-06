#!/usr/bin/env bash
set +u
SP=$(cd "$(dirname "$0")" && pwd)
source /opt/ros/jazzy/setup.bash; source "$SP/../../../install/setup.bash"
export ROS_DOMAIN_ID=63
setsid ros2 launch roadwork_sim challenge.launch.py scenario:=1 seed:=1 rviz:=false visualize:=false result_path:=$SP/kill_s1.json > $SP/kill_s1.log 2>&1 &
PID=$!
speed() { timeout 5 ros2 topic echo --once --qos-reliability best_effort /vehicle/odometry nav_msgs/msg/Odometry 2>/dev/null | grep -A1 -E "^  pose:|linear:" | grep -E "x:" | tr -s ' ' | tr '\n' ' '; echo; }
sleep 9
echo "before kill (pose.x, twist.x): $(speed)"
pkill -x sense_node
echo "sense_node killed at wall $(date +%T.%N | cut -c1-12)"
sleep 3
echo "3 s after kill:  $(speed)"
sleep 3
echo "6 s after kill:  $(speed)"
kill -INT -- -$PID; sleep 2; kill -KILL -- -$PID 2>/dev/null
grep -o -E "Plan [A-Z_]+ -> [A-Z_]+ \(reason [A-Z_]+|Act state [A-Z_]+ -> [A-Z_]+ \(reason [A-Z_]+\)" $SP/kill_s1.log | tail -6
