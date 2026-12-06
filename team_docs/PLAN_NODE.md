# Plan node

This document is the Plan node's own contract: how it decides when the vehicle
may enter the work zone, when it is committed, how it yields to traffic and
stops for obstacles, what it does when information is missing, and how it builds
the path. The wire formats it uses are defined in
[SENSE_PLAN_CONTRACT.md](SENSE_PLAN_CONTRACT.md) (input) and
[PLAN_ACT_CONTRACT.md](PLAN_ACT_CONTRACT.md) (output). Scope: D2 (S1–S5).

Code: `src/roadwork_student/src/plan_node.cpp` (wiring),
`plan_decision.cpp` (decisions) and `path_builder.cpp` (path), the last two as
the ROS-free `plan_logic` library with gtests in `src/roadwork_student/test/`.

## Inputs and outputs

| Direction | Topic | Type | QoS | Rate |
|---|---|---|---|---|
| in | `/solution/scene` | `roadwork_solution_msgs/msg/Scene` | reliable, volatile, keep last 1 | 10 Hz |
| out | `/solution/plan` | `roadwork_solution_msgs/msg/Plan` | reliable, volatile, keep last 1 | 10 Hz |
| out | `/solution/plan_status` | `roadwork_solution_msgs/msg/PlanStatus` | reliable, volatile, keep last 10 | 10 Hz |
| out | `/solution/state` | `std_msgs/msg/String` (= `decision_state`) | reliable, volatile, keep last 10 | 10 Hz |
| out | `/solution/path` | `nav_msgs/msg/Path` | reliable, volatile, keep last 1 | 10 Hz, **debug only** |

A 10 Hz timer on the sim clock drives publishing, not the scene callback. Plan
therefore keeps publishing `MODE_STOP` when Sense goes silent. `/solution/path`
has an unbounded `poses[]` and is read only by RViz; no algorithm uses it.

Plan reads no ground truth: neither `/world/markers` nor `/challenge/metrics`.

## Decisions

One function, `decide()`, runs these checks in this order on every tick.
The first match wins. It uses no ROS clock or node; its only side effects are
Plan's memory (geometry cache, commitment and fault latches) and the path.

| # | Condition | `mode` | `PlanStatus.state` | `reason_code` / `decision_state` |
|---|---|---|---|---|
| 1 | FAULT latched | FAULT | FAULT | 255 `FAULT` |
| 2 | No scene received | STOP | INIT | 1 `NO_SCENE` |
| 3 | Scene stamp > now + 1e-6 s | STOP | SAFE_STOP | 2 `SCENE_FUTURE` |
| 4 | now − scene stamp > 0.5 s | STOP | SAFE_STOP | 3 `SCENE_STALE` |
| 5 | `sense_status == SENSE_FAULT`, or a non-finite value in `ego_x`, `obstacle_points` or `radar_targets` | STOP | SAFE_STOP | 4 `SENSE_FAULT` |
| 6 | `STALE_LIDAR` set | STOP | SAFE_STOP | 7 `LIDAR_STALE` |
| 7 | No valid beacon geometry cached | STOP | INIT | 5 `NO_GEOMETRY` |
| 8 | Built path fails `check_path` | FAULT (latched) | FAULT | 255 `FAULT` |
| 9 | The stop point is the entry stop | TRACK + stop | HOLD | 6 `ENTRY_DENIED` / `HOLD_AT_ENTRY` |
| 10 | The stop point is an obstacle stop (committed or not) | TRACK + stop | HOLD | 8 `PATH_BLOCKED` / `HOLD_FOR_OBSTACLE` |
| 11 | Not committed, no stop | TRACK | TRACKING | 0 / `ENTRY_GO` |
| 12 | Committed, no stop | TRACK | TRACKING | 0 / `COMMITTED` |

- **Row 5.** A NaN point or target would fail every comparison and so read as
  "no obstacle" or "no traffic". Plan rejects it at the interface.
- **Row 6.** Plan checks `STALE_LIDAR` itself so that an empty obstacle list is
  never read as a clear road. Today Sense also raises `SENSE_FAULT` in that
  case, so row 5 fires first; row 6 does not depend on that. For the same
  reason `DENY_CAMERA_STALE` cannot fire with the current Sense (a stale camera
  raises `SENSE_FAULT`). Plan keeps both checks because the contract defines
  the bits and does not promise the fault (SENSE_PLAN_CONTRACT, "Sense health").
