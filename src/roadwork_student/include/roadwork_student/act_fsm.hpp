// Act state machine: pure logic, no node, no clock (team_docs/ACT_NODE.md).
//
//   INIT      --inputs valid-->                 TRACKING
//   TRACKING  --any reason != NONE-->           SAFE_STOP (remember held plan stamp)
//   SAFE_STOP --valid and newer stamp-->        TRACKING
//   SAFE_STOP --valid but not newer-->          stay, reason WAITING_NEW_SEQ
//   any       --REASON_FAULT-->                 FAULT (latched until reset_fsm)
#pragma once

#include <cstdint>
#include <limits>

#include "roadwork_solution_msgs/msg/act_status.hpp"
#include "roadwork_solution_msgs/msg/plan.hpp"

namespace roadwork_student {

struct ActFsm {
  uint8_t state = roadwork_solution_msgs::msg::ActStatus::STATE_INIT;
  // Stamp (s) of the plan held when Act entered SAFE_STOP; +inf if none.
  double stopped_plan_stamp = std::numeric_limits<double>::infinity();
};

// Advances the state machine with this tick's validation result and returns the
// reason to report (it can become WAITING_NEW_SEQ or FAULT). `plan` is the plan
// Act holds, or nullptr; it must be non-null whenever `reason` is REASON_NONE.
uint8_t step_fsm(ActFsm & fsm, uint8_t reason,
                 const roadwork_solution_msgs::msg::Plan * plan);

// Episode reset (sim time went backwards): back to INIT.
void reset_fsm(ActFsm & fsm);

}  // namespace roadwork_student
