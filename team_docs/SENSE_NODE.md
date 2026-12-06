# Sense node

This document is the Sense node's own contract. It covers how Sense checks its
inputs, associates each measurement with a vehicle pose, turns LiDAR and radar
into map-frame evidence, classifies the panel, and decides its health. The wire
format it publishes is defined in
[SENSE_PLAN_CONTRACT.md](SENSE_PLAN_CONTRACT.md). Scope: D2 (S1–S5).

Sense makes **no driving decisions**. It reports evidence and its validity.
Entry permission, yielding and obstacle stops are Plan's decisions
([PLAN_NODE.md](PLAN_NODE.md)).

Code: `src/roadwork_student/src/sense_node.cpp` (wiring) and the ROS-free
`sense_logic` library (`sense_logic.cpp`, `include/roadwork_student/sense_logic.hpp`),
with gtests in `src/roadwork_student/test/test_sense_logic.cpp`.

## Inputs and outputs

| Direction | Topic | Type | QoS | Rate |
|---|---|---|---|---|
| in | `/vehicle/odometry` | `nav_msgs/msg/Odometry` | SensorDataQoS | 20 Hz |
| in | `/lidar/scan` | `sensor_msgs/msg/LaserScan` | SensorDataQoS | 10 Hz |
| in | `/radar/detections` | `roadwork_interfaces/msg/RadarDetections` | SensorDataQoS | 10 Hz |
| in | `/camera/image_raw` | `sensor_msgs/msg/Image` | SensorDataQoS | 10 Hz |
| in | `/infra/roadwork/beacon` | `roadwork_interfaces/msg/RoadworkBeacon` | reliable, volatile, depth 10 | 2 Hz |
| out | `/solution/scene` | `roadwork_solution_msgs/msg/Scene` | reliable, volatile, keep last 1 | 10 Hz |

Sense reads no ground truth: neither `/world/markers` nor `/challenge/metrics`.
It never uses the scenario number or absolute time.

## Each tick

Callbacks only check and store messages. A 10 Hz timer on the sim clock does
the work, so Sense keeps publishing (with stale bits set) when a sensor goes
silent.

