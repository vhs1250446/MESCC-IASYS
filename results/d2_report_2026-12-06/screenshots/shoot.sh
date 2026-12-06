#!/usr/bin/env bash
# Usage: shoot.sh <scenario> <seed> <domain>
set +u
S=$1; SEED=$2; D=$3; OUT=/out/shots/s${S}_seed${SEED}; rm -rf $OUT; mkdir -p $OUT
source /opt/ros/jazzy/setup.bash; source /ws/install/setup.bash
export ROS_DOMAIN_ID=$D DISPLAY=:$D LIBGL_ALWAYS_SOFTWARE=1
Xvfb :$D -screen 0 1600x900x24 >/dev/null 2>&1 & XP=$!
sleep 2
setsid ros2 launch roadwork_sim challenge.launch.py scenario:=$S seed:=$SEED rviz:=true visualize:=true result_path:=$OUT/result.json > $OUT/launch.log 2>&1 &
LP=$!
i=0
while [ ! -s $OUT/result.json ] && [ $i -lt 400 ]; do
  sleep 0.5; import -window root $OUT/f_$(printf %03d $i).png 2>/dev/null; i=$((i+1))
done
sleep 1; import -window root $OUT/f_end.png
pkill -INT -g $(ps -o pgid= $LP | tr -d " ") 2>/dev/null; sleep 3
pkill -KILL -g $(ps -o pgid= $LP | tr -d " ") 2>/dev/null
pkill -f "Xvfb :$D" ; wait 2>/dev/null
cat $OUT/result.json; echo; ls $OUT | wc -l
