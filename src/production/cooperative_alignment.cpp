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
constexpr uint32_t kCurrentRampStepMs = 3U;
constexpr uint32_t kCurrentSettleMs = 500U;
constexpr uint8_t kCurrentRampSteps = 100U;
constexpr uint8_t kCurrentSamples = 100U;
constexpr float kMinimumAlignmentCurrentA = 0.1F;
constexpr float kMinimumDominanceRatio = 1.5F;

bool due(const uint32_t nowMs, const uint32_t deadlineMs) {
  return static_cast<int32_t>(nowMs - deadlineMs) >= 0;
}

}  // namespace

CooperativeAlignment::CooperativeAlignment(
    BLDCMotor& motor, FixedHallSensor& hall,
    InlineCurrentSense& currentSense, const float voltageLimitV)
    : motor_(motor),
      hall_(hall),
      currentSense_(currentSense),
      voltageLimitV_(voltageLimitV),
      progress_(Progress::Idle),
      phase_(Phase::ForwardSweep),
      step_(0),
      nextStepMs_(0U),
      middleAngle_(0.0F),
      observedCurrentA_(0.0F),
      currentFinite_(true),
      failurePhase_("NONE"),
      failureDetail_("NONE"),
      previousVoltageLimitV_(0.0F),
      previousElectricalZero_(NOT_SET),
      previousSensorDirection_(Direction::UNKNOWN),
      previousMotorStatus_(FOCMotorStatus::motor_uninitialized),
      previousCurrentPinA_(NOT_SET),
      previousCurrentPinB_(NOT_SET),
      previousCurrentPinC_(NOT_SET),
      previousCurrentGainA_(0.0F),
      previousCurrentGainB_(0.0F),
      previousCurrentGainC_(0.0F),
      previousCurrentOffsetA_(0.0F),
      previousCurrentOffsetB_(0.0F),
      previousCurrentOffsetC_(0.0F),
      currentAverage_({0.0F, 0.0F, 0.0F}),
      currentSampleCount_(0U) {}

bool CooperativeAlignment::start(const uint32_t nowMs) {
  if (active() || !isfinite(voltageLimitV_) || voltageLimitV_ <= 0.0F) {
    failurePhase_ = "START";
    failureDetail_ = "INVALID_LIMIT";
    return false;
  }
  previousVoltageLimitV_ = motor_.voltage_limit;
  previousElectricalZero_ = motor_.zero_electric_angle;
  previousSensorDirection_ = motor_.sensor_direction;
  previousMotorStatus_ = motor_.motor_status;
  previousCurrentPinA_ = currentSense_.pinA;
  previousCurrentPinB_ = currentSense_.pinB;
  previousCurrentPinC_ = currentSense_.pinC;
  previousCurrentGainA_ = currentSense_.gain_a;
  previousCurrentGainB_ = currentSense_.gain_b;
  previousCurrentGainC_ = currentSense_.gain_c;
  previousCurrentOffsetA_ = currentSense_.offset_ia;
  previousCurrentOffsetB_ = currentSense_.offset_ib;
  previousCurrentOffsetC_ = currentSense_.offset_ic;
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
  failurePhase_ = "NONE";
  failureDetail_ = "NONE";
  progress_ = Progress::Running;
  return true;
}

