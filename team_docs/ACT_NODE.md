# Act node

This document is the Act node's own contract: how it validates its inputs, its
state machine, how it tracks the path and how it limits every command before it
reaches the simulator. The wire format it uses is defined in
[PLAN_ACT_CONTRACT.md](PLAN_ACT_CONTRACT.md). Scope: D2 (S1–S5).

Act makes **no scenario decisions**. Entry permission, yielding (S3), waiting on
missing information (S4) and obstacle stops (S5) are Plan's decisions
([PLAN_NODE.md](PLAN_NODE.md)); they reach Act as a stop line, `MODE_STOP`, or
lower path speeds. Act does not subscribe to the Scene, LiDAR or radar. Its
stop-line limiter is the independent second layer behind Plan's speed profile.

Code: `src/roadwork_student/src/act_node.cpp` (wiring), with the ROS-free
`act_logic` library: `act_validator.cpp` (input checks), `act_fsm.cpp` (state
machine), `pure_pursuit.cpp` (tracking) and `command_limiter.cpp` (limits).
The library takes the current time as a `double`; gtests are in
`src/roadwork_student/test/test_act_logic.cpp`.

## Inputs and outputs

| Direction | Topic | Type | QoS | Rate |
|---|---|---|---|---|
| in | `/solution/plan` | `roadwork_solution_msgs/msg/Plan` | reliable, volatile, keep last 1 | 10 Hz |
| in | `/vehicle/odometry` | `nav_msgs/msg/Odometry` | SensorDataQoS | 20 Hz |
| out | `/vehicle/command` | `roadwork_interfaces/msg/VehicleCommand` | reliable, volatile, keep last 10 | 20 Hz |
| out | `/solution/act_status` | `roadwork_solution_msgs/msg/ActStatus` | reliable, volatile, keep last 10 | 20 Hz |

Act is the only publisher of `/vehicle/command`. A 20 Hz timer on the sim clock
(`control_period` 0.05 s) drives every tick; callbacks only store the latest
message. From the first non-zero sim time, every tick publishes one command
(stamped with sim time, `frame_id = base_link`) and one `ActStatus`. Act refuses
to start with `use_sim_time = false`.

## Each tick

1. `validate_inputs()` → one reason code.
2. `step_fsm()` → new state and the reason to report.
3. TRACKING: `track_path()` → raw speed and steering; `limit_command()` → the
   command. Any other state: speed 0, steering held at its previous value
   (snapping it to 0 would break the 0.6 rad/s slew limit).
4. Publish the command and `ActStatus`; log one line on each state/reason change.

The slew limit uses `dt`, the sim time since the previous tick, capped at two
control periods so a stalled clock cannot unlock a large steering step. If sim
time goes backwards, Act forgets the plan, odometry and steering and returns to
INIT.

## Validation (`act_validator.cpp`)

The first failing check wins, so a reason always means the same thing.

| # | Check | Reason |
|---|---|---|
| 1 | no plan received | `NO_PLAN` |
| 2 | `mode == MODE_FAULT` (honoured even when late) | `FAULT` |
| 3 | plan stamp > now + 1e-6 s | `PLAN_FUTURE` |
| 4 | now > `valid_until`, or now − stamp > 0.3 s | `PLAN_EXPIRED` |
| 5 | `mode == MODE_STOP` | `PLAN_MODE_STOP` |
| 6 | now − `scene_stamp` > 0.5 s | `SCENE_STALE` |
| 7 | malformed: unknown mode, `frame_id != "map"`, empty path, non-finite or negative point value, `speed_limit` non-finite or ≤ 0, non-finite `stop_line_x` while active | `PLAN_MALFORMED` |
| 8 | no odometry | `ODOM_STALE` (the contract has no `NO_ODOM`) |
| 9 | non-finite position, orientation or speed | `ODOM_MALFORMED` |
| 10 | now − odometry stamp > 0.15 s | `ODOM_STALE` |

`MODE_STOP` (5) is checked before the scene age (6): a fresh stop order is
always obeyed, and Plan's plans before its first scene are `MODE_STOP` with
`scene_stamp = 0`. Before 2026-12-04 the order was reversed and Act reported
`SCENE_STALE` for them (open item from the Plan review, now closed).

## State machine (`act_fsm.cpp`)

```
INIT      --inputs valid-->                 TRACKING
TRACKING  --any reason != NONE-->           SAFE_STOP (remember the held plan's stamp)
SAFE_STOP --valid and newer stamp-->        TRACKING
SAFE_STOP --valid but not newer-->          stay, reason WAITING_NEW_SEQ
any       --REASON_FAULT-->                 FAULT (latched until episode reset)
```