1. Associate the newest LiDAR scan and radar message with odometry, if not
   done yet (see [Association](#association)).
2. Check the age of every stream against its TTL (SENSE_PLAN_CONTRACT).
3. Fill the scene: stamps, `ego_x`, beacon fields, `panel_state`, and the
   point and target lists of every stream that is fresh and usable.
4. Set `stale_flags` and the health (see [Health](#health)), publish, and log
   one line if the health, the stale bits or the panel state changed.

## Input checks

Every stream: the stamp must be valid (`sec ≥ 0`, `nanosec < 1e9`) and
**strictly newer** than the previous message of the same stream. A repeated or
older message is dropped, so a repeated camera frame never adds GO evidence.

| Stream | Accepted when | Otherwise |
|---|---|---|
| Odometry | frames `map` → `base_link`; finite x, y and `twist.linear.x`; non-zero quaternion | dropped |
| LiDAR | frame `base_link`, 360 rays, finite angles, `0 ≤ range_min < range_max`; no NaN range; at least one valid return | **unusable**: `STALE_LIDAR` |
| Radar | frame `base_link`; every detection finite with `range ≥ 0` | **unusable**: `STALE_RADAR` |
| Camera | frame `panel_crop`, 96×64, `rgb8`, enough data | `PANEL_UNKNOWN` and the filter restarts |
| Beacon | frame `map`; all fields finite; `valid_for > 0`; `speed_limit > 0`; `pass_side == +1` | dropped: refreshes nothing |

- **An all-empty scan is a fault, not a clear road.** The road edges are always
  within 40 m, so a scan with no return at all means the sensor is broken.
- **A NaN range or a non-finite radar detection makes the whole message
  unusable.** Dropping only that ray or detection could hide an obstacle or the
  traffic. The simulator never produces either.
- The beacon's validity is `min(valid_for, 1.2 s)` from its own stamp. Sense
  never extends it.

## Association

Each LiDAR scan and radar message is projected with **the odometry sample that
has the same stamp** (within 1e-6 s). Sense keeps the last 8 odometry samples
(0.4 s).

- The simulator stamps odometry, LiDAR, radar and camera from the same step, so
  this sample always exists. The pose is then the exact pose at measurement
  time. **The association error is zero**, and `odom_stamp` equals
  `lidar_stamp` in every scene with fresh LiDAR.
- Sense never interpolates or extrapolates. If a scan arrives before its
  odometry, Sense waits: the scene keeps the previous scan's evidence (and its
  stamp) until the odometry arrives. If it never arrives, that evidence ages
  out and `STALE_LIDAR` is set. The same holds for radar.
- **Why not the newest pose.** On the ramps the yaw rate is about 0.3 rad/s.
  A pose 0.05 s newer than the scan turns every ray by about 0.014 rad, which
  moves a road-edge return at 40 m by about 0.6 m. That is enough to pass the
  |y| < 3.0 m filter and appear as an obstacle point near the path.
- **`ego_x`** is the x of the same pose, so the vehicle and the points it is
  checked against come from one instant. It is up to one scan period (0.1 s)
  old, about 0.4 m behind the vehicle at 4 m/s. Plan's commitment therefore
  triggers up to 0.1 s after the front crosses `entry_x`, and its path check
  starts slightly behind the vehicle, which only adds points to check.

## LiDAR → obstacle points

For every ray `i` with a valid range `r`:

```
a = yaw + angle_min + i * angle_increment      (map frame)
x = ego_x + r cos a,   y = ego_y + r sin a
```

- Rays with no return (`+inf`) or outside `[range_min, range_max]` are dropped.
- Returns with `|y| ≥ 3.0 m` are road edges and are dropped. The edges are at
  ±3.5 m and range noise is at most 0.05 m. Every obstacle disc in the challenge
  lies within |y| ≤ 2.75 m.
- No clustering, tracking or lane filter: one point per remaining ray (≤ 360).
  Plan inflates the points and tests them against its own path.
- Only the newest associated scan is published. Points are never carried over,
  so an obstacle that disappears (S5) is gone from the next scene.

## Radar → targets

For every detection `(range, azimuth, radial_velocity)`:

```
x = ego_x + range cos(yaw + azimuth),   y = ego_y + range sin(yaw + azimuth)
radial_speed = radial_velocity + v cos(azimuth)
```

- **Ego-motion removal is done here and nowhere else.** The ego moves at `v`
  along its heading, so its own motion adds `−v cos(azimuth)` to the range rate
  of every target (docs/INTERFACES.md: "radial velocity is the range
  derivative ... including ego motion"). `v` is `twist.linear.x` of the
  associated odometry.
- After the correction, a static object reads 0 within the radar noise plus
  `v · 0.002` from the angle noise: at most 0.058 m/s at 4 m/s. Oncoming
  traffic reads its own range rate, which is negative.
- The radar reports the centre of each object, so a target is an object centre.
- Nearest first, at most 32. No classification: the works stay in the list.
- An empty detection list is valid ("nothing in the field of view") and is not
  stale.

## Panel classifier

There is no confidence score (none is published, and none is needed). The
validity rule is a pixel count:

- A pixel is **red** if its R value exceeds both G and B by at least 50. It is
  **green** if G exceeds both R and B by at least 50.
- **STOP** if at least 100 pixels are red and red has at least 4 times as many
  pixels as green. **GO** is the same rule with the colours swapped. Anything
  else is **UNKNOWN**.

Why these values (docs/INTERFACES.md: bounded ±18 noise, applied equally to the
three channels of a pixel):

- In the simulator, a disk pixel has 200 in its own channel and 25 in the
  others. Its margin is therefore 175, and noise cannot change it. A
  background or blank pixel has 35 in all three channels, so its margin is 0.
  The 50 threshold sits between the two.
- The disk has about 1018 pixels (radius 18). At least 100 (10 %) are required,
  which rejects a few stray pixels. The 4× dominance rejects a mixed panel.

### Temporal confirmation

- A class is reported only after **3 consecutive frames** agree (0.2 s after the
  first frame at 10 Hz).
- An UNKNOWN frame or a contrary frame restarts the count. Sense reports
  UNKNOWN at once, so **GO is withdrawn on the first non-GO frame**.
- A gap of more than 0.15 s between frames also restarts the count, because
  the frames are then not consecutive.
- A stale camera (no frame for 0.15 s) gives `PANEL_UNKNOWN`. An expired GO
  frame never remains permission.

## Health

| `sense_status` | When | `sense_state` |
|---|---|---|
| `SENSE_FAULT` | LiDAR not fresh or unusable, camera not fresh or malformed, or no odometry at all | `FAULT` |
| `SENSE_DEGRADED` | otherwise, radar not fresh or unusable, or beacon not valid | `DEGRADED` |
| `SENSE_OK` | everything fresh | `RUNNING` |

- The status is decided per scene and clears as soon as the evidence returns.
- Ages use a 1e-6 s tolerance, so an age of exactly one TTL still counts as
  fresh despite floating-point rounding (as in the simulator's own check).
- At start-up the first scenes are `FAULT` until LiDAR, camera and odometry
  have all arrived. Plan stops while that lasts.

## Starting a new episode

If sim time goes backwards, Sense clears every stream, the odometry history,
the panel filter and the cached beacon, and stops publishing until new input
arrives.

## Logging

Each change of `sense_state`, `stale_flags` or `panel_state` writes one line,
with the raw panel class of the last frame, the number of points and targets,
and whether the newest LiDAR and radar messages were usable:

```
Sense DEGRADED (stale 0x08, panel GO, raw GO, points 3, targets 2, lidar ok, radar ok)
```

Together with the Plan and Act transition lines, this explains when and why
the vehicle held or stopped.

## Constants

All are `constexpr` in `sense_logic.hpp`, each with its source.

| Constant | Value | Source |
|---|---|---|
| Stamp tolerance | 1e-6 s | docs/INTERFACES.md |
| Odometry history | 8 samples (0.4 s) | this document ("Association") |
| LiDAR, radar, camera TTL | 0.15 s | SENSE_PLAN_CONTRACT |
| Beacon validity | 1.2 s | docs/INTERFACES.md |
| Road-edge filter | \|y\| ≥ 3.0 m | SENSE_PLAN_CONTRACT |
| List bounds | 360 points, 32 targets | `Scene.msg` |
| Panel: margin, minimum pixels, dominance | 50, 100, 4× | this document |
| Panel confirmation | 3 consecutive frames | SENSE_PLAN_CONTRACT |

Sense has no ROS parameters. The graded launch passes only `use_sim_time`.

## Verification

```bash
colcon build --packages-select roadwork_solution_msgs roadwork_student
colcon test --packages-select roadwork_student && colcon test-result --verbose
```

**Unit tests: 19 gtests** in `test_sense_logic.cpp`.

- Ray and detection geometry in both frames, the drop rules (no return, out of
  range, road edge), unusable scans and radar messages, the 32-target cap and
  its nearest-first order.
- Odometry checks and the same-stamp association (no extrapolation).
- The classifier on synthetic panels and the confirmation filter: 3 frames,
  withdrawal on a contrary or blank frame, and a lost frame breaking the
  sequence.
- **Against the simulator's sensor model.** The tests include
  `roadwork_core/simulator.hpp` as ground truth (test-only dependency). They
  place the ego at 10 poses along the bypass (with yaw on the ramps), for
  S3 and S5, shifts −2/0/+2 and noise 0.05, and check that:
  - every published obstacle point lies on a world disc within the range
    noise, so no road edge or mis-projected ray reaches Plan;
  - the S5 obstacle (at the trigger pose) and the S3 traffic (30 m ahead of the
    entry stop) are each seen with at least 3 points;
  - every object in the radar field of view gives exactly one target at its
    centre, a static object reads within 0.058 m/s of 0 (never oncoming), and
    traffic reads its own range rate;
  - single-frame panel classification matches the truth on 70 frames
    (S1 GO, S2 STOP and GO, S4 blank and recovered, 10 seeds).

**Graded pipeline.** These runs use `challenge.launch.py student:=true`, on
2026-12-06. There were 28 runs (S1–S5 × 3 seeds, plus shift ±2, traffic 2 and
4 m/s, and noise 0 and 0.05), and all passed. Per-run results are in
[PLAN_NODE.md](PLAN_NODE.md#verification). The result JSONs, the node logs
and the runner scripts are in `results/d2_sense_2026-12-06/`. From the Sense
side:

- After start-up no scene had `SENSE_FAULT` or the LiDAR, radar or camera
  stale bit. The only stale bit was `STALE_BEACON` during the S4 outage, as
  expected.
- `HOLD_FOR_OBSTACLE` appeared only in S5, so no false obstacle point ever
  blocked the path.
- A live check of `/solution/scene` (S5, seed 7, noise 0.05, 299 scenes)
  found the following:
  - `odom_stamp` equalled `lidar_stamp` in every scene with fresh LiDAR, so
    the association error was zero.
  - The LiDAR evidence was at most 0.10 s old.
  - At most 63 obstacle points and 2 radar targets were published, with no
    point at |y| > 2.8 m and no non-finite value.

Extra runs on the final build, one at a time (`results/d2_sense_2026-12-06/extra/`):

| Run | Result |
|---|---|
| S5, seed 5, noise 0.05, **simulator visualisation on** | pass, clearance 0.887 m, no stale bit after start-up |
| S3, traffic 2 m/s, shift −2, noise 0.05 (slowest traffic, earliest ramp) | pass, clearance 1.648 m; held at the entry until the traffic had passed |
| S1, `sense_node` killed at 3.8 m/s | Plan `SCENE_STALE`, Act `SAFE_STOP`; speed 0.0 m/s 3 s later (`kill_sense.sh`) |

RViz itself was not run. Visual acceptance in RViz (docs/ACCEPTANCE.md, step 5)
is still to be recorded.

## Limitations

- **One scan only.** Points are not accumulated or tracked. Each scene shows
  what the newest scan sees. In this challenge every obstacle is a disc that is
  always in the LiDAR's line of sight when it matters.
- **Idealised sensors.** The radar models no occlusion, clutter or multipath.
  The camera is a panel crop, not a perspective image. Odometry is exact, which
  is what makes the zero-error association possible. With real odometry,
  same-stamp association would need interpolation and a bound on its error.
- **Lost packets.** A lost scan, or a scan whose odometry is lost, can set
  `STALE_LIDAR` for one tick, and then Plan stops. No run showed this.
- **A camera stream that stops** also stops a committed vehicle, because the
  camera is core evidence (SENSE_PLAN_CONTRACT, "Sense health"). No scenario
  produces a silent camera.

## For the D2 report

- **Panel recognition error.** `AgainstSimulator.PanelConfusionMatrixIsDiagonal`
  classifies 70 simulator frames (10 seeds) with no error. These frames are
  generated independently of the episodes. They are simulated panels and say
  nothing about real-world recognition.
- **GO latency.** GO is reported on the third GO frame, 0.2 s after the first,
  plus up to 0.1 s until the next scene.
- **Ablation.** Replacing the same-stamp association with the newest pose is a
  simple baseline. "Why not the newest pose" above predicts false road-edge
  points on the ramps.
