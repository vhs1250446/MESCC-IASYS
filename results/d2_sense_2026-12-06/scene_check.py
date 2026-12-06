"""Subscribes to /solution/scene for one episode and reports association and list statistics."""
import math, sys, time
import rclpy
from rclpy.node import Node
from rclpy.qos import QoSProfile, ReliabilityPolicy
from roadwork_solution_msgs.msg import Scene

def sec(t): return t.sec + 1e-9 * t.nanosec

class Check(Node):
    def __init__(self):
        super().__init__('scene_check', parameter_overrides=[rclpy.parameter.Parameter('use_sim_time', value=True)])
        self.n = 0; self.mismatch = 0; self.stale = {}; self.max_lidar_age = 0.0
        self.max_points = 0; self.max_targets = 0; self.nonfinite = 0; self.edge_like = 0
        self.create_subscription(Scene, '/solution/scene', self.cb, QoSProfile(depth=10, reliability=ReliabilityPolicy.RELIABLE))
    def cb(self, s):
        self.n += 1
        if s.stale_flags: self.stale[s.stale_flags] = self.stale.get(s.stale_flags, 0) + 1
        if not (s.stale_flags & Scene.STALE_LIDAR):
            if abs(sec(s.odom_stamp) - sec(s.lidar_stamp)) > 1e-6: self.mismatch += 1
            self.max_lidar_age = max(self.max_lidar_age, sec(s.header.stamp) - sec(s.lidar_stamp))
        self.max_points = max(self.max_points, len(s.obstacle_points))
        self.max_targets = max(self.max_targets, len(s.radar_targets))
        for p in s.obstacle_points:
            if not (math.isfinite(p.x) and math.isfinite(p.y)): self.nonfinite += 1
            if abs(p.y) > 2.8: self.edge_like += 1
        for t in s.radar_targets:
            if not all(map(math.isfinite, (t.x, t.y, t.radial_speed))): self.nonfinite += 1

rclpy.init(); n = Check(); end = time.time() + float(sys.argv[1])
while time.time() < end: rclpy.spin_once(n, timeout_sec=0.2)
print(f"scenes={n.n} odom!=lidar_stamp={n.mismatch} max_lidar_age={n.max_lidar_age:.3f} "
      f"stale_counts={ {hex(k): v for k, v in n.stale.items()} } max_points={n.max_points} "
      f"max_targets={n.max_targets} nonfinite={n.nonfinite} points_|y|>2.8={n.edge_like}")
