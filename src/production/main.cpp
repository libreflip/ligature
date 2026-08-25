#include <Arduino.h>
#include <SimpleFOC.h>
#include <math.h>

#include "production/commissioned_config.h"
#include "production/cooperative_alignment.h"
#include "production/controller.h"
#include "production/fixed_hall_sensor.h"
#include "production/studio_policy.h"
#include "serial_baud.h"

namespace {

using ligature::Controller;
using ligature::DriveMode;
using ligature::DriveRequest;
using ligature::AlignmentResult;
using ligature::CooperativeAlignment;
using ligature::LineSink;
using ligature::Observation;
using ligature::StudioAction;

constexpr uint8_t kMotor0PwmA = 32;
constexpr uint8_t kMotor0PwmB = 33;
constexpr uint8_t kMotor0PwmC = 25;
constexpr uint8_t kMotor1PwmA = 26;
constexpr uint8_t kMotor1PwmB = 27;
constexpr uint8_t kMotor1PwmC = 14;
constexpr uint8_t kMotor1CurrentA = 35;
constexpr uint8_t kMotor1CurrentB = 34;
constexpr uint8_t kHallPinA = 23;
constexpr uint8_t kHallPinB = 5;
constexpr uint8_t kHallPinC = 13;
constexpr uint8_t kMotorPolePairs = 4;
constexpr float kSupplyVoltage = 24.0F;
constexpr float kNominalShuntOhms = 0.01F;
constexpr float kNominalAmplifierGain = 50.0F;
constexpr float kAlignmentVoltage = 1.5F;
constexpr uint8_t kSerialBytesPerLoop = 8U;
constexpr uint16_t kAdcClipMargin = 8U;

#ifndef LIGATURE_ENDSTOP_PIN
constexpr int8_t kEndstopPin = -1;
#else
constexpr int8_t kEndstopPin = LIGATURE_ENDSTOP_PIN;
#endif

// Candidate values from geared-motor commissioning. They do not make the
// assembled lift-axis configuration commissioned; see commissioned_config.h.
constexpr float kStoredElectricalZero = 5.235988F;

BLDCDriver3PWM driver(kMotor1PwmA, kMotor1PwmB, kMotor1PwmC);
BLDCMotor motor(kMotorPolePairs);
FixedHallSensor hall(kHallPinA, kHallPinB, kHallPinC, kMotorPolePairs);
InlineCurrentSense currentSense(kNominalShuntOhms, kNominalAmplifierGain,
                                kMotor1CurrentA, kMotor1CurrentB);
Commander commander(Serial);
CooperativeAlignment alignment(motor, hall, currentSense, kAlignmentVoltage,
                               ligature::kCommissionedConfig.maximumCurrentA);

class SerialSink : public LineSink {
 public:
  void writeLine(const char* line) override { Serial.println(line); }
};

SerialSink serialSink;
Controller controller(ligature::kCommissionedConfig, serialSink);
bool driverInitialized = false;
bool motorInitialized = false;
bool currentSenseInitialized = false;
bool motorActive = false;
char lineBuffer[ligature::kMaximumProductionLine + 2U] = {};
size_t lineLength = 0U;
bool discardingLine = false;
uint32_t previousLoopUs = 0U;
bool controlDeadlineMissed = false;

bool currentAdcClipped() {
  if (!currentSenseInitialized) return false;
  const uint16_t rawA = analogRead(kMotor1CurrentA);
  const uint16_t rawB = analogRead(kMotor1CurrentB);
  constexpr uint16_t kAdcMaximum = 4095U;
  return rawA <= kAdcClipMargin || rawA >= kAdcMaximum - kAdcClipMargin ||
         rawB <= kAdcClipMargin || rawB >= kAdcMaximum - kAdcClipMargin;
}

void holdUnusedChannelLow() {
  digitalWrite(kMotor0PwmA, LOW);
  digitalWrite(kMotor0PwmB, LOW);
  digitalWrite(kMotor0PwmC, LOW);
}

void allPwmOff() {
  motor.target = motor.shaft_angle;
  motor.current_sp = 0.0F;
  if (motorInitialized) motor.disable();
  if (driverInitialized) driver.disable();
  motorActive = false;
  holdUnusedChannelLow();
}

void IRAM_ATTR hallA() { hall.handleA(); }
void IRAM_ATTR hallB() { hall.handleB(); }
void IRAM_ATTR hallC() { hall.handleC(); }

Observation observe() {
  const float observedCurrent =
      alignment.active() ? alignment.observedCurrentA() : motor.current.q;
  return {
      millis(),
      motor.shaft_angle,
      motor.shaft_velocity,
      observedCurrent,
      motor.voltage.q,
      static_cast<int8_t>(hall.hallState()),
      kEndstopPin >= 0 ? digitalRead(kEndstopPin) == LOW : false,
      hall.sequenceValid() && hall.electricSector() >= 0,
      alignment.active()
          ? alignment.currentFinite()
          : isfinite(motor.current.q) && isfinite(motor.current.d),
      currentAdcClipped(),
      controlDeadlineMissed,
      motor.current_sp,
  };
}

void enableMotorAtCurrentAngle() {
  if (!motorInitialized || motorActive) return;
  motor.target = motor.shaft_angle;
  motor.current_sp = 0.0F;
  motor.PID_velocity.reset();
  motor.PID_current_q.reset();
  motor.PID_current_d.reset();
  motor.enable();
  motorActive = true;
}

void applyDriveRequest(const DriveRequest& request) {
  switch (request.mode) {
    case DriveMode::PwmOff:
      if (alignment.active()) alignment.abort();
      allPwmOff();
      return;
    case DriveMode::Alignment:
      if (!alignment.active() &&
          (!driverInitialized || !currentSenseInitialized ||
           !motorInitialized || !alignment.start(millis()))) {
        const AlignmentResult failed = {false, 0.0F, "UNKNOWN", -1, -1, -1,
                                        0.0F, 0.0F, 0.0F};
        controller.alignmentComplete(failed, observe());
      }
      return;
    case DriveMode::HoldAngle:
    case DriveMode::Position:
      motor.updateTorqueControlType(TorqueControlType::foc_current);
      motor.updateMotionControlType(MotionControlType::angle);
      motor.updateCurrentLimit(request.currentLimitA);
      motor.updateVelocityLimit(request.speedLimitRadS > 0.0F
                                    ? request.speedLimitRadS
                                    : motor.velocity_limit);
      motor.target = request.target;
      enableMotorAtCurrentAngle();
      motor.target = request.target;
      return;
    case DriveMode::Velocity:
      motor.updateTorqueControlType(TorqueControlType::foc_current);
      motor.updateMotionControlType(MotionControlType::velocity);
      motor.updateCurrentLimit(request.currentLimitA);
      motor.target = request.target;
      enableMotorAtCurrentAngle();
      motor.target = request.target;
      return;
    case DriveMode::Torque:
      motor.updateTorqueControlType(TorqueControlType::foc_current);
      motor.updateMotionControlType(MotionControlType::torque);
      motor.updateCurrentLimit(request.currentLimitA);
      motor.target = request.target;
      enableMotorAtCurrentAngle();
      motor.target = request.target;
      return;
  }
}

void applyPositionSettleDeadband(const DriveRequest& request) {
  if (!motorActive ||
      (request.mode != DriveMode::Position &&
       request.mode != DriveMode::HoldAngle)) {
    return;
  }
  const float toleranceRad =
      ligature::kCommissionedConfig.positionToleranceMm /
      ligature::kCommissionedConfig.millimetresPerRadian;
  if (!isfinite(toleranceRad) || toleranceRad <= 0.0F ||
      fabsf(request.target - motor.shaft_angle) > toleranceRad) {
    return;
  }
  motor.current_sp = 0.0F;
  motor.shaft_velocity_sp = 0.0F;
  motor.PID_velocity.reset();
}

void processLine() {
  if (lineLength != 0U && lineBuffer[lineLength - 1U] == '\r') {
    --lineLength;
  }
  lineBuffer[lineLength] = '\0';
  if (ligature::productionLookingLine(lineBuffer, lineLength)) {
    motor.monitor_variables = 0U;
    motor.monitor_downsample = 0U;
    controller.acceptLine(lineBuffer, lineLength, observe());
    lineLength = 0U;
    return;
  }

  const ligature::StudioDecision decision = ligature::evaluateStudioLine(
      lineBuffer, lineLength, controller.state(),
      ligature::kCommissionedConfig);
  if (decision.action == StudioAction::Reject) {
    controller.acceptLine(lineBuffer, lineLength, observe());
    lineLength = 0U;
    return;
  }

  lineBuffer[lineLength] = '\n';
  lineBuffer[lineLength + 1U] = '\0';
  if (decision.action == StudioAction::CommanderGlobal) {
    commander.run(lineBuffer);
  } else {
    if (decision.action == StudioAction::Target) {
      float target = 0.0F;
      if (!ligature::parseStudioValue(lineBuffer + 1U, target) ||
          !controller.updateStudioTarget(target)) {
        Serial.println("error STUDIO REASON:SOFT_LIMIT");
        lineLength = 0U;
        return;
      }
    }
    commander.motor(&motor, lineBuffer + 1U);
    if (decision.runtimeModified) {
      if (lineBuffer[1] == 'L' && lineBuffer[2] == 'C') {
        controller.updateRuntimeCurrentLimit(motor.current_limit);
      } else {
        controller.markRuntimeModified();
      }
    }
  }
  lineLength = 0U;
}

void serviceBoundedSerial() {
  uint8_t serviced = 0U;
  while (Serial.available() > 0 && serviced < kSerialBytesPerLoop) {
    ++serviced;
    const char input = static_cast<char>(Serial.read());
    if (input == '\n') {
      if (discardingLine) {
        Serial.println("error LINE REASON:LINE_TOO_LONG");
        discardingLine = false;
        lineLength = 0U;
      } else {
        processLine();
      }
      continue;
    }
    if (discardingLine) continue;
    if (lineLength < ligature::kMaximumProductionLine ||
        (lineLength == ligature::kMaximumProductionLine && input == '\r')) {
      lineBuffer[lineLength++] = input;
    } else {
      discardingLine = true;
    }
  }
}

void configureMotor() {
  motor.linkSensor(&hall);
  motor.linkDriver(&driver);
  motor.linkCurrentSense(&currentSense);
  motor.phase_resistance = 0.545F;
  motor.phase_inductance = 0.000265F;
  motor.axis_inductance = {0.000210F, 0.000265F};
  motor.PID_current_q.P = 0.166504F;
  motor.PID_current_q.I = 342.434F;
  motor.PID_current_d.P = 0.131947F;
  motor.PID_current_d.I = 342.434F;
  motor.PID_current_q.output_ramp = 10000.0F;
  motor.PID_current_d.output_ramp = 10000.0F;
  motor.LPF_current_q.Tf = 0.000318F;
  motor.LPF_current_d.Tf = 0.000318F;
  motor.PID_velocity.P = 0.03F;
  motor.PID_velocity.I = 0.05F;
  motor.PID_velocity.D = 0.0F;
  motor.PID_velocity.output_ramp = 30.0F;
  motor.LPF_velocity.Tf = 0.02F;
  motor.P_angle.P = 10.0F;
  motor.P_angle.output_ramp = 100.0F;
  motor.updateTorqueControlType(TorqueControlType::foc_current);
  motor.updateMotionControlType(MotionControlType::angle);
  motor.updateVoltageLimit(ligature::kCommissionedConfig.voltageLimitV);
  motor.updateCurrentLimit(ligature::kCommissionedConfig.currentLimitA);
  motor.updateVelocityLimit(100.0F);
  motor.feed_forward_current = {0.0F, 0.0F};
  motor.feed_forward_voltage = {0.0F, 0.0F};
  motor.sensor_direction = Direction::CCW;
  motor.zero_electric_angle = kStoredElectricalZero;
  currentSense.skip_align = true;
}

}  // namespace

