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
    CurrentARamp,
    CurrentAWait,
    CurrentASample,
    CurrentBRamp,
    CurrentBWait,
    CurrentBSample,
  };

  void sampleCurrent();
  void startCurrentSample();
  bool collectCurrentSample();
  bool alignCurrentPhaseA();
  bool alignCurrentPhaseB();
  const char* phaseName() const;
  void fail(const char* detail);
  void restorePreviousCalibration();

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
  const char* failurePhase_;
  const char* failureDetail_;
  float previousVoltageLimitV_;
  float previousElectricalZero_;
  Direction previousSensorDirection_;
  FOCMotorStatus previousMotorStatus_;
  int previousCurrentPinA_;
  int previousCurrentPinB_;
  int previousCurrentPinC_;
  float previousCurrentGainA_;
  float previousCurrentGainB_;
  float previousCurrentGainC_;
  float previousCurrentOffsetA_;
  float previousCurrentOffsetB_;
  float previousCurrentOffsetC_;
  PhaseCurrent_s currentAverage_;
  uint8_t currentSampleCount_;
};

}  // namespace ligature
