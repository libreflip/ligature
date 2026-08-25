#pragma once

#include <SimpleFOC.h>

#include "production/controller.h"
#include "production/fixed_hall_sensor.h"

namespace ligature {

class CooperativeAlignment {
 public:
  enum class Progress : uint8_t {
    Idle,
    Running,
    Passed,
    Failed,
  };

  CooperativeAlignment(BLDCMotor& motor, FixedHallSensor& hall,
                       InlineCurrentSense& currentSense, float voltageLimitV,
                       float currentLimitA);

  bool start(uint32_t nowMs);
  Progress service(uint32_t nowMs);
  void abort();

  bool active() const { return progress_ == Progress::Running; }
  float observedCurrentA() const { return observedCurrentA_; }
  bool currentFinite() const { return currentFinite_; }
  AlignmentResult result() const;

 private:
  enum class Phase : uint8_t {
    ForwardSweep,
    CaptureMiddle,
    ReverseSweep,
    DirectionSettle,
    ElectricalZeroHold,
    ElectricalZeroSettle,
  };

  void sampleCurrent();
  void fail();

  BLDCMotor& motor_;
  FixedHallSensor& hall_;
  InlineCurrentSense& currentSense_;
  float voltageLimitV_;
  float currentLimitA_;
  Progress progress_;
  Phase phase_;
  int16_t step_;
  uint32_t nextStepMs_;
  float middleAngle_;
  float observedCurrentA_;
  bool currentFinite_;
};

}  // namespace ligature
