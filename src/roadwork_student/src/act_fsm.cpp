#include "roadwork_student/act_fsm.hpp"

#include "roadwork_student/act_validator.hpp"
#include "roadwork_student/time_utils.hpp"

namespace roadwork_student {

using ActStatus = roadwork_solution_msgs::msg::ActStatus;
using Plan = roadwork_solution_msgs::msg::Plan;

uint8_t step_fsm(ActFsm & fsm, uint8_t reason, const Plan * plan) {
  if (reason == ActStatus::REASON_FAULT) {
    fsm.state = ActStatus::STATE_FAULT;
  }
  switch (fsm.state) {
    case ActStatus::STATE_INIT:
      if (reason == ActStatus::REASON_NONE) {
        fsm.state = ActStatus::STATE_TRACKING;
      }
      break;
    case ActStatus::STATE_TRACKING:
      if (reason != ActStatus::REASON_NONE) {
        fsm.state = ActStatus::STATE_SAFE_STOP;
        fsm.stopped_plan_stamp = plan ? to_seconds(plan->header.stamp)
                                      : std::numeric_limits<double>::infinity();
      }
      break;
    case ActStatus::STATE_SAFE_STOP:
      if (reason == ActStatus::REASON_NONE) {
        if (plan != nullptr && is_newer_plan(*plan, fsm.stopped_plan_stamp)) {
          fsm.state = ActStatus::STATE_TRACKING;
        } else {
          reason = ActStatus::REASON_WAITING_NEW_SEQ;
        }
      }
      break;
    case ActStatus::STATE_FAULT:
    default:
      fsm.state = ActStatus::STATE_FAULT;
      reason = ActStatus::REASON_FAULT;
      break;
  }
  return reason;
}

void reset_fsm(ActFsm & fsm) {
  fsm = ActFsm{};
}

}  // namespace roadwork_student
