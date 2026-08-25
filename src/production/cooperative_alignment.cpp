#include "production/cooperative_alignment.h"

#include <math.h>

namespace ligature {
namespace {

constexpr float kTwoPi = 6.28318530718F;
constexpr float kThreePiOverTwo = 4.71238898038F;
constexpr float kMinimumMovement = kTwoPi / 101.0F;
constexpr uint32_t kSweepStepMs = 2U;
constexpr uint32_t kDirectionSettleMs = 200U;
constexpr uint32_t kElectricalZeroHoldMs = 700U;
constexpr uint32_t kElectricalZeroSettleMs = 200U;

bool due(const uint32_t nowMs, const uint32_t deadlineMs) {
  return static_cast<int32_t>(nowMs - deadlineMs) >= 0;
}

}  // namespace

CooperativeAlignment::CooperativeAlignment(
    BLDCMotor& motor, FixedHallSensor& hall,
    InlineCurrentSense& currentSense, const float voltageLimitV,
    const float currentLimitA)
    : motor_(motor),
      hall_(hall),
      currentSense_(currentSense),
      voltageLimitV_(voltageLimitV),
      currentLimitA_(currentLimitA),
      progress_(Progress::Idle),
      phase_(Phase::ForwardSweep),
      step_(0),
      nextStepMs_(0U),
      middleAngle_(0.0F),
      observedCurrentA_(0.0F),
      currentFinite_(true) {}

bool CooperativeAlignment::start(const uint32_t nowMs) {
  if (active() || !isfinite(voltageLimitV_) || voltageLimitV_ <= 0.0F ||
      !isfinite(currentLimitA_) || currentLimitA_ <= 0.0F) {
    return false;
  }
  motor_.sensor_direction = Direction::UNKNOWN;
  motor_.zero_electric_angle = NOT_SET;
  motor_.pp_check_result = false;
  motor_.voltage_sensor_align = voltageLimitV_;
  motor_.updateVoltageLimit(voltageLimitV_);
  motor_.motor_status = FOCMotorStatus::motor_calibrating;
  motor_.enable();
  phase_ = Phase::ForwardSweep;
  step_ = 0;
  nextStepMs_ = nowMs;
  middleAngle_ = 0.0F;
  observedCurrentA_ = 0.0F;
  currentFinite_ = true;
  progress_ = Progress::Running;
  return true;
}

CooperativeAlignment::Progress CooperativeAlignment::service(
    const uint32_t nowMs) {
  if (!active()) return progress_;
  sampleCurrent();
  if (!currentFinite_ || observedCurrentA_ > currentLimitA_) {
    fail();
    return progress_;
  }
  if (!due(nowMs, nextStepMs_)) return progress_;

  switch (phase_) {
    case Phase::ForwardSweep: {
      const float angle = kThreePiOverTwo +
                          kTwoPi * static_cast<float>(step_) / 500.0F;
      motor_.setPhaseVoltage(voltageLimitV_, 0.0F, angle);
      hall_.update();
      ++step_;
      nextStepMs_ = nowMs + kSweepStepMs;
      if (step_ > 500) phase_ = Phase::CaptureMiddle;
      break;
    }
    case Phase::CaptureMiddle:
      hall_.update();
      middleAngle_ = hall_.getAngle();
      step_ = 500;
      phase_ = Phase::ReverseSweep;
      break;
    case Phase::ReverseSweep: {
      const float angle = kThreePiOverTwo +
                          kTwoPi * static_cast<float>(step_) / 500.0F;
      motor_.setPhaseVoltage(voltageLimitV_, 0.0F, angle);
      hall_.update();
      --step_;
      nextStepMs_ = nowMs + kSweepStepMs;
      if (step_ < 0) {
        motor_.setPhaseVoltage(0.0F, 0.0F, 0.0F);
        phase_ = Phase::DirectionSettle;
        nextStepMs_ = nowMs + kDirectionSettleMs;
      }
      break;
    }
    case Phase::DirectionSettle: {
      hall_.update();
      const float endAngle = hall_.getAngle();
      const float moved = fabsf(middleAngle_ - endAngle);
      if (moved < kMinimumMovement) {
        fail();
        break;
      }
      motor_.sensor_direction =
          middleAngle_ < endAngle ? Direction::CCW : Direction::CW;
      motor_.pp_check_result =
          fabsf(moved * static_cast<float>(motor_.pole_pairs) - kTwoPi) <=
          0.5F;
      if (!motor_.pp_check_result) {
        fail();
        break;
      }
      motor_.zero_electric_angle = 0.0F;
      motor_.setPhaseVoltage(voltageLimitV_, 0.0F, kThreePiOverTwo);
      phase_ = Phase::ElectricalZeroHold;
      nextStepMs_ = nowMs + kElectricalZeroHoldMs;
      break;
    }
    case Phase::ElectricalZeroHold:
      hall_.update();
      motor_.zero_electric_angle = 0.0F;
      motor_.zero_electric_angle = motor_.electricalAngle();
      motor_.setPhaseVoltage(0.0F, 0.0F, 0.0F);
      phase_ = Phase::ElectricalZeroSettle;
      nextStepMs_ = nowMs + kElectricalZeroSettleMs;
      break;
    case Phase::ElectricalZeroSettle:
      motor_.disable();
      motor_.motor_status = FOCMotorStatus::motor_ready;
      progress_ = Progress::Passed;
      break;
  }
  return progress_;
}

void CooperativeAlignment::abort() {
  if (progress_ == Progress::Idle) return;
  motor_.setPhaseVoltage(0.0F, 0.0F, 0.0F);
  motor_.disable();
  if (progress_ == Progress::Running) {
    motor_.motor_status = FOCMotorStatus::motor_calib_failed;
    progress_ = Progress::Failed;
  }
}

AlignmentResult CooperativeAlignment::result() const {
  const char* direction = motor_.sensor_direction == Direction::CW
                              ? "CW"
                              : motor_.sensor_direction == Direction::CCW
                                    ? "CCW"
                                    : "UNKNOWN";
  return {progress_ == Progress::Passed,
          motor_.zero_electric_angle,
          direction,
          currentSense_.pinA,
          currentSense_.pinB,
          currentSense_.pinC,
          currentSense_.gain_a,
          currentSense_.gain_b,
          currentSense_.gain_c};
}

void CooperativeAlignment::sampleCurrent() {
  const PhaseCurrent_s current = currentSense_.getPhaseCurrents();
  const float values[] = {current.a, current.b, current.c};
  for (const float value : values) {
    if (!isfinite(value)) {
      currentFinite_ = false;
      continue;
    }
    observedCurrentA_ = fmaxf(observedCurrentA_, fabsf(value));
  }
}

void CooperativeAlignment::fail() {
  motor_.setPhaseVoltage(0.0F, 0.0F, 0.0F);
  motor_.disable();
  motor_.motor_status = FOCMotorStatus::motor_calib_failed;
  progress_ = Progress::Failed;
}

}  // namespace ligature
