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

constexpr uint8_t kSerialBytesPerLoop = 8U;
constexpr uint16_t kAdcClipMargin = 8U;

const ligature::CommissionedConfig& config = ligature::kCommissionedConfig;

BLDCDriver3PWM driver(config.hardware.motorPwmA, config.hardware.motorPwmB,
                      config.hardware.motorPwmC);
BLDCMotor motor(config.electrical.polePairs);
FixedHallSensor hall(config.hardware.hallA, config.hardware.hallB,
                     config.hardware.hallC, config.electrical.polePairs);
InlineCurrentSense currentSense(
    config.electrical.shuntOhms, config.electrical.amplifierGain,
    config.hardware.currentA, config.hardware.currentB);
Commander commander(Serial);
CooperativeAlignment alignment(motor, hall, currentSense,
                               config.electrical.alignmentVoltageV,
                               config.maximumCurrentA);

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
  const uint16_t rawA = analogRead(config.hardware.currentA);
  const uint16_t rawB = analogRead(config.hardware.currentB);
  constexpr uint16_t kAdcMaximum = 4095U;
  return rawA <= kAdcClipMargin || rawA >= kAdcMaximum - kAdcClipMargin ||
         rawB <= kAdcClipMargin || rawB >= kAdcMaximum - kAdcClipMargin;
}

void holdUnusedChannelLow() {
  digitalWrite(config.hardware.unusedPwmA, LOW);
  digitalWrite(config.hardware.unusedPwmB, LOW);
  digitalWrite(config.hardware.unusedPwmC, LOW);
}

bool endstopActive() {
  if (config.hardware.endstopPin < 0) return false;
  const bool low = digitalRead(config.hardware.endstopPin) == LOW;
  return config.hardware.endstopActiveLow ? low : !low;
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
      endstopActive(),
      hall.sequenceValid() && hall.electricSector() >= 0,
      alignment.active()
          ? alignment.currentFinite()
          : isfinite(motor.current.q) && isfinite(motor.current.d),
      currentAdcClipped(),
      controlDeadlineMissed,
      motor.current_sp,
      hall.transitionCount(),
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
      if (alignment.active()) return;
      if (!driverInitialized || !currentSenseInitialized ||
          !motorInitialized) {
        const char* detail = !driverInitialized
                                 ? "DRIVER_INIT"
                                 : !currentSenseInitialized
                                       ? "CURRENT_SENSE_INIT"
                                       : "MOTOR_INIT";
        const AlignmentResult failed = {false, 0.0F, "UNKNOWN", -1, -1, -1,
                                        0.0F, 0.0F, 0.0F, "START", detail,
                                        0.0F};
        controller.alignmentComplete(failed, observe());
      } else if (!alignment.start(millis())) {
        controller.alignmentComplete(alignment.result(), observe());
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
  motor.phase_resistance = config.tuning.phaseResistanceOhms;
  motor.phase_inductance = config.tuning.phaseInductanceH;
  motor.axis_inductance = {config.tuning.dAxisInductanceH,
                           config.tuning.qAxisInductanceH};
  motor.PID_current_q.P = config.tuning.currentQProportional;
  motor.PID_current_q.I = config.tuning.currentQIntegral;
  motor.PID_current_d.P = config.tuning.currentDProportional;
  motor.PID_current_d.I = config.tuning.currentDIntegral;
  motor.PID_current_q.output_ramp = config.tuning.currentOutputRamp;
  motor.PID_current_d.output_ramp = config.tuning.currentOutputRamp;
  motor.LPF_current_q.Tf = config.tuning.currentFilterSeconds;
  motor.LPF_current_d.Tf = config.tuning.currentFilterSeconds;
  motor.PID_velocity.P = config.tuning.velocityProportional;
  motor.PID_velocity.I = config.tuning.velocityIntegral;
  motor.PID_velocity.D = config.tuning.velocityDerivative;
  motor.PID_velocity.output_ramp = config.tuning.velocityOutputRamp;
  motor.LPF_velocity.Tf = config.tuning.velocityFilterSeconds;
  motor.P_angle.P = config.tuning.angleProportional;
  motor.P_angle.output_ramp = config.tuning.angleOutputRamp;
  motor.updateTorqueControlType(TorqueControlType::foc_current);
  motor.updateMotionControlType(MotionControlType::angle);
  motor.updateVoltageLimit(config.voltageLimitV);
  motor.updateCurrentLimit(config.currentLimitA);
  motor.updateVelocityLimit(config.millimetresPerRadian > 0.0F
                                ? config.maximumSpeedMmS /
                                      config.millimetresPerRadian
                                : 0.0F);
  motor.feed_forward_current = {0.0F, 0.0F};
  motor.feed_forward_voltage = {0.0F, 0.0F};
  motor.sensor_direction = config.electrical.sensorDirection > 0
                               ? Direction::CW
                               : Direction::CCW;
  motor.zero_electric_angle = config.electrical.electricalZero;
  currentSense.gain_a = config.electrical.currentGainA;
  currentSense.gain_b = config.electrical.currentGainB;
  currentSense.gain_c = config.electrical.currentGainC;
  currentSense.skip_align = true;
}

}  // namespace

void setup() {
  digitalWrite(config.hardware.unusedPwmA, LOW);
  digitalWrite(config.hardware.unusedPwmB, LOW);
  digitalWrite(config.hardware.unusedPwmC, LOW);
  digitalWrite(config.hardware.motorPwmA, LOW);
  digitalWrite(config.hardware.motorPwmB, LOW);
  digitalWrite(config.hardware.motorPwmC, LOW);
  pinMode(config.hardware.unusedPwmA, OUTPUT);
  pinMode(config.hardware.unusedPwmB, OUTPUT);
  pinMode(config.hardware.unusedPwmC, OUTPUT);
  pinMode(config.hardware.motorPwmA, OUTPUT);
  pinMode(config.hardware.motorPwmB, OUTPUT);
  pinMode(config.hardware.motorPwmC, OUTPUT);
  if (config.hardware.endstopPin >= 0) {
    pinMode(config.hardware.endstopPin,
            config.hardware.endstopActiveLow ? INPUT_PULLUP : INPUT);
  }

  hall.pullup = Pullup::USE_EXTERN;
  hall.init();
  hall.enableInterrupts(hallA, hallB, hallC);

  Serial.begin(kSerialBaud);
  delay(100);

  driver.voltage_power_supply = config.electrical.supplyVoltageV;
  driver.voltage_limit = config.maximumVoltageV;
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
      config.hardware.endstopPin >= 0 ? 1 : 0);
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
