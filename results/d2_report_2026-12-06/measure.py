#!/usr/bin/env python3
# Usage: measure.py <run_dir>   (source the workspace first)
# Reads <run_dir>/s*_seed*.bag and prints one JSON line per run. All times are sim stamps.
import glob, json, math, os, sys
import rosbag2_py
from rclpy.serialization import deserialize_message
from rosidl_runtime_py.utilities import get_message

GO, ACT_TRACKING, PLAN_TRACKING, PATH_BLOCKED, DENY_ONCOMING = 2, 1, 2, 8, 32


def t(stamp):
    return stamp.sec + stamp.nanosec * 1e-9


def read(path):
    r = rosbag2_py.SequentialReader()
    r.open(rosbag2_py.StorageOptions(uri=path, storage_id='mcap'), rosbag2_py.ConverterOptions('', ''))
    types = {m.name: get_message(m.type) for m in r.get_all_topics_and_types()}
    out = {k: [] for k in types}
    while r.has_next():
        topic, data, _ = r.read_next()
        out[topic].append(deserialize_message(data, types[topic]))
    for msgs in out.values():
        msgs.sort(key=lambda m: t(m.header.stamp))
    return out


def first(msgs, after, cond):
    return next((t(m.header.stamp) for m in msgs if t(m.header.stamp) >= after and cond(m)), None)


def lat(x, t0):
    return None if x is None else round(x - t0, 3)


def chain(b, t0, sense_cond, plan_cond, act_cond):
    ts = first(b['/solution/scene'], t0, sense_cond)
    tp = first(b['/solution/plan_status'], t0, plan_cond)
    ta = first(b['/vehicle/command'], tp if tp is not None else t0, act_cond)
    return {'event_t': round(t0, 3), 'sense': lat(ts, t0), 'plan': lat(tp, t0), 'command': lat(ta, t0)}


def measure(bag):
    b = read(bag)
    s = int(os.path.basename(bag)[1])
    act = [m for m in b['/solution/act_status'] if m.state == ACT_TRACKING and m.speed_cmd > 0.1]
    cte = [abs(m.cross_track_error) for m in act]
    res = {'run': os.path.basename(bag)[:-4],
           'cte_max': round(max(cte), 3) if cte else None,
           'cte_rms': round(math.sqrt(sum(c * c for c in cte) / len(cte)), 3) if cte else None}
    tracking = lambda m: m.state == PLAN_TRACKING
    moving = lambda m: m.speed > 0.05
    if s in (2, 4):
        t0 = 10.0 if s == 2 else 8.0
        res['resume'] = chain(b, t0, lambda m: m.panel_state == GO and m.sense_status != 255, tracking, moving)
    if s == 5:
        t0 = first(b['/vehicle/odometry'], 0.0, lambda m: m.pose.pose.position.x >= 45.0)
        v0 = next(m.speed for m in b['/vehicle/command'] if t(m.header.stamp) >= t0)
        seen = lambda m: any(math.hypot(p.x - 57.0, p.y - 1.75) < 0.85 for p in m.obstacle_points)
        res['obstacle'] = chain(b, t0, seen, lambda m: m.reason_code == PATH_BLOCKED, lambda m: m.speed < v0 - 0.1)
        res['obstacle']['sense_lidar'] = lat(next((t(m.lidar_stamp) for m in b['/solution/scene']
                                                   if t(m.header.stamp) >= t0 and seen(m)), None), t0)
        blk = next(m for m in b['/solution/plan_status'] if t(m.header.stamp) >= t0 and m.reason_code == PATH_BLOCKED)
        res['obstacle']['act_adopt'] = lat(first(b['/solution/act_status'], t(blk.header.stamp),
                                                 lambda m: m.plan_seq >= blk.plan_seq), t0)
        x = next(m.pose.pose.position.x for m in b['/vehicle/odometry']
                 if t(m.header.stamp) > t(blk.header.stamp) and m.twist.twist.linear.x < 0.01)
        res['obstacle']['stop_gap_m'] = round(57.0 - 0.65 - (x + 0.9), 3)
    def panel_truth(c):
        return 1 if s == 2 and c < 10.0 else None if s == 4 and 2.0 <= c < 8.0 else GO
    fresh = [m for m in b['/solution/scene'] if not m.stale_flags & 4 and m.panel_state != 0]
    res['panel_scenes'] = len(fresh)
    res['panel_wrong'] = sum(m.panel_state != panel_truth(t(m.camera_stamp)) and
                             m.panel_state != panel_truth(t(m.camera_stamp) - 0.3) for m in fresh)
    ps = b['/solution/plan_status']
    if s not in (3, 5):
        res['false_blocked_ticks'] = sum(m.reason_code == PATH_BLOCKED or bool(m.deny_flags & 16) for m in ps)
    if s != 3:
        res['false_oncoming_ticks'] = sum(bool(m.deny_flags & DENY_ONCOMING) for m in ps)
    if s == 3:
        held = [m for m in b['/solution/plan_status'] if m.deny_flags & DENY_ONCOMING and not m.committed]
        res['oncoming_hold_s'] = round(len(held) * 0.1, 2)
    return res


if __name__ == '__main__':
    for bag in sorted(glob.glob(os.path.join(sys.argv[1], 's*_seed*.bag'))):
        print(json.dumps(measure(bag)))