CooperativeAlignment::Progress CooperativeAlignment::service(
    const uint32_t nowMs) {
  if (!active()) return progress_;
  sampleCurrent();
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
        fail("NO_HALL_MOVEMENT");
        break;
      }
      motor_.sensor_direction =
          middleAngle_ < endAngle ? Direction::CCW : Direction::CW;
      motor_.pp_check_result =
          fabsf(moved * static_cast<float>(motor_.pole_pairs) - kTwoPi) <=
          0.5F;
      if (!motor_.pp_check_result) {
        fail("POLE_PAIR_MISMATCH");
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
      step_ = 0;
      phase_ = Phase::CurrentARamp;
      nextStepMs_ = nowMs;
      break;
    case Phase::CurrentARamp: {
      const float zero = motor_.modulation_centered
                             ? motor_.driver->voltage_limit / 2.0F
                             : 0.0F;
      const float voltage = voltageLimitV_ * static_cast<float>(step_) /
                            static_cast<float>(kCurrentRampSteps);
      motor_.driver->setPwm(voltage + zero, zero, zero);
      ++step_;
      nextStepMs_ = nowMs + kCurrentRampStepMs;
      if (step_ >= kCurrentRampSteps) {
        phase_ = Phase::CurrentAWait;
        nextStepMs_ = nowMs + kCurrentSettleMs;
      }
      break;
    }
    case Phase::CurrentAWait:
      startCurrentSample();
      phase_ = Phase::CurrentASample;
      nextStepMs_ = nowMs;
      break;
    case Phase::CurrentASample:
      if (!collectCurrentSample()) {
        nextStepMs_ = nowMs + kCurrentRampStepMs;
        break;
      }
      motor_.driver->setPwm(0.0F, 0.0F, 0.0F);
      if (!alignCurrentPhaseA()) {
        fail(failureDetail_);
        break;
      }
      step_ = 0;
      phase_ = Phase::CurrentBRamp;
      nextStepMs_ = nowMs;
      break;
    case Phase::CurrentBRamp: {
      const float zero = motor_.modulation_centered
                             ? motor_.driver->voltage_limit / 2.0F
                             : 0.0F;
      const float voltage = voltageLimitV_ * static_cast<float>(step_) /
                            static_cast<float>(kCurrentRampSteps);
      motor_.driver->setPwm(zero, voltage + zero, zero);
      ++step_;
      nextStepMs_ = nowMs + kCurrentRampStepMs;
      if (step_ >= kCurrentRampSteps) {
        phase_ = Phase::CurrentBWait;
        nextStepMs_ = nowMs + kCurrentSettleMs;
      }
      break;
    }
    case Phase::CurrentBWait:
      startCurrentSample();
      phase_ = Phase::CurrentBSample;
      nextStepMs_ = nowMs;
      break;
    case Phase::CurrentBSample:
      if (!collectCurrentSample()) {
        nextStepMs_ = nowMs + kCurrentRampStepMs;
        break;
      }
      motor_.driver->setPwm(0.0F, 0.0F, 0.0F);
      if (!alignCurrentPhaseB()) {
        fail(failureDetail_);
        break;
      }
      motor_.disable();
      motor_.updateVoltageLimit(previousVoltageLimitV_);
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
    failurePhase_ = phaseName();
    failureDetail_ = "ABORTED";
    restorePreviousCalibration();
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
          currentSense_.gain_c,
          progress_ == Progress::Passed ? "COMPLETE" : failurePhase_,
          progress_ == Progress::Passed ? "NONE" : failureDetail_,
          observedCurrentA_};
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

void CooperativeAlignment::startCurrentSample() {
  currentAverage_ = currentSense_.getPhaseCurrents();
  currentSampleCount_ = 0U;
}

bool CooperativeAlignment::collectCurrentSample() {
  const PhaseCurrent_s sample = currentSense_.getPhaseCurrents();
  currentAverage_.a = currentAverage_.a * 0.6F + sample.a * 0.4F;
  currentAverage_.b = currentAverage_.b * 0.6F + sample.b * 0.4F;
  currentAverage_.c = currentAverage_.c * 0.6F + sample.c * 0.4F;
  ++currentSampleCount_;
  return currentSampleCount_ >= kCurrentSamples;
}

bool CooperativeAlignment::alignCurrentPhaseA() {
  if (!isfinite(currentAverage_.a) || !isfinite(currentAverage_.b) ||
      !isfinite(currentAverage_.c)) {
    failureDetail_ = "CURRENT_NONFINITE";
    return false;
  }
  const float magnitudes[] = {fabsf(currentAverage_.a),
                              fabsf(currentAverage_.b),
                              fabsf(currentAverage_.c)};
  uint8_t maximumIndex = 0U;
  float maximum = magnitudes[0];
  float second = 0.0F;
  for (uint8_t index = 1U; index < 3U; ++index) {
    if (magnitudes[index] > maximum) {
      second = maximum;
      maximum = magnitudes[index];
      maximumIndex = index;
    } else if (magnitudes[index] > second) {
      second = magnitudes[index];
    }
  }
  if (maximum < kMinimumAlignmentCurrentA) {
    failureDetail_ = "CURRENT_TOO_LOW";
    return false;
  }
  if (second <= 0.0F || maximum / second < kMinimumDominanceRatio) {
    failureDetail_ = "CURRENT_RATIO";
    return false;
  }
  if (maximumIndex == 2U) {
    failureDetail_ = "UNEXPECTED_CURRENT_CHANNEL";
    return false;
  }
  if (maximumIndex == 1U) {
    const int pin = currentSense_.pinA;
    currentSense_.pinA = currentSense_.pinB;
    currentSense_.pinB = pin;
    const float offset = currentSense_.offset_ia;
    currentSense_.offset_ia = currentSense_.offset_ib;
    currentSense_.offset_ib = offset;
    const float gain = currentSense_.gain_a;
    currentSense_.gain_a = currentSense_.gain_b;
    currentSense_.gain_b = gain;
    const float sample = currentAverage_.a;
    currentAverage_.a = currentAverage_.b;
    currentAverage_.b = sample;
  }
  if (currentAverage_.a < 0.0F) currentSense_.gain_a *= -1.0F;
  return true;
}