- **Bad external input never causes FAULT.** Rows 2–7 are recoverable stops.
  Row 8 means Plan's own code produced an invalid path from geometry it had
  already accepted. The fault is latched until sim time goes backwards (episode
  reset), which matches "unrecoverable" in the Plan–Act contract.

### Beacon geometry

Plan caches `entry_x`, `work_start`, `work_end`, `exit_x` and `speed_limit` from
a scene only when **all** of the following hold:

- `beacon_valid` is true, and Plan's own check also passes: the beacon stamp is
  not in the future, and `now ≤ beacon_stamp + 1.2 s`.
- All five values are finite.
- `entry_x < work_start < work_end < exit_x`.
- `0 < speed_limit ≤ 4.0` m/s.
- `pass_side == +1`.
- The path builder can serve the geometry (`geometry_supported`):
  - the outbound ramp starts no more than 3.0 m before `entry_x`
    (`work_start − 16 ≥ entry_x − 3`; the assessed range gives starts of 24 to 28 m against the bound of 22 m);
  - the return ramp ends at or before `exit_x` and at least 4 m before the goal;
  - there is room for the dense stopping zone before the entry stop point.

A rejected beacon leaves the previous cache in place. **Once committed, the
cache is frozen**, so the path never changes shape during the crossing.

### Commitment

`committed` is latched as soon as the scene is valid and
`ego_x + 0.9 > entry_x`. It depends on **position only**, never on permission:

- If the front crosses while entry is denied, Plan logs a warning with the
  failed bits but still commits.
- A restarted Plan finds itself committed on its first valid scene.

The reason: an entry stop behind the front makes Act command speed 0
(`command_limiter.cpp`), which would leave the vehicle stopped in the opposing
lane.

### The stop point

The path either has one stop point or none. Speeds are 0 from the stop point to
the end of the path.

1. **Entry conditions** (only before commitment). Each failed condition sets its
   bit in `PlanStatus.deny_flags`:

   | Condition | Bit |
   |---|---|
   | `panel_state == PANEL_GO` (UNKNOWN is treated like STOP) | `DENY_PANEL = 1` |
   | Fresh, accepted beacon (as above) | `DENY_BEACON = 2` |
   | Camera not stale | `DENY_CAMERA_STALE = 4` |
   | Radar not stale | `DENY_RADAR_STALE = 8` |
   | No oncoming traffic (yield rule below) | `DENY_ONCOMING = 32` |

2. **Path check** (every tick, before and after commitment). `blocked` is the
   first path point with `x ≥ ego_x` that lies within
   `R = 0.9 + obstacle_margin = 1.4 m` of any point in `obstacle_points`. If one
   exists, `DENY_PATH_BLOCKED = 16` is set.
3. **Entry stop.** If not committed and any bit is set, the stop point is the
   exact entry stop point, `entry_x − 0.9 − stop_margin` = 23.8 m. A blocked
   bypass therefore holds the vehicle at the entry line; it does not drive into
   the opposing lane to wait there.
4. **Obstacle stop.** If the path is blocked, the stop point is no further than
   `blocked − 1`, the last free point. This applies before the entry line too
   (the nearer stop wins) and may lie behind the vehicle, in which case every
   point ahead has speed 0.
   - **Which stop is reported.** The stop that wins names the state. An
     obstacle stop nearer than the entry stop is `PATH_BLOCKED` /
     `HOLD_FOR_OBSTACLE` (row 10) even before commitment; the failed entry
     conditions still show in `deny_flags`. If both fall on the same point, it
     is the entry stop (row 9), so its stop line is exactly `entry_x`.
5. **Stop line.** `has_stop_line` is true when a stop point exists, and
   `stop_line_x = path[stop].x + 0.9 + stop_margin`. For the entry stop this is
   exactly `entry_x`. For an obstacle stop it gives Act's stop-line limiter a
   second, independent stop with no change to Act.

After commitment only `DENY_PATH_BLOCKED` is evaluated. On the commitment tick
itself `deny_flags` shows what was denied while crossing.

Plan adds no hysteresis of its own: Sense already requires 3 consistent camera
frames before it reports GO. Permission is withdrawn on the first tick that any
condition fails, and the stop point comes back.

### Yield rule (S3)

A radar target is **oncoming** when `y > 0` (opposing lane) and
`radial_speed < −0.5 m/s`. Sense has already removed ego motion from
`radial_speed` (SENSE_PLAN_CONTRACT).