- INIT lasts until the first valid input. A bad plan in INIT is reported with
  its reason but does not move Act to SAFE_STOP.
- **Recovery rule:** a valid plan whose `header.stamp` is strictly newer than
  the stamp of the plan Act held when it stopped. Sim time is monotonic within
  an episode, so this works when a restarted Plan resets `seq` to 1. It prevents
  resuming on the same plan after, for example, odometry comes back.

## Tracking: pure pursuit (`pure_pursuit.cpp`)

The odometry pose is the rear axle, which is the reference of the rear-axle
bicycle model, so the law applies directly.

1. **Projection.** Closest point to the rear axle over all path segments
   (segment index, parameter t, path heading).
2. **Lookahead distance.** `Ld = clamp(lookahead_gain · |v|, lookahead_min, lookahead_max)`
   = `clamp(1.0 s · |v|, 2.5 m, 6.0 m)`.
3. **Lookahead point.** Walk `Ld` along the path from the projection,
   interpolating inside segments (no snapping to vertices, so no steering
   chatter). Past the goal, the point is extended along the last segment so
   `Ld` does not collapse near the goal.
4. **Steering.** With the target at `(xv, yv)` in the vehicle frame and
   `ld² = xv² + yv²`: `κ = 2·yv / ld²`, `δ = atan(L·κ)`, L = 2.4 m.
5. **Speed.** `PlanPoint.speed` is a maximum. Act takes it at the projection,
   linearly interpolated between the two points around the vehicle. On a
   braking ramp (`v² ∝ distance`) the chord lies below the curve, so this is
   conservative. Beyond the end of the path the speed is 0. The vehicle's own
   1.5 m/s² limit shapes acceleration.
6. **Errors** for `ActStatus`: cross-track error = signed distance to the
   projection, **positive left of the path**; heading error = wrap(yaw − path
   heading). `target_index` is the path point nearest the projection.

Until 2026-12-04 Act also took the speed 0.5 m ahead (`speed_preview`,
`max(v(s), v(s + 0.5))`). It existed for the D1 profile, where a released stop
left a 0 m/s point under a parked vehicle. Plan's D2 profile has no rising
section (`v_max`, then a braking ramp into zeros that run to the end of the
path), so the `max()` could never raise the speed and was removed.

## Command limiter (`command_limiter.cpp`)

Applied in this order. A flag is set only if that limit changed the value on
that tick.

| # | Limit | Rule | `limit_flags` |
|---|---|---|---|
| 1 | Speed cap | `v ≤ min(plan.speed_limit, speed_cap = 3.9)` | `LIMIT_SPEED = 1` |
| 2 | Stop line (while `has_stop_line`) | `d = stop_line_x − stop_margin − (x + 0.9) − v·control_delay`; `v ≤ √(2·stop_decel·d)`, 0 if `d ≤ 0` | `LIMIT_STOP_LINE = 2` |
| 3 | Steering clamp | `|δ| ≤ 0.45` | `LIMIT_STEER_CLAMP = 4` |
| 4 | Steering slew (last) | `|δ − δ_prev| ≤ 0.6 · dt` | `LIMIT_STEER_SLEW = 8` |
| 5 | Guard | non-finite → speed 0, steering held | — |

Speed is floored at 0 (no reverse). Act can only lower what Plan asks for.

- **Stop line behind the front (S5).** Plan's obstacle stop line can lie behind
  the vehicle front. Then `d ≤ 0` and Act commands 0 at once. The simulator
  brakes at up to 3 m/s².
- **Margins.** Act's `stop_margin` (0.2 m) is smaller than Plan's (0.3 m), so
  Plan's speed profile stops the vehicle first and Act's limiter only acts when
  that profile is wrong (PLAN_ACT_CONTRACT, "How we stop").
- **Stop-line curve.** `stop_decel` 2.0 m/s² (below the 3.0 m/s² vehicle limit)
  and a 0.1 s allowance for command delay.

## Parameters

`config/act.yaml`. The graded launch (`roadwork_sim/challenge.launch.py`) passes
only `use_sim_time`, so **the defaults in `act_node.cpp` are the graded
configuration**; they are equal to `act.yaml` today. The node checks the bounds
at startup and logs every value on one line.