bool CooperativeAlignment::alignCurrentPhaseB() {
  if (!isfinite(currentAverage_.a) || !isfinite(currentAverage_.b) ||
      !isfinite(currentAverage_.c)) {
    failureDetail_ = "CURRENT_NONFINITE";
    return false;
  }
  const float magnitudes[] = {fabsf(currentAverage_.a),
                              fabsf(currentAverage_.b),
                              fabsf(currentAverage_.c)};
  uint8_t maximumIndex = 0U;
  float maximum = magnitudes[0];
  float second = 0.0F;
  for (uint8_t index = 1U; index < 3U; ++index) {
    if (magnitudes[index] > maximum) {
      second = maximum;
      maximum = magnitudes[index];
      maximumIndex = index;
    } else if (magnitudes[index] > second) {
      second = magnitudes[index];
    }
  }
  if (maximum < kMinimumAlignmentCurrentA) {
    failureDetail_ = "CURRENT_TOO_LOW";
    return false;
  }
  if (second <= 0.0F || maximum / second < kMinimumDominanceRatio) {
    failureDetail_ = "CURRENT_RATIO";
    return false;
  }
  if (maximumIndex != 1U) {
    failureDetail_ = "UNEXPECTED_CURRENT_CHANNEL";
    return false;
  }
  if (currentAverage_.b < 0.0F) currentSense_.gain_b *= -1.0F;
  return true;
}

const char* CooperativeAlignment::phaseName() const {
  switch (phase_) {
    case Phase::ForwardSweep:
      return "FORWARD_SWEEP";
    case Phase::CaptureMiddle:
      return "CAPTURE_MIDDLE";
    case Phase::ReverseSweep:
      return "REVERSE_SWEEP";
    case Phase::DirectionSettle:
      return "DIRECTION_SETTLE";
    case Phase::ElectricalZeroHold:
      return "ELECTRICAL_ZERO_HOLD";
    case Phase::ElectricalZeroSettle:
      return "ELECTRICAL_ZERO_SETTLE";
    case Phase::CurrentARamp:
      return "CURRENT_A_RAMP";
    case Phase::CurrentAWait:
      return "CURRENT_A_WAIT";
    case Phase::CurrentASample:
      return "CURRENT_A_SAMPLE";
    case Phase::CurrentBRamp:
      return "CURRENT_B_RAMP";
    case Phase::CurrentBWait:
      return "CURRENT_B_WAIT";
    case Phase::CurrentBSample:
      return "CURRENT_B_SAMPLE";
  }
  return "UNKNOWN";
}

void CooperativeAlignment::fail(const char* detail) {
  failurePhase_ = phaseName();
  failureDetail_ = detail;
  motor_.setPhaseVoltage(0.0F, 0.0F, 0.0F);
  motor_.disable();
  restorePreviousCalibration();
  progress_ = Progress::Failed;
}

void CooperativeAlignment::restorePreviousCalibration() {
  motor_.updateVoltageLimit(previousVoltageLimitV_);
  motor_.zero_electric_angle = previousElectricalZero_;
  motor_.sensor_direction = previousSensorDirection_;
  motor_.motor_status = previousMotorStatus_;
  currentSense_.pinA = previousCurrentPinA_;
  currentSense_.pinB = previousCurrentPinB_;
  currentSense_.pinC = previousCurrentPinC_;
  currentSense_.gain_a = previousCurrentGainA_;
  currentSense_.gain_b = previousCurrentGainB_;
  currentSense_.gain_c = previousCurrentGainC_;
  currentSense_.offset_ia = previousCurrentOffsetA_;
  currentSense_.offset_ib = previousCurrentOffsetB_;
  currentSense_.offset_ic = previousCurrentOffsetC_;
}

}  // namespace ligature