- **Threshold.** A static target shows at most 0.2 m/s (0.05 m/s radar noise plus
  0.15 m/s from the odometry speed lagging one step while braking at 3 m/s²).
  The slowest traffic, 2 m/s seen at the 60° edge of the field of view, shows
  2·cos 60° = 1.0 m/s. The threshold sits between the two.
- **Release.** The traffic leaves the ±60° field of view when it is 2.0 m ahead
  of the rear axle (3.5 m lateral offset / tan 60°). Entry is granted on that
  tick. The path stays in the own lane until the outbound ramp, so the two discs
  pass in separate lanes. Measured gap: **1.70 m** at 2, 3 and 4 m/s.
- **Horizon.** S3 traffic starts at x = 82 m, inside the 80 m radar range from
  the start pose onwards.
- **Limitations.**
  - A vehicle that is still beyond 80 m when entry is granted is not seen. At
    4 m/s it could reach the bypass before the ego has cleared it (about 11.6 s
    from rest). S3 as specified cannot produce this.
  - After commitment Plan does not react to radar. Traffic that enters the
    bypass is handled only when its LiDAR points block the path.

### Information-loss policy

| Evidence | Before commitment | After commitment |
|---|---|---|
| Scene stale or future | MODE_STOP | MODE_STOP |
| `SENSE_FAULT` (Sense: LiDAR unusable, camera stream silent, or no odometry) | MODE_STOP | MODE_STOP |
| `STALE_LIDAR` (Plan's own check) | MODE_STOP | MODE_STOP |
| Panel not GO, including blank frames (S4) | entry denied | ignored |
| Beacon stale (S4) | entry denied | ignored (frozen geometry) |
| Radar stale | entry denied | ignored (the LiDAR path check still runs) |

- "Blanket braking on a lost beacon is not required" (docs/INTERFACES.md): after
  commitment the frozen geometry and the current LiDAR evidence are enough.
- A blank camera image is a fresh image, so S4 gives `PANEL_UNKNOWN`, not a
  silent camera. A camera *stream* that stops makes Sense raise `SENSE_FAULT`,
  which stops a committed vehicle too. That is Sense's policy; Plan follows it.
- Known limitation: if Plan restarts mid-crossing **and** no valid beacon is
  available yet, row 7 stops the vehicle until one arrives.

## Path and speed

The path is rebuilt and checked on every tick. It depends only on the cached
geometry; the stop point and `v_max` set the speeds.

**Grid**

- 0.4 m spacing in x from the start (5.0, −1.75). The arc length stays ≤ 0.5 m
  on the ramps (max 0.43 m).
- 0.2 m spacing over the 4 m before the entry stop point and before the goal,
  the two stops that must be exact.
- Always contains the exact entry stop point (23.8 m) and the exact goal
  (80.2, −1.75). `build_path` returns the index of the entry stop point.
- An obstacle stop is a clearance stop, not an exact one, and uses the 0.4 m
  grid. Sensor noise can move it by one grid point; `obstacle_margin` covers that.
- 209 points (bound 250).

**Lateral profile** (quintic smooth steps, so the path is C2 where the ramps join):

| Section | From | To | y |
|---|---|---|---|
| own lane | start | `work_start − 16` | −1.75 |
| outbound ramp (16 m) | `work_start − 16` | `work_start` | −1.75 → +1.75 |
| bypass | `work_start` | `work_end + 2` | +1.75 |
| return ramp (16 m) | `work_end + 2` | `work_end + 18` | +1.75 → −1.75 |
| own lane | | goal | −1.75 |

Both ramps have a fixed length, so the shape is the same for every `work_shift`
and only moves along x. Computed for shifts −2 to +2:

| Property | Value | Limit |
|---|---|---|
| Disc clearance to the works | 1.60 m | > 0 |
| Peak steering angle | 0.18 rad | 0.45 rad |
| Peak steering rate at 3.8 m/s / 4.0 m/s | 0.47 / 0.49 rad/s | 0.6 rad/s |
| Opposing-lane occupancy (y + 0.9 > 0), rear-axle x | [31.7, 61.3] + shift on the curve; path points 31.8 to 61.0 at shift 0 | front ≥ 25, rear ≤ `exit_x` + 0.9 |

At shift −2 the outbound ramp starts at x = 24, before the entry line. The
lateral offset is 0 at the entry stop point and 8 mm at x = 25.

**Speed profile**

- Every point gets `v_max = min(speed_limit, v_cruise)`.
- Speed 0 from the stop point on, and at the goal.
- One backward pass at `a_dec` (1.8 m/s²) brakes into those zeros.
- There is **no acceleration pass**. `PlanPoint.speed` is the **maximum** speed
  at the point. The vehicle's own 1.5 m/s² limit shapes every acceleration, and
  accelerating later than the profile allows is never unsafe. A stop that is
  released (GO, traffic passed, obstacle gone) therefore needs no bookkeeping:
  the next path simply has no zeros there.
- So the speed never rises along the path (PLAN_ACT_CONTRACT, path rule 8).
  Act depends on it: it reads the speed only at its projection, so a zero under
  the vehicle with faster points ahead would hold the vehicle forever.

**Checks in `check_path`** (any failure triggers row 8). These are the Plan→Act
wire rules and the lane rule:

- size ≤ 250
- all values finite and speeds non-negative
- strictly forward, starting at or behind 5.0
- spacing ≤ 0.5 m
- exact goal with speed 0
- speed ≤ limit
- speed 0 from the stop point on
- opposing-lane occupancy only inside the entry..exit region
- deceleration ≤ 2.0 m/s²

Curvature and steering rate are not checked at runtime. The shape is fixed up to
translation, so the unit tests check them once for every shift, at 4.0 m/s. A
test also builds the path with every possible stop index at every shift and
expects `check_path` to pass, because a false alarm would latch FAULT.
The rule that speed never rises is not checked at runtime either: it holds by
construction, and a unit test checks it for every stop index at every shift.

`scripts/generate_plan_test_data.py` implements the same model, and its
fixtures match `build_path` to within their rounding (5e-4).

### S5 budget

The obstacle (radius 0.65 at (57 + shift, 1.75)) appears when the rear axle
passes 45 + shift, at least 12 m ahead.

- First blocked path point: x = 55.0 + shift. Stop point: 54.6 + shift.
- Available: 9.6 m. Needed: 5.5 m (0.4 s delay at 3.8 m/s, plus 3.8² / (2·1.8)).
- Measured with the stub (exact points): the vehicle comes to rest 0.013 m
  before the stop point, with 0.89 m disc clearance, and resumes when the
  obstacle disappears.
- **Worst case with LiDAR noise.** The first blocked point is inside the 1.4 m
  radius by only 0.02 m. Returns that read up to 0.05 m too far can free it, and
  the stop then moves one grid point to 55.0 + shift, where the disc clearance
  is **0.48 m**. This is safe and is covered by a unit test. With the real
  Sense (2026-12-06, 7 runs, noise 0 to 0.05, shifts −2/0/+2) it never
  occurred: the clearance was 0.886–0.888 m in every run (see Verification).

## Parameters

Only tuning values are ROS parameters. The graded launch
(`roadwork_sim/challenge.launch.py`) passes only `use_sim_time`, so **the code
defaults are the graded configuration**. They are defined once, as the
default values of `PlanParams` (`path_builder.hpp`); `plan_node` declares its
parameters with them, and the unit test `Params.ConfigFileMatchesCodeDefaults`
fails if `config/plan.yaml` differs. The node checks the bounds at startup.

| Parameter | Value | Bounds | Source |
|---|---|---|---|
| `scene_timeout` | 0.5 s | > 0 | SENSE_PLAN_CONTRACT |
| `v_cruise` | 3.8 m/s | (0, 4.0] | below the 4.05 m/s violation threshold and Act's 3.9 m/s cap |
| `a_dec` | 1.8 m/s² | (0, 2.0] | PLAN_ACT_CONTRACT planning deceleration |
| `stop_margin` | 0.3 m | [0, 1] | front stops at 24.7 m. Act's backstop uses 0.2 m, so Plan's stop point always comes first (intentional). |
| `obstacle_margin` | 0.5 m | [0, 1] | added to the 0.9 m disc radius; covers LiDAR noise (≤ 0.05 m), one 0.4 m grid step along the path and tracking error (measured ≤ 0.14 m) |

Contract constants are `constexpr` in the code, each with its source: plan
period 0.1 s and validity 0.3 s, future tolerance 1e-6 s, vehicle geometry and
limits, beacon validity 1.2 s, default speed limit 4.0 m/s, goal, grid and ramp
layout, and the −0.5 m/s oncoming threshold.

## Lab concepts used

| Lab concept | Where it appears in Plan |
|---|---|
| LAB8: inflate obstacles because the vehicle is not a point | Path check with obstacle points inflated by 0.9 + 0.5 m |
| LAB8: perception publishes the map, the planner inflates and checks | Sense publishes points; Plan tests them against its own path |
| LAB8: a path is not a trajectory | Path geometry plus a speed upper bound; Act does the tracking |
| LAB8: "no path" can be a useful safety result | A blocked path gives a hold, not a failure |
| LAB7: predict while no correction is available | Frozen beacon geometry after commitment |
| LAB7: a lost reference is not a valid reference | Stale evidence is no evidence: no entry, and stale LiDAR stops |
| LAB7: correct by confidence, do not jump | Recovery needs 3 GO frames and a fresh beacon |
| LAB7: ground truth is for evaluation only | No `/world/markers` or `/challenge/metrics` inputs |

No A* search and no Kalman filter are used: the road is one corridor with one
bypass, and odometry is exact.

## Verification

```bash
colcon build --packages-select roadwork_solution_msgs roadwork_student roadwork_test_tools
colcon test --packages-select roadwork_student && colcon test-result --verbose
```

**Unit tests:** 64 gtests (32 path, 32 decision). They cover every row of the
decision table, every `DENY_*` bit, beacon rejection, the commitment edge cases
(restart at x = 40, crossing while denied, front exactly at the line), the yield
rule (static, own-lane and departing targets do not deny; the slowest traffic at
the edge of the field of view does), NaN evidence, the obstacle stop (last free
point, stop behind the vehicle, obstacle before the entry line reported as
`HOLD_FOR_OBSTACLE`, works never block), the path invariants (including speed
never rising, at every stop index) for `work_shift ∈ {−2, −1, 0, 1, 2}`, and
that `config/plan.yaml` equals the code defaults. The node wiring in
`plan_node.cpp` (timer, reset on sim time going backwards, message filling) has
no automated test; it is exercised only by the integration runs below.

**Integration tests with the stub.** `roadwork_test_tools/scene_stub` publishes
a scripted `Scene` built from odometry and from the scenario script in
docs/SCENARIOS.md. It is a **test tool only**: it reads no camera, LiDAR, radar
or beacon, and uses the scenario number and sim time, which a solution may not.
It applies the real sensor limits (LiDAR 40 m; radar 80 m and ±60°) and reports
the works and the S5 disc as static radar targets.

```bash
ros2 launch roadwork_test_tools stub_pipeline.launch.py scenario:=2 go_after:=10.0
ros2 launch roadwork_test_tools stub_pipeline.launch.py scenario:=3 traffic_speed:=4.0 rviz:=false
ros2 launch roadwork_test_tools stub_pipeline.launch.py scenario:=5 work_shift:=-2.0 rviz:=false
```

All `challenge.launch.py` arguments are passed through, plus `go_after`, the sim
time in seconds at which the scripted panel turns GO.

Results below are from 2026-11-17 and were not re-run after the 2026-12-04
changes. Those changes leave every path and speed profile unchanged; they
only rename the state of an obstacle stop that lies before the entry line,
which none of S1–S5 produces.

Results with the stub, seed 1, noise 0.02, no visualisation, 2026-11-17. Every
run finished with no collision, off-road, entry, lane or speed violation, and a
maximum speed of 3.80 m/s.

| Run | Time | Min clearance | Observed |
|---|---|---|---|
| S1, shift −2 / 0 / +2 | 22.5 / 22.6 / 22.4 s | 1.65 m | no stop |
| S2 (GO at 10 s), shift −2 / 0 / +2 | 27.35 s | 1.65 m | held at 23.80 m (front 24.70 m); front crossed at 10.8 s |
| S3, traffic 2 m/s | 45.5 s | 1.65 m (works); 1.70 m to traffic | `HOLD_AT_ENTRY` with `ONCOMING`; released at 28.2 s |
| S3, traffic 3 m/s | 36.15 s | 1.65 m; 1.70 m to traffic | released at 18.9 s |
| S3, traffic 4 m/s (also at shift −2) | 31.45 s | 1.65 m; 1.70 m to traffic | released at 14.2 s |
| S4 | 25.6 s | 1.65 m | `HOLD_AT_ENTRY` with `PANEL` from 2.1 s, `PANEL\|BEACON` from 2.8 s; released at 8.3 s; front crossed at 9.0 s |
| S5, shift −2 / 0 / +2 | 29.7 / 29.6 / 29.6 s | 0.89 m | `HOLD_FOR_OBSTACLE` 0.2 s after the obstacle appeared; at rest at 54.59 m + shift for the rest of the 8 s |

- **Stop accuracy (AGENTS.md §3).** From odometry, the vehicle came to rest
  0.013 m *before* the S5 stop point at all three shifts, and exactly on the
  23.80 m entry stop point in S2, S3 and S4. No overshoot was observed.
- **Tracking error.** `ActStatus.cross_track_error` stayed within 0.14 m in
  every run.
- **Node loss (S1, node killed at t ≈ 9 s, vehicle at 3.8 m/s).**
  - `scene_stub` killed: Plan reported `SCENE_STALE`, Act went to `SAFE_STOP`,
    and the vehicle was at rest 1.3 s later.
  - `plan_node` killed: Act went to `SAFE_STOP` with `PLAN_EXPIRED`, and the
    vehicle was at rest 1.3 s later.
- `rejected_commands` (1 to 6) comes from starting the nodes shortly after the
  simulator, not from Plan.

**With the real Sense node: the graded pipeline.** These runs use the graded
launch, `challenge.launch.py student:=true rviz:=false visualize:=false`, on
2026-12-06, after Sense started filling `obstacle_points` and `radar_targets`
([SENSE_NODE.md](SENSE_NODE.md)). There were **28 runs and all passed**. Every
run finished with no collision, off-road, entry, lane or speed violation and
no timeout, and the maximum speed was 3.80 m/s in every run. Defaults: shift 0,
traffic 3 m/s, noise 0.02.

| Scenario | Runs | Time | Min clearance | Stopped |
|---|---|---|---|---|
| S1 | seeds 1–3; shift −2 and +2 at noise 0.05 | 22.85–22.90 s | 1.647–1.651 m | 0.80–0.85 s (start-up) |
| S2 | seeds 1–3; shift +2 at noise 0 | 27.65 s | 1.647–1.649 m | 3.45–3.50 s |
| S3, 3 m/s | seeds 1–3 | 36.25 s | 1.647–1.649 m | 12.1 s |
| S3, 2 m/s | noise 0.05; shift +2 at noise 0 | 45.55 s | 1.650–1.651 m | 21.35–21.4 s |
| S3, 4 m/s | noise 0.05; shift −2 | 31.55 s | 1.648–1.649 m | 7.4–7.45 s |
| S4 | seeds 1–3; shift −2 at noise 0.05; shift +2 at noise 0 | 25.65 s | 1.648–1.651 m | 1.4–1.6 s |
| S5 | seeds 1–3; shift −2 and +2 at noise 0.05; noise 0.05; noise 0 | 29.85–29.95 s | 0.886–0.888 m | 5.55–5.65 s |

- The S3 clearance is the minimum over the works and the traffic, so the
  traffic never came closer than 1.647 m.
- Times are within 0.05–0.4 s of the stub runs above. The real Sense adds up to
  one scan period (0.1 s) of evidence age.
- **Logs.** No run raised `SENSE_FAULT`, `LIDAR_STALE` or `RADAR_STALE` after
  start-up. `HOLD_FOR_OBSTACLE` appeared only in S5, once per run, so no
  LiDAR point ever blocked the path in S1–S4. S3 held at the entry with
  `ONCOMING` until the traffic had passed. While the traffic's LiDAR points
  lay on the bypass, `PATH_BLOCKED` was set as well (deny `0x30`); the entry
  stop was nearer, so the vehicle still held at the entry line. S4 held with
  `PANEL`, then `PANEL|BEACON`, then `PANEL` once the beacon returned, and
  was released on the third GO frame.
- `rejected_commands` was 1 to 6 (start-up only, as above).
- Result JSONs, logs and runner scripts: `results/d2_sense_2026-12-06/`.

## For the D2 report

- **Tracking error:** use `ActStatus.cross_track_error`. The planned speed is an
  upper bound, so a speed error against the profile has no meaning.
- **Reaction latency:** `lidar_stamp` of the scene → Plan `header.stamp` of the
  first `HOLD_FOR_OBSTACLE` → first slower `/vehicle/command`.
- **Baseline:** the `D1` tag on S3 and S5 (no radar rule, no obstacle response).
