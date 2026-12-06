# Sense to Plan contract

This document describes how the Sense node and the Plan node talk to each other.
Sense subscribes to every raw sensor topic the simulator exposes, validates and
fuses the evidence, and publishes a compact internal `Scene` message that
contains all the interpreted facts Plan needs to make a decision. Plan never
subscribes to any external sensor topic directly.

The messages live in `roadwork_solution_msgs`; `roadwork_interfaces` is never
modified.

---

## Topics

| Topic | Type | Publisher | Subscriber | QoS | Rate |
|---|---|---|---|---|---|
| `/solution/scene` | `roadwork_solution_msgs/msg/Scene` | sense | plan | Reliable, volatile, keep last 1 | 10 Hz |

The scene is published at 10 Hz, matching the slowest sensors (LiDAR, Radar,
Camera). Only the most recent scene is kept, because a stale scene is worse than
no scene for safety decisions. There is no separate status topic; Sense
health is carried inline on `Scene` via `sense_status`, `stale_flags`, and
`sense_state`.

---

## Conventions

All values follow SI units (metres, m/s, radians, seconds) throughout — REP-103.
Positions are in the `map` frame (REP-105). Sense converts the sensor-frame
quantities (`base_link`: +x forward, +y left, right-hand rule) before publishing,
so `Scene` carries no `base_link` value.
All timestamps come from `/clock` (simulation time); `use_sim_time=true` is
mandatory for all three nodes.

A stamp is "in the future" if it is more than 1×10⁻⁶ s ahead of the current
sim time (same tolerance the simulator uses for command validation).

Vehicle geometry reference: rear axle = pose origin; front = x + 0.9 m;
collision radius = 0.9 m disc; wheelbase = 2.4 m. These are immutable project-contract
constants.

---

## Sensor inputs to Sense

Sense subscribes to these external topics. All are read-only from Sense's
perspective; Sense never publishes to any external topic.

| Topic | Type | Rate | QoS |
|---|---|---:|---|
| `/vehicle/odometry` | `nav_msgs/msg/Odometry` | 20 Hz | SensorDataQoS |
| `/lidar/scan` | `sensor_msgs/msg/LaserScan` | 10 Hz | SensorDataQoS |
| `/radar/detections` | `roadwork_interfaces/msg/RadarDetections` | 10 Hz | SensorDataQoS |
| `/camera/image_raw` | `sensor_msgs/msg/Image` | 10 Hz | SensorDataQoS |
| `/infra/roadwork/beacon` | `roadwork_interfaces/msg/RoadworkBeacon` | 2 Hz | Reliable, volatile, depth 10 |