void setup() {
  digitalWrite(kMotor0PwmA, LOW);
  digitalWrite(kMotor0PwmB, LOW);
  digitalWrite(kMotor0PwmC, LOW);
  digitalWrite(kMotor1PwmA, LOW);
  digitalWrite(kMotor1PwmB, LOW);
  digitalWrite(kMotor1PwmC, LOW);
  pinMode(kMotor0PwmA, OUTPUT);
  pinMode(kMotor0PwmB, OUTPUT);
  pinMode(kMotor0PwmC, OUTPUT);
  pinMode(kMotor1PwmA, OUTPUT);
  pinMode(kMotor1PwmB, OUTPUT);
  pinMode(kMotor1PwmC, OUTPUT);
  if (kEndstopPin >= 0) pinMode(kEndstopPin, INPUT_PULLUP);

  hall.pullup = Pullup::USE_EXTERN;
  hall.init();
  hall.enableInterrupts(hallA, hallB, hallC);

  Serial.begin(kSerialBaud);
  delay(100);

  driver.voltage_power_supply = kSupplyVoltage;
  driver.voltage_limit = ligature::kCommissionedConfig.maximumVoltageV;
  driverInitialized = driver.init();
  driver.disable();
  currentSense.linkDriver(&driver);
  if (driverInitialized) currentSenseInitialized = currentSense.init();
  configureMotor();
  motor.useMonitoring(Serial);
  motor.monitor_variables = 0U;
  motor.monitor_downsample = 0U;

  if (driverInitialized && currentSenseInitialized) {
    motorInitialized = motor.init() != 0;
    motor.disable();
  }
  // Stored calibration makes initFOC motionless. An uncommissioned image does
  // not call it; M40 remains the only operation allowed to align electrically.
  if (ligature::kCommissionedConfig.commissioned && motorInitialized) {
    motorInitialized = motor.initFOC() != 0;
    motor.disable();
  }
  allPwmOff();
  controller.reset(observe(), currentSenseInitialized && motorInitialized);
  Serial.printf(
      "boot APP:production STATE:%s PWM:OFF COMMISSIONED:%d "
      "DRIVER_INIT:%d CURRENT_SENSE_INIT:%d ENDSTOP_CONFIGURED:%d\n",
      controller.state() == ligature::State::CommissioningOnly
          ? "COMMISSIONING_ONLY"
          : "IDLE",
      ligature::kCommissionedConfig.commissioned ? 1 : 0,
      driverInitialized ? 1 : 0, currentSenseInitialized ? 1 : 0,
      kEndstopPin >= 0 ? 1 : 0);
}

void loop() {
  const uint32_t nowUs = micros();
  if (previousLoopUs != 0U) {
    controlDeadlineMissed =
        static_cast<uint32_t>(nowUs - previousLoopUs) >
        ligature::kCommissionedConfig.maximumControlPeriodUs;
  }
  previousLoopUs = nowUs;

  const DriveRequest before = controller.driveRequest();
  applyDriveRequest(before);
  if (before.mode == DriveMode::Alignment && alignment.active()) {
    const CooperativeAlignment::Progress progress = alignment.service(millis());
    if (progress == CooperativeAlignment::Progress::Passed ||
        progress == CooperativeAlignment::Progress::Failed) {
      controller.alignmentComplete(alignment.result(), observe());
    }
  } else if (motorActive) {
    motor.loopFOC();
    motor.move();
    applyPositionSettleDeadband(before);
  }
  holdUnusedChannelLow();
  controller.tick(observe());
  applyDriveRequest(controller.driveRequest());
  serviceBoundedSerial();
  if (!controller.exclusiveOperationActive() &&
      motor.monitor_variables != 0U && motor.monitor_downsample != 0U) {
    motor.monitor();
  }
}