| Parameter | Value | Source |
|---|---|---|
| `control_period` | 0.05 s | simulator step, 20 Hz |
| `plan_timeout` | 0.3 s | PLAN_ACT_CONTRACT timing table |
| `scene_timeout` | 0.5 s | PLAN_ACT_CONTRACT timing table |
| `odom_timeout` | 0.15 s | three odometry periods |
| `future_tolerance` | 1e-6 s | docs/INTERFACES.md |
| `speed_cap` | 3.9 m/s | limit 4.0, violation above 4.05 |
| `max_steer` / `max_steer_rate` | 0.45 rad / 0.6 rad/s | vehicle limits |
| `wheelbase` / `front_offset` | 2.4 m / 0.9 m | vehicle geometry |
| `lookahead_gain` / `_min` / `_max` | 1.0 s / 2.5 m / 6.0 m | tuning |
| `stop_decel` | 2.0 m/s² | PLAN_ACT_CONTRACT planning deceleration |
| `stop_margin` | 0.2 m | smaller than Plan's 0.3 m |
| `control_delay` | 0.1 s | command and odometry delay allowance |

## Failure behaviour

| Event | Act's response |
|---|---|
| Plan stops publishing or dies | `PLAN_EXPIRED` within 0.3 s, SAFE_STOP, speed 0 |
| Plan restarts | its first plans are `MODE_STOP` (`PLAN_MODE_STOP`); then TRACKING on the first valid plan with a newer stamp |
| Sense dies | Plan sends `MODE_STOP` (`PLAN_MODE_STOP`); Act's own `SCENE_STALE` check is a second layer |
| Odometry stale or invalid | `ODOM_STALE` / `ODOM_MALFORMED`, SAFE_STOP |
| Plan sends `MODE_FAULT` | FAULT, latched until the episode resets |
| Act dies | no commands; the simulator brakes when the last command is older than 0.30 s (designed behaviour; Act cannot act once dead) |
| Act restarts | INIT, then TRACKING on the next valid plan. Known limitation: the slew limiter starts from steering 0, not the vehicle's actual angle; the simulator limits the real slew, so this is safe |

## Verification

```bash
colcon build --packages-select roadwork_solution_msgs roadwork_student roadwork_test_tools
colcon test --packages-select roadwork_student && colcon test-result --verbose
```

**Unit tests:** 47 gtests in `test_act_logic.cpp`:

- **Validator (17):** every reason code and the check order, including
  `MODE_STOP` with `scene_stamp = 0`, `MODE_FAULT` when late, an expired
  `MODE_STOP`, stale scene before malformed path, every malformed variant,
  odometry, plan-before-odometry, the newer-stamp rule and the reason strings.
- **State machine (6):** INIT waits, every problem stops TRACKING, SAFE_STOP
  waits for a newer stamp even when `seq` restarts, FAULT latched from every
  state, reset.
- **Pure pursuit (13):** cross-track and steering signs, the steering law,
  interpolated and extended lookahead, lookahead clamping, speed at the
  projection, speed 0 from a stop point on, restart from a released stop, no
  motion at or past the goal, nearest index, empty path.
- **Limiter (11):** each flag, the stop-line curve, a stop line behind the front
  (S5), clamp then slew, no reverse, non-finite input.

**Integration (2026-12-04, stub pipeline, seed 1, noise 0.02, no
visualisation).** Plan and Act real; `scene_stub` instead of Sense. All passed
with no collision, off-road, entry, lane or speed violation; max speed 3.8 m/s.

| Run | Time | Min clearance | Stopped |
|---|---|---|---|
| S1 | 22.55 s | 1.65 m | 0.5 s |
| S2 (GO at 10 s) | 27.35 s | 1.65 m | 3.2 s |
| S3 (traffic 3 m/s) | 36.15 s | 1.65 m | 12.1 s |
| S5 | 29.3 s | 0.887 m | 5.1 s |
| S5, `work_shift` −2 | 29.4 s | 0.888 m | 5.15 s |
| S1, Plan killed at ≈ 8 s and restarted 4 s later | 28.1 s | 1.65 m | 4.25 s |

In the last run Act logged `TRACKING → SAFE_STOP (PLAN_EXPIRED)`, then
`PLAN_MODE_STOP` from the restarted Plan before its first scene, then
`SAFE_STOP → TRACKING` once Plan recommitted. In every run Act reported
`PLAN_MODE_STOP` (not `SCENE_STALE`) before Plan's first scene.

## For the D2 report

- **Tracking error:** `ActStatus.cross_track_error` against the path Act was
  tracking. A speed error against the profile has no meaning, because the
  profile is an upper bound.
- **Act's share of reaction latency:** from the stamp of the first Plan with
  the new stop to the first `/vehicle/command` with a lower speed. Act uses the
  newest plan on its next tick, so this is at most one control period (50 ms)
  plus transport; match the plan with `ActStatus.plan_seq`.
- **Limiter activity:** the count of ticks with each `limit_flags` bit.