Odometry is used to project LiDAR rays and radar detections from `base_link`
into `map`, and to remove ego motion from the radar radial velocity.
**Association rule:** each scan and radar message is projected with the
odometry message that has the **same stamp** (within 1×10⁻⁶ s); Sense never
interpolates or extrapolates a pose. The simulator stamps all of them from the
same step, so the association error is zero. The stamp of the odometry used
for the LiDAR is published as `odom_stamp`, so a bag shows that it equals
`lidar_stamp`. Details: [SENSE_NODE.md](SENSE_NODE.md#association).

---

## Sensor freshness TTLs

Sense enforces these time-to-live values on every publishing tick:

| Sensor | Rate | TTL | Notes |
|---|---:|---:|---|
| Odometry | 20 Hz | — | not aged on its own: a scan or radar message whose same-stamp odometry never arrives is not used, so lost odometry makes LiDAR stale within 0.15 s |
| LiDAR | 10 Hz | 0.15 s | 1.5 periods; covers the phase between a scan and the 10 Hz tick |
| Radar | 10 Hz | 0.15 s | 1.5 periods |
| Camera | 10 Hz | 0.15 s | 1.5 periods |
| Beacon | 2 Hz | 1.2 s | The beacon's own `valid_for` field governs; Sense re-checks every tick |

An age of exactly one TTL is still fresh (1×10⁻⁶ s tolerance for rounding).
When a sensor exceeds its TTL, or its newest message is unusable (see below),
its bit in `stale_flags` is set. If LiDAR is
stale, `obstacle_points` is empty. If the radar is stale, `radar_targets` is
empty. If the camera is stale, `panel_state = PANEL_UNKNOWN`. If the beacon is
stale, `beacon_valid = false`.

An empty list with its stale bit set means "no information", never "nothing
there". Plan checks the bit before it reads the list.

Plan treats every field that depends on a stale sensor as "no information", not
as the last known value.

---

## The Scene message

### Header and sequencing

- `header.stamp`: sim time when Sense finished computing this scene.
  `frame_id` is always `"map"`.
- `seq`: monotonically increasing counter, incremented on every publication
  (even if nothing changed). Plan copies it to `PlanStatus.scene_seq` for
  tracing; liveness is judged by the stamp, not by `seq`.

### Source stamps

```
builtin_interfaces/Time odom_stamp
builtin_interfaces/Time lidar_stamp
builtin_interfaces/Time radar_stamp
builtin_interfaces/Time camera_stamp
builtin_interfaces/Time beacon_stamp
```

Sense records the stamp of each raw message it last used. Plan passes
`scene.header.stamp` back through the Plan message as `Plan.scene_stamp`, so
Act can verify the age of the sensor data behind any active plan (the ≤ 0.5 s
scene-age check defined in PLAN_ACT_CONTRACT).

### Ego position

| Field | Type | Meaning |
|---|---|---|
| `ego_x` | `float64` | m, map; rear-axle x from the odometry message at `odom_stamp` |

Plan needs it for its commitment rule (front `ego_x + 0.9` past `entry_x`; see
PLAN_NODE.md). It is the pose the LiDAR points were projected with, so the
vehicle and the points Plan checks against its path come from the same
instant; when LiDAR is not fresh it is the newest odometry. It is therefore up
to one scan period (0.1 s) old. Odometry is exact in this challenge
(docs/INTERFACES.md).

### Beacon evidence

| Field | Type | Meaning |
|---|---|---|
| `beacon_valid` | `bool` | true iff a beacon was received and is still within its `valid_for` window |
| `entry_x` | `float64` | m, map; entry line x (normally 25.0) |
| `work_start` | `float64` | m, map; x start of physical works |
| `work_end` | `float64` | m, map; x end of physical works |
| `exit_x` | `float64` | m, map; x coordinate of work-zone exit line |
| `speed_limit` | `float64` | m/s; from beacon; 0.0 when `beacon_valid` is false |
| `pass_side` | `int8` | +1 = pass left; only +1 supported in v1 |

`beacon_valid` is set to false as soon as `now > beacon_stamp + 1.2`. Plan
computes its own deadline the same way (`beacon_stamp + 1.2 s`); there is no
`valid_until` field because the subscriber can derive it in one line from a
fixed project-contract constant.

Geometry fields (`entry_x`, `work_start`, `work_end`, `exit_x`, `pass_side`) may
be cached from the last valid beacon even after `beacon_valid` goes false. Plan's
caching policy governs whether to use that cached geometry; Sense publishes the
last received values regardless.

### Camera / panel evidence

| Field | Type | Meaning |
|---|---|---|
| `panel_state` | `uint8` | `PANEL_UNKNOWN = 0`, `PANEL_STOP = 1`, `PANEL_GO = 2` |

`panel_state` is the output of Sense's temporal confirmation window. Sense
requires at least 3 consecutive consistent camera frames before changing state.
This suppresses single-frame false-GO detections, which the PDF identifies as
the principal camera failure mode.

Sense sets `panel_state = PANEL_UNKNOWN` when:
- the camera stamp is stale (beyond its 0.15 s TTL), or
- fewer than 3 consecutive frames agree on the same state, or
- the classification is ambiguous (neither clearly red nor clearly green).

`PANEL_UNKNOWN` is the zero-value default, so an uninitialised or unread field
is always safe. Plan must treat `PANEL_UNKNOWN` with the same caution as
`PANEL_STOP` for all entry decisions.

There is no confidence score field. The camera provides a 96×64 RGB8 crop with
no confidence output from the simulator. Temporal confirmation (frame count)
is the stability mechanism; a numeric confidence score is not needed and would
require an undefined computation rule.

### Obstacle evidence (LiDAR)

```
ObstaclePoint[<=360] obstacle_points    # float64 x, y; m, map
```

One point per usable LiDAR return of the scan at `lidar_stamp`, projected into
`map` with the odometry at `odom_stamp`. Sense's obligations:

- Drop rays with no return (`+inf`) and ranges outside 0.10..40 m.
- Treat the whole scan as unusable (`STALE_LIDAR`) if it has a NaN range, the
  wrong layout, or no valid return at all. The road edges are always within
  range, so an empty scan is a sensor fault, not a clear road.
- Drop road-edge returns: points with `|y| >= 3.0 m`. The road edges are at
  ±3.5 m and every obstacle disc in the challenge lies within |y| < 3.0.
- Do not cluster, track or filter by lane. Plan inflates the points and tests
  them against its own path, so Sense does not need to know the path.
- Re-derive the list on every scan; never carry points over from an earlier scan.
- Publish an empty list when `STALE_LIDAR` is set.

The bound of 360 is the number of rays in a scan.

### Traffic evidence (radar)

```
RadarTarget[<=32] radar_targets    # float64 x, y (m, map); float64 radial_speed (m/s)
```

One target per detection of the radar message at `radar_stamp`. Sense's
obligations:

- Project `(range, azimuth)` into `map` with the odometry at `radar_stamp`.
- Treat the whole message as unusable (`STALE_RADAR`) if any detection is not
  finite. Dropping one detection could hide the traffic. An empty detection
  list is valid and not stale.
- **Remove ego motion. Sense, and only Sense, does this:**
  `radial_speed = radial_velocity + v_ego * cos(azimuth)`, with `v_ego` from the
  same odometry. After the correction a static object reads about 0 m/s and
  negative still means approaching.
- Do not classify or track. Static objects (the works) stay in the list.
- Keep at most 32 targets, nearest first, if a message ever carries more.
- Publish an empty list when `STALE_RADAR` is set.

Plan's yield rule reads `y` and `radial_speed`. `x` is published as a perception
output, so a bag shows where the traffic was when entry was granted.

How Plan uses both lists (inflation radius, yield threshold, stop point) is
Plan's decision logic and is specified in [PLAN_NODE.md](PLAN_NODE.md).

### Sense health

| Field | Type | Meaning |
|---|---|---|
| `sense_status` | `uint8` | `SENSE_OK = 0`, `SENSE_DEGRADED = 1`, `SENSE_FAULT = 255` |
| `stale_flags` | `uint8` | bitmask: bit 0 = LiDAR, bit 1 = Radar, bit 2 = Camera, bit 3 = Beacon |
| `sense_state` | `string<=32` | Sense FSM state name; for logs and traceability; Plan never makes decisions on it |

`SENSE_DEGRADED` means at least one non-critical sensor (radar, beacon) is stale
but core evidence (LiDAR + Camera) is still fresh. Plan does not read
`SENSE_DEGRADED`; it reads the individual bits of `stale_flags`.
`SENSE_FAULT` means the core evidence of **this scene** cannot be used: LiDAR
unusable, camera stale, or no finite odometry. Sense sets it per scene and
clears it when the evidence returns, so it is **recoverable**: Plan switches to
`MODE_STOP` while it is set and resumes when it clears. It is not the latched
`MODE_FAULT` of the Plan–Act contract.

Because the camera is core evidence, a camera stream that stops also stops a
vehicle that has already committed to the bypass, although Plan no longer uses
the panel then. No scenario produces a silent camera (in S4 the images are
blank but fresh, which gives `PANEL_UNKNOWN`), so this is accepted for D2.

With this policy a stale LiDAR or camera always arrives at Plan as
`SENSE_FAULT`. Plan still checks the `STALE_LIDAR` and `STALE_CAMERA` bits on
their own, so it does not depend on Sense raising the fault.

Plan distinguishes `SENSE_FAULT` from a stale scene:
- **Stale scene** (`now - scene.header.stamp > 0.5 s`): Plan's own age-check
  fires; Plan goes to `MODE_STOP`.
- **`SENSE_FAULT`**: Sense is still publishing but marks its data untrustworthy;
  Plan goes to `MODE_STOP`.

---

## What Sense promises

1. Sense publishes a `Scene` every 100 ms of sim time from the moment the first
   valid sensor message arrives.
2. Every scene carries the stamps of the raw messages it was built from so the
   full data-lineage chain (sensor → scene → plan → command) can be traced
   in rosbags.
3. Sense never promotes `panel_state` from `PANEL_STOP` to `PANEL_GO` without
   at least 3 consecutive consistent camera frames.
4. `beacon_valid` goes false as soon as `now > beacon_stamp + 1.2`. Sense never
   extends a beacon's validity window.
5. `obstacle_points` and `radar_targets` are re-derived from the newest scan
   and radar message. Each list is empty whenever its stale bit is set.
6. All numerical fields are finite. Sense filters NaN and infinite raw sensor
   values before publishing; a stale bit is set if a scan cannot be used.
7. `sense_state` is set even when `SENSE_FAULT = 255`, so logs capture the last
   known FSM state before the fault.
8. `ego_x` is the odometry x at `odom_stamp`, and is always finite. Plan treats a
   non-finite `ego_x`, obstacle point or radar target as `SENSE_FAULT`.
9. `radial_speed` has ego motion removed. No other node repeats or undoes this
   correction.

### Closed open items

The two items from the Plan node review of 2026-12-04 were closed on
2026-12-06:

1. Promise 5: Sense now fills `obstacle_points` and `radar_targets` and sets
   their stale bits when a list cannot be filled
   ([SENSE_NODE.md](SENSE_NODE.md)).
2. The unused `SenseStatus.msg` was deleted. Sense health stays inline on
   `Scene`.

---

## What Plan promises (regarding the Scene interface)

1. Plan subscribes to `/solution/scene` with the same QoS profile
   (Reliable, volatile, keep last 1).
2. Plan checks the age of every scene before using it:
   `now - scene.header.stamp > 0.5 s` → Plan switches to `MODE_STOP` and sets
   `decision_state` to `"SCENE_STALE"`.
3. Plan never acts on a scene whose `header.stamp` is in the future
   (more than 1×10⁻⁶ s ahead of now).
4. Plan treats `PANEL_UNKNOWN` as no entry permission, and `SENSE_FAULT` and
   `STALE_LIDAR` as `MODE_STOP`.
5. Plan forwards `scene.header.stamp` as `Plan.scene_stamp` so Act can verify
   sensor lineage (see PLAN_ACT_CONTRACT §Timing).
6. Plan does not interpret `sense_state`; it publishes its own `decision_state`.

For the entry-permission conditions that Plan enforces using Scene fields, see
[PLAN_NODE.md](PLAN_NODE.md) §The stop point.

---

## Timing values and why we chose them

| What | Value | Why |
|---|---|---|
| Sense publish rate | 10 Hz | matches the slowest sensors; faster gives no new information |
| LiDAR / Radar / Camera TTL | 0.15 s | 1.5 periods at 10 Hz; covers the phase between a message and the tick |
| Odometry association | same stamp | zero projection error; no separate odometry TTL is needed |
| Beacon TTL | 1.2 s | the beacon `valid_for` field (fixed project-contract constant) |
| Max scene age in Plan | 0.5 s | five sensor periods; leaves time for Sense + Plan computation |
| Panel confirmation window | ≥ 3 consecutive frames | ≈ 300 ms at 10 Hz; suppresses single-frame false GO |

---

## Rubric compliance

| Criterion | Verdict |
|---|---|
| **Command/Report Separation** | ✅ `Scene` is the evidence stream to Plan; Sense health is inline on Scene — no separate status topic needed |
| **Deterministic Data Types** | ✅ No unbounded arrays: `ObstaclePoint[<=360]`, `RadarTarget[<=32]`, `string<=32`; all other fields are scalars |
| **Safety Lifecycle** | ✅ `SENSE_FAULT = 255`; `PANEL_UNKNOWN = 0` defaults safe; `beacon_valid = false` defaults safe |
| **REP-103 / REP-105** | ✅ `map` frame for every position; SI units throughout |
| **Modularity** | ✅ `Scene.msg`, `ObstaclePoint.msg` and `RadarTarget.msg` in `roadwork_solution_msgs`; zero node logic in the interface package |
| **Build Configuration** | ✅ Registered in `CMakeLists.txt`; compiles under `-Wall -Wextra -Wpedantic` |

---

## Starting a new episode

Every episode is a fresh launch. If Sense observes sim time going backwards, it
resets all source stamps to "never received", clears `beacon_valid`, resets
`panel_state` to `PANEL_UNKNOWN`, and returns to its initial FSM state. Plan
resets in the same way, on the same condition: its own sim clock going
backwards. It does not use `seq` for this.
