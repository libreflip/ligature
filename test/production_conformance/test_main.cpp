#include <stdio.h>
#include <string.h>

#include <math.h>

#include <string>
#include <vector>

#include "production/controller.h"
#include "production/studio_policy.h"

namespace {

class RecordingSink : public ligature::LineSink {
 public:
  void writeLine(const char* line) override { lines.emplace_back(line); }

  bool lastContains(const char* text) const {
    return !lines.empty() && lines.back().find(text) != std::string::npos;
  }

  size_t countContains(const char* text) const {
    size_t count = 0U;
    for (const std::string& line : lines) {
      if (line.find(text) != std::string::npos) ++count;
    }
    return count;
  }

  std::vector<std::string> lines;
};

ligature::CommissionedConfig validConfig() {
  return {
      true,
      {32, 33, 25, 26, 27, 14, 23, 5, 13, 35, 34, -1, 4, true},
      {4, 24.0F, 0.01F, 50.0F, 1.5F, 5.2F, -1, 2.0F, 2.0F, 0.0F},
      {0.5F, 0.0002F, 0.0002F, 0.0002F, 0.1F, 100.0F, 0.1F,
       100.0F, 10000.0F, 0.001F, 0.1F, 0.1F, 0.0F, 30.0F, 0.02F,
       10.0F, 100.0F},
      1, 1.0F, -100.0F, -2.0F, -2.5F, 0.2F, 20.0F, 5.0F, 5.0F, 10.0F, 3.0F,
      1.5F, 2.9F, 3.0F, 24.0F, 50.0F, 60.0F, 2000U, 0.1F, 0.05F, 0.2F,
      0.1F, 0.1F, 0.05F, 1.5F, 50.0F,
  };
}

ligature::Observation observation(uint32_t now, float angle = 0.0F,
                                  float velocity = 0.0F,
                                  float current = 0.0F,
                                  bool endstop = false,
                                  float requestedCurrent = 0.0F) {
  return {now, angle, velocity, current, 0.0F, 1, endstop, true, true, false,
          false, requestedCurrent, 0U,
          {ligature::HallFailureKind::None, -1, -1}};
}

void send(ligature::Controller& controller, const char* line,
          const ligature::Observation& value) {
  controller.acceptLine(line, strlen(line), value);
}

bool expect(bool condition, const char* message) {
  if (!condition) fprintf(stderr, "FAIL: %s\n", message);
  return condition;
}

bool makeReady(ligature::Controller& controller, const uint32_t startMs) {
  send(controller, "M3", observation(startMs));
  send(controller, "G28", observation(startMs + 1U));
  controller.tick(observation(startMs + 2U, 1.0F, 0.0F, 0.0F, true));
  controller.tick(observation(startMs + 3U, 1.0F, 0.0F, 0.0F, true));
  controller.tick(observation(startMs + 4U, 1.5F));
  controller.tick(observation(startMs + 5U, -1.0F));
  return controller.state() == ligature::State::Ready;
}

bool expectTravelFault(const ligature::CommissionedConfig& config,
                       ligature::Observation fault,
                       const char* reason,
                       const ligature::State expectedState,
                       const char* diagnostic = nullptr) {
  RecordingSink output;
  ligature::Controller controller(config, output);
  controller.reset(observation(0), true);
  if (!makeReady(controller, 10U)) return false;
  send(controller, "G1 Z-10", observation(20, -0.5F));
  controller.tick(fault);
  const std::string expected = std::string("fault ") + reason +
                               " CANCELLED:G1";
  const bool faulted = expect(controller.state() == expectedState, reason) &&
                       expect(output.lastContains(expected.c_str()), reason);
  return diagnostic == nullptr
             ? faulted
             : faulted && expect(output.lastContains(diagnostic), diagnostic);
}

}  // namespace

int main() {
  RecordingSink output;
  ligature::CommissionedConfig config = validConfig();
  ligature::Controller controller(config, output);
  controller.reset(observation(0), true);

  send(controller, "M30", observation(1));
  if (!expect(output.lastContains("UNKNOWN_COMMAND"),
              "M3 prefix cannot arm") ||
      !expect(controller.state() == ligature::State::IdleUntrusted,
              "malformed arm leaves state unchanged")) return 1;

  send(controller, "m3", observation(2));
  send(controller, "M3 X1", observation(3));
  if (!expect(output.lines[output.lines.size() - 2].find("SYNTAX") !=
                  std::string::npos,
              "lowercase rejected") ||
      !expect(output.lastContains("INVALID_PARAM"),
              "arm parameters rejected")) return 1;

  send(controller, "M3", observation(4));
  send(controller, "G1 Z-10", observation(5));
  if (!expect(controller.state() == ligature::State::ArmedUntrusted,
              "arm starts untrusted") ||
      !expect(output.lastContains("POSITION_UNTRUSTED"),
              "absolute move needs trust")) return 1;

  send(controller, "M52", observation(6));
  send(controller, "G1 D-5 F300", observation(7));
  if (!expect(controller.state() == ligature::State::MovingUntrusted,
              "override consumed by relative move") ||
      !expect(output.lastContains("ok G1"), "exclusive move acknowledged"))
    return 1;
  controller.tick(observation(20, -5.0F));
  controller.tick(observation(80, -5.0F));
  if (!expect(controller.state() == ligature::State::ArmedUntrusted,
              "untrusted move returns armed-untrusted") ||
      !expect(output.lastContains("done G1"), "move has one terminal"))
    return 1;

  RecordingSink reversedAxisOutput;
  ligature::CommissionedConfig reversedAxisConfig = validConfig();
  reversedAxisConfig.liftAxisDirection = -1;
  ligature::Controller reversedAxisController(reversedAxisConfig,
                                               reversedAxisOutput);
  reversedAxisController.reset(observation(0), true);
  send(reversedAxisController, "M3", observation(1));
  send(reversedAxisController, "M52", observation(2));
  send(reversedAxisController, "G1 D1 F1200", observation(3));
  if (!expect(reversedAxisController.driveRequest().target == -1.0F,
              "positive lift travel reverses the motor target") ||
      !expect(reversedAxisController.driveRequest().speedLimitRadS == 20.0F,
              "axis direction does not make the speed limit negative"))
    return 1;
  reversedAxisController.tick(observation(20, -1.0F));
  reversedAxisController.tick(observation(80, -1.0F));
  if (!expect(reversedAxisController.state() ==
                  ligature::State::ArmedUntrusted,
              "reversed positive lift travel completes") ||
      !expect(reversedAxisOutput.lastContains("done G1 Z:1.000"),
              "reversed motor travel reports positive lift displacement"))
    return 1;

  ligature::Controller reversedHomingController(reversedAxisConfig,
                                                 reversedAxisOutput);
  reversedHomingController.reset(observation(0), true);
  send(reversedHomingController, "M3", observation(1));
  send(reversedHomingController, "G28", observation(2));
  if (!expect(reversedHomingController.driveRequest().target == -10.0F,
              "upward homing reverses the motor velocity") ||
      !expect(reversedHomingController.driveRequest().speedLimitRadS == 10.0F,
              "reversed homing keeps a positive speed limit"))
    return 1;
  reversedHomingController.tick(
      observation(3, -1.0F, 0.0F, 0.0F, true));
  if (!expect(reversedHomingController.driveRequest().mode ==
                  ligature::DriveMode::PwmOff,
              "endstop contact requests an applied PWM-off cycle"))
    return 1;
  reversedHomingController.tick(
      observation(4, -1.0F, 0.0F, 0.0F, true));
  if (!expect(reversedHomingController.driveRequest().mode ==
                  ligature::DriveMode::Velocity,
              "homing release starts after the PWM-off cycle") ||
      !expect(reversedHomingController.driveRequest().target == 3.0F,
              "homing release reverses away from the endstop"))
    return 1;

  RecordingSink activeEndstopOutput;
  ligature::Controller activeEndstopController(reversedAxisConfig,
                                                activeEndstopOutput);
  activeEndstopController.reset(observation(0, 0.0F, 0.0F, 0.0F, true),
                                true);
  send(activeEndstopController, "M3",
       observation(1, 0.0F, 0.0F, 0.0F, true));
  activeEndstopController.tick(
      observation(2, 0.0F, 0.0F, 0.0F, true));
  if (!expect(activeEndstopController.state() ==
                  ligature::State::ArmedUntrusted,
              "active endstop can remain armed for homing recovery") ||
      !expect(activeEndstopController.driveRequest().mode ==
                  ligature::DriveMode::PwmOff,
              "arming on the endstop keeps PWM off"))
    return 1;
  send(activeEndstopController, "G28",
       observation(3, 0.0F, 0.0F, 0.0F, true));
  if (!expect(activeEndstopController.state() == ligature::State::Homing,
              "G28 can recover from an already-active endstop") ||
      !expect(activeEndstopController.driveRequest().mode ==
                  ligature::DriveMode::PwmOff,
              "active-endstop recovery starts with PWM off"))
    return 1;

  RecordingSink backoffConfigOutput;
  ligature::CommissionedConfig backoffConfig = validConfig();
  backoffConfig.topLimitMm = -5.0F;
  backoffConfig.homingPullOffPositionMm = -10.0F;
  backoffConfig.pullOffSpeedMmS = 10.0F;
  ligature::Controller backoffConfigController(backoffConfig,
                                                backoffConfigOutput);
  backoffConfigController.reset(
      observation(0, 0.0F, 0.0F, 0.0F, true), true);
  if (!expect(backoffConfigController.state() ==
                  ligature::State::IdleUntrusted,
              "negative five millimetre top limit is valid"))
    return 1;
  send(backoffConfigController, "M3",
       observation(1, 0.0F, 0.0F, 0.0F, true));
  send(backoffConfigController, "G28",
       observation(2, 0.0F, 0.0F, 0.0F, true));
  backoffConfigController.tick(
      observation(3, 0.0F, 0.0F, 0.0F, true));
  backoffConfigController.tick(observation(4, 1.0F));
  if (!expect(backoffConfigController.driveRequest().mode ==
                  ligature::DriveMode::Position,
              "released endstop starts the final pull-off") ||
      !expect(backoffConfigController.driveRequest().target == -9.0F,
              "final pull-off has its own target below the top limit") ||
      !expect(backoffConfigController.driveRequest().speedLimitRadS == 10.0F,
              "final pull-off uses the configured ten millimetres per second"))
    return 1;
  backoffConfigController.tick(observation(5, -9.0F));
  backoffConfigController.tick(observation(6, -8.791667F));
  if (!expect(backoffConfigController.state() == ligature::State::Ready,
              "one Hall sector of hold drift stays below the top limit") ||
      !expect(backoffConfigOutput.lastContains("done G28 Z:-10.000"),
              "homing reports the separate pull-off position"))
    return 1;

  send(controller, "G28", observation(100, -5.0F));
  controller.tick(observation(110, -4.0F, 0.0F, 0.0F, true));
  controller.tick(observation(111, -4.0F, 0.0F, 0.0F, true));
  controller.tick(observation(120, -3.5F, 0.0F, 0.0F, false));
  controller.tick(observation(130, -6.0F));
  controller.tick(observation(200, -6.0F));
  if (!expect(controller.state() == ligature::State::Ready,
              "homing release defines zero and pulls off") ||
      !expect(output.lastContains("done G28 Z:-2.500"),
              "homing reports its pull-off position")) return 1;

  send(controller, "G0 Z0", observation(210, -5.5F));
  if (!expect(output.lastContains("SOFT_LIMIT"),
              "target above top limit rejected")) return 1;

  send(controller, "G1 Z-20 F300", observation(220, -5.5F));
  send(controller, "M53", observation(230, -8.0F));
  if (!expect(controller.state() == ligature::State::Ready,
              "routine stop preserves trust and arming") ||
      !expect(output.lastContains("CANCELLED:G1"),
              "routine stop retires active command")) return 1;

  const size_t terminalsBeforeTravel = output.countContains("done G1") +
                                       output.countContains("error G1");
  send(controller, "G1 Z-10 F300", observation(231, -8.0F));
  controller.tick(observation(240, -13.5F, 0.0F, 0.1F));
  ligature::Observation settlingTravel =
      observation(250, -13.5F, 0.0F, 0.1F);
  settlingTravel.hallState = 2;
  settlingTravel.hallTransitions = 1U;
  controller.tick(settlingTravel);
  settlingTravel.nowMs = 310;
  controller.tick(settlingTravel);
  const size_t terminalsAfterTravel = output.countContains("done G1") +
                                      output.countContains("error G1");
  if (!expect(terminalsAfterTravel == terminalsBeforeTravel + 1U,
              "successful travel emits exactly one terminal response"))
    return 1;

  send(controller, "M112", observation(510, -10.0F));
  if (!expect(controller.state() == ligature::State::FaultTrusted,
              "emergency stop latches trusted fault") ||
      !expect(output.lastContains("CANCELLED:NONE"),
              "emergency stop has one terminal")) return 1;
  send(controller, "G1 Z-10", observation(520, -10.0F));
  if (!expect(output.lastContains("FAULTED"), "fault gate enforced")) return 1;
  send(controller, "M999", observation(530, -10.0F));
  send(controller, "M3", observation(540, -10.0F));

  send(controller, "M155 S0.2", observation(550, -10.0F));
  controller.tick(observation(750, -10.0F));
  if (!expect(output.lastContains("status STATE:READY TRUST:1"),
              "heartbeat derives stable state and trust")) return 1;

  send(controller, "G30 P40", observation(760, -10.0F));
  controller.tick(observation(900, -11.0F, -5.0F, 0.1F, false, 0.6F));
  controller.tick(observation(1050, -11.0F, 0.0F, 0.6F, false, 0.6F));
  if (!expect(controller.driveRequest().mode == ligature::DriveMode::Velocity,
              "one saturated sample cannot declare touchdown")) return 1;
  controller.tick(observation(1060, -11.0F, 0.0F, 0.1F, false, 0.6F));
  controller.tick(observation(1070, -11.0F, 0.0F, 0.6F, false, 0.6F));
  controller.tick(observation(1180, -11.0F, 0.0F, 0.6F, false, 0.6F));
  controller.tick(observation(1240, -11.0F, 0.0F, 0.6F, false, 0.6F));
  if (!expect(controller.state() == ligature::State::Holding,
              "touchdown requires progress then sustained saturation") ||
      !expect(output.lastContains("done G30") ||
                  output.lines[output.lines.size() - 2].find("done G30") !=
                      std::string::npos,
              "touchdown reports terminal before heartbeat")) return 1;
  send(controller, "?", observation(1245, -11.0F, 0.0F, 0.6F));
  if (!output.lastContains("PRESS:40.0")) {
    fprintf(stderr, "FAIL: status reports the commanded press level: %s\n",
            output.lines.back().c_str());
    return 1;
  }
  send(controller, "M3", observation(1246, -11.0F, 0.0F, 0.6F));
  if (!expect(output.lastContains("done M3 STATE:HOLDING TRUST:1"),
              "idempotent arm reports the actual holding state")) return 1;
  send(controller, "M24", observation(1250, -11.0F));
  if (!expect(controller.state() == ligature::State::Ready,
              "M24 atomically returns to angle hold")) return 1;

  send(controller, "G30 P40", observation(1260, -11.0F));
  controller.tick(observation(1400, -12.0F, -5.0F, 0.1F, false, 0.6F));
  controller.tick(observation(1510, -12.0F, 0.0F, 0.6F, false, 0.6F));
  controller.tick(observation(1620, -12.0F, 0.0F, 0.6F, false, 0.6F));
  controller.tick(observation(1680, -12.0F, 0.0F, 0.6F, false, 0.6F));
  controller.tick(observation(1690, -12.3F, 0.0F, 0.6F));
  if (!expect(controller.state() == ligature::State::FaultTrusted,
              "hold movement becomes an unsolicited trusted fault") ||
      !expect(output.lastContains("fault HOLD_MOVED CANCELLED:NONE"),
              "completed touchdown does not emit a second G30 terminal"))
    return 1;
  send(controller, "M999", observation(1700, -12.3F));
  send(controller, "M3", observation(1710, -12.3F));

  send(controller, "M120 N3 D1", observation(1720, -12.3F));
  send(controller, "G1 Z-15", observation(1730, -12.3F));
  controller.tick(observation(1740, -13.0F, -1.0F, 0.4F));
  send(controller, "M53", observation(1750, -13.0F));
  send(controller, "M5", observation(1760, -13.0F));
  send(controller, "M121", observation(1770, -13.0F));
  if (!expect(output.lastContains("done M121 COUNT:1"),
              "capture buffers during motion and transfers only PWM-off"))
    return 1;
  if (!expect(output.countContains("UQ:") == 1U &&
                  output.countContains("HALL:") == 1U,
              "capture includes q-axis voltage and raw Hall state"))
    return 1;
  send(controller, "M122", observation(1780, -13.0F));

  RecordingSink reconnectOutput;
  ligature::Controller reconnectController(config, reconnectOutput);
  reconnectController.reset(observation(0), true);
  if (!expect(makeReady(reconnectController, 10U),
              "reconnect test reaches ready")) return 1;
  send(reconnectController, "G1 Z-10", observation(20, -0.5F));
  const ligature::DriveRequest movingRequest =
      reconnectController.driveRequest();
  send(reconnectController, "?", observation(21, -1.0F));
  if (!expect(reconnectController.state() == ligature::State::Moving,
              "status traffic does not interrupt an exclusive move") ||
      !expect(reconnectController.driveRequest().target == movingRequest.target,
              "serial activity cannot replace the active target") ||
      !expect(reconnectOutput.lastContains("state STATE:MOVING"),
              "status remains available during motion"))
    return 1;
  reconnectController.reset(observation(22, -1.0F), true);
  if (!expect(reconnectController.state() == ligature::State::IdleUntrusted,
              "reset cancels motion and invalidates position trust") ||
      !expect(reconnectController.driveRequest().mode ==
                  ligature::DriveMode::PwmOff,
              "reset commands PWM off"))
    return 1;

  RecordingSink moveDeadlineOutput;
  ligature::Controller moveDeadlineController(config, moveDeadlineOutput);
  moveDeadlineController.reset(observation(0), true);
  if (!expect(makeReady(moveDeadlineController, 10U),
              "move-deadline test reaches ready")) return 1;
  send(moveDeadlineController, "G1 Z-10", observation(20, -0.5F));
  moveDeadlineController.tick(observation(2000, -1.0F));
  if (!expect(moveDeadlineController.state() == ligature::State::IdleTrusted,
              "travel deadline failure disarms and preserves trust") ||
      !expect(moveDeadlineOutput.lastContains(
                  "error G1 REASON:MOVE_FAILED DETAIL:TIMEOUT "
                  "TARGET_Z:-10.000 ACTUAL_Z:-2.500 ERROR_MM:-7.500 "
                  "IQ:0.000 REQUESTED_IQ:0.000 HALL:1 TRANSITIONS:0"),
              "travel deadline reports the target and observed motion"))
    return 1;

  RecordingSink moveLimitOutput;
  ligature::Controller moveLimitController(config, moveLimitOutput);
  moveLimitController.reset(observation(0), true);
  if (!expect(makeReady(moveLimitController, 10U),
              "move-limit test reaches ready"))
    return 1;
  send(moveLimitController, "G1 Z-10", observation(20, -0.5F));
  moveLimitController.tick(observation(21, -99.5F));
  if (!expect(moveLimitOutput.lastContains(
                  "error G1 REASON:MOVE_FAILED DETAIL:SOFT_LIMIT "
                  "TARGET_Z:-10.000 ACTUAL_Z:-101.000 ERROR_MM:91.000 "
                  "IQ:0.000 REQUESTED_IQ:0.000 HALL:1 TRANSITIONS:0"),
              "travel limit failure reports the target and observed motion"))
    return 1;

  RecordingSink homingDeadlineOutput;
  ligature::Controller homingDeadlineController(config, homingDeadlineOutput);
  homingDeadlineController.reset(observation(0), true);
  send(homingDeadlineController, "M3", observation(1));
  send(homingDeadlineController, "G28", observation(2));
  homingDeadlineController.tick(observation(11000, 0.0F));
  if (!expect(homingDeadlineController.state() ==
                  ligature::State::IdleUntrusted,
              "homing seek uses its distance-derived deadline") ||
      !expect(homingDeadlineOutput.lastContains(
                  "error G28 REASON:HOMING_FAILED"),
              "homing seek deadline emits a terminal failure"))
    return 1;

  RecordingSink releaseDeadlineOutput;
  ligature::Controller releaseDeadlineController(config,
                                                  releaseDeadlineOutput);
  releaseDeadlineController.reset(observation(0), true);
  send(releaseDeadlineController, "M3", observation(1));
  send(releaseDeadlineController, "G28",
       observation(2, 0.0F, 0.0F, 0.0F, true));
  releaseDeadlineController.tick(
      observation(3, 0.0F, 0.0F, 0.0F, true));
  releaseDeadlineController.tick(
      observation(1800, 0.0F, 0.0F, 0.0F, true));
  if (!expect(releaseDeadlineController.state() ==
                  ligature::State::IdleUntrusted,
              "homing release uses its distance-derived deadline"))
    return 1;

  RecordingSink obstructionOutput;
  ligature::Controller obstructionController(config, obstructionOutput);
  obstructionController.reset(observation(0), true);
  if (!expect(makeReady(obstructionController, 10U),
              "obstruction test reaches ready"))
    return 1;
  send(obstructionController, "G1 Z-10", observation(20, -0.5F));
  obstructionController.tick(
      observation(150, -0.5F, 0.0F, 0.2F, false, 1.5F));
  if (!expect(obstructionController.state() == ligature::State::Moving,
              "one current-limit observation does not fail travel"))
    return 1;
  obstructionController.tick(
      observation(360, -0.5F, 0.0F, 0.2F, false, 1.5F));
  if (!expect(obstructionController.state() == ligature::State::IdleTrusted,
              "sustained limiting without Hall progress fails travel") ||
      !expect(obstructionOutput.lastContains("error G1 REASON:MOVE_FAILED"),
              "obstruction emits the travel terminal failure") ||
      !expect(obstructionOutput.lastContains(
                  "DETAIL:CURRENT_LIMIT_NO_PROGRESS TARGET_Z:-10.000 "
                  "ACTUAL_Z:-2.000 ERROR_MM:-8.000 IQ:0.200 "
                  "REQUESTED_IQ:1.500 HALL:1 TRANSITIONS:0"),
              "obstruction reports the target and observed motion"))
    return 1;

  RecordingSink touchdownLimitOutput;
  ligature::Controller touchdownLimitController(config, touchdownLimitOutput);
  touchdownLimitController.reset(observation(0), true);
  if (!expect(makeReady(touchdownLimitController, 10U),
              "touchdown-limit test reaches ready")) return 1;
  send(touchdownLimitController, "G30 P40", observation(20, -0.5F));
  touchdownLimitController.tick(observation(21, -98.5F, -5.0F, 0.1F));
  if (!expect(touchdownLimitController.state() ==
                  ligature::State::IdleTrusted,
              "no-contact touchdown disarms at the bottom limit") ||
      !expect(touchdownLimitOutput.lastContains(
                  "error G30 REASON:TOUCHDOWN_FAILED"),
              "no-contact touchdown has a terminal failure"))
    return 1;

  RecordingSink touchdownSettleOutput;
  ligature::Controller touchdownSettleController(config,
                                                 touchdownSettleOutput);
  touchdownSettleController.reset(observation(0), true);
  if (!expect(makeReady(touchdownSettleController, 10U),
              "touchdown settle test reaches ready"))
    return 1;
  send(touchdownSettleController, "G30 P40", observation(20, -0.5F));
  touchdownSettleController.tick(
      observation(150, -1.5F, -5.0F, 0.1F, false, 0.6F));
  touchdownSettleController.tick(
      observation(260, -1.5F, 0.0F, 0.6F, false, 0.6F));
  touchdownSettleController.tick(
      observation(370, -1.5F, 0.0F, 0.6F, false, 0.6F));
  ligature::Observation touchdownTransition =
      observation(400, -1.5F, 0.0F, 0.6F, false, 0.6F);
  touchdownTransition.hallTransitions = 1U;
  touchdownSettleController.tick(touchdownTransition);
  touchdownTransition.nowMs = 430;
  touchdownSettleController.tick(touchdownTransition);
  if (!expect(touchdownSettleController.state() ==
                  ligature::State::TouchingDown,
              "Hall transition restarts touchdown settling"))
    return 1;
  touchdownTransition.nowMs = 460;
  touchdownSettleController.tick(touchdownTransition);
  if (!expect(touchdownSettleController.state() == ligature::State::Holding,
              "touchdown succeeds after a Hall-quiet settle window"))
    return 1;

  RecordingSink captureBoundsOutput;
  ligature::Controller captureBoundsController(config, captureBoundsOutput);
  captureBoundsController.reset(observation(0), true);
  send(captureBoundsController, "M120 N65", observation(1));
  if (!expect(captureBoundsOutput.lastContains("REASON:OUT_OF_RANGE"),
              "capture sample count is bounded")) return 1;
  send(captureBoundsController, "M120 N1 D1001", observation(2));
  if (!expect(captureBoundsOutput.lastContains("REASON:OUT_OF_RANGE"),
              "capture decimation is bounded")) return 1;
  send(captureBoundsController, "M120 N1", observation(3));
  send(captureBoundsController, "M120 N1", observation(4));
  if (!expect(captureBoundsOutput.lastContains("REASON:BUSY"),
              "an armed capture cannot be replaced")) return 1;
  send(captureBoundsController, "M122", observation(5));

  RecordingSink grammarOutput;
  ligature::Controller grammarController(config, grammarOutput);
  grammarController.reset(observation(0), true);
  grammarController.acceptLine("", 0U, observation(1));
  if (!expect(grammarOutput.lastContains("REASON:SYNTAX"),
              "empty lines are rejected")) return 1;
  const char nonAscii[] = {'M', '3', static_cast<char>(0x80)};
  grammarController.acceptLine(nonAscii, sizeof(nonAscii), observation(2));
  if (!expect(grammarOutput.lastContains("REASON:NON_ASCII"),
              "non-ASCII lines are rejected")) return 1;
  char overlong[ligature::kMaximumProductionLine + 1U];
  memset(overlong, 'A', sizeof(overlong));
  grammarController.acceptLine(overlong, sizeof(overlong), observation(3));
  if (!expect(grammarOutput.lastContains("REASON:LINE_TOO_LONG"),
              "overlong lines are rejected once")) return 1;
  send(grammarController, "M3\r", observation(4));
  if (!expect(grammarController.state() == ligature::State::ArmedUntrusted,
              "one trailing carriage return is ignored")) return 1;
  send(grammarController, "G1 Z-10e2", observation(5));
  if (!expect(grammarOutput.lastContains("REASON:INVALID_PARAM"),
              "exponent notation is rejected")) return 1;
  send(grammarController, "G1 Z-10 Z-20", observation(6));
  if (!expect(grammarOutput.lastContains("REASON:DUPLICATE_PARAM"),
              "duplicate parameters are rejected")) return 1;
  send(grammarController, "G1", observation(7));
  if (!expect(grammarOutput.lastContains("REASON:MISSING_PARAM"),
              "missing travel targets are rejected")) return 1;
  ligature::Observation unavailableCurrent = observation(8);
  unavailableCurrent.qCurrentA = NAN;
  unavailableCurrent.currentFinite = false;
  send(grammarController, "?", unavailableCurrent);
  if (!expect(grammarOutput.lastContains("IQ:?"),
              "status marks unavailable current instead of printing zero"))
    return 1;

  RecordingSink currentFaultOutput;
  ligature::Controller currentFaultController(config, currentFaultOutput);
  currentFaultController.reset(observation(0), true);
  if (!expect(makeReady(currentFaultController, 10U),
              "fault test reaches ready")) return 1;
  send(currentFaultController, "G1 Z-10", observation(20, -0.5F));
  currentFaultController.tick(observation(21, -1.0F, -1.0F, 3.0F));
  if (!expect(currentFaultOutput.lastContains(
                  "fault CURRENT_LIMIT CANCELLED:G1"),
              "overcurrent has a distinct hard-fault reason") ||
      !expect(currentFaultOutput.lastContains("Z:-2.500"),
              "trusted hard faults report their measured position"))
    return 1;

  ligature::Observation invalidHall = observation(21, -1.0F);
  invalidHall.hallValid = false;
  invalidHall.hallState = 4;
  invalidHall.hallTransitions = 7U;
  invalidHall.hallFailure = {ligature::HallFailureKind::RawState, 5, 7};
  if (!expectTravelFault(config, invalidHall, "HALL_INVALID",
                         ligature::State::FaultUntrusted,
                         "DETAIL:RAW_STATE FROM:5 TO:7 HALL:4 TRANSITIONS:7"))
    return 1;
  ligature::Observation invalidHallSequence = observation(21, -1.0F);
  invalidHallSequence.hallValid = false;
  invalidHallSequence.hallState = 5;
  invalidHallSequence.hallTransitions = 19U;
  invalidHallSequence.hallFailure = {
      ligature::HallFailureKind::SkippedState, 5, 2};
  if (!expectTravelFault(config, invalidHallSequence, "HALL_INVALID",
                         ligature::State::FaultUntrusted,
                         "DETAIL:SKIPPED_STATE FROM:5 TO:2 HALL:5 "
                         "TRANSITIONS:19"))
    return 1;
  ligature::Observation clippedCurrent = observation(21, -1.0F);
  clippedCurrent.currentAdcClipped = true;
  if (!expectTravelFault(config, clippedCurrent, "CURRENT_ADC_CLIPPED",
                         ligature::State::FaultTrusted))
    return 1;
  ligature::Observation invalidCurrent = observation(21, -1.0F);
  invalidCurrent.currentFinite = false;
  if (!expectTravelFault(config, invalidCurrent, "CURRENT_FEEDBACK",
                         ligature::State::FaultTrusted))
    return 1;
  ligature::Observation unexpectedEndstop = observation(21, -1.0F);
  unexpectedEndstop.endstopActive = true;
  if (!expectTravelFault(config, unexpectedEndstop, "ENDSTOP_UNEXPECTED",
                         ligature::State::FaultUntrusted))
    return 1;
  ligature::Observation missedDeadline = observation(21, -1.0F);
  missedDeadline.controlDeadlineMissed = true;
  if (!expectTravelFault(config, missedDeadline, "CONTROL_DEADLINE",
                         ligature::State::FaultTrusted))
    return 1;

  const ligature::StudioDecision studioLimit = ligature::evaluateStudioLine(
      "MLC2.5", 6U, ligature::State::IdleUntrusted, config);
  if (!expect(studioLimit.action == ligature::StudioAction::Motor &&
                  studioLimit.write && studioLimit.runtimeModified,
              "Studio current-limit writes are bounded and marked volatile"))
    return 1;
  if (!expect(ligature::evaluateStudioLine(
                  "MLC3.0", 6U, ligature::State::IdleUntrusted, config)
                      .action == ligature::StudioAction::Reject,
              "Studio cannot exceed the immutable current ceiling") ||
      !expect(ligature::evaluateStudioLine(
                  "MLC2.0", 6U, ligature::State::Moving, config)
                      .action == ligature::StudioAction::Reject,
              "Studio writes are busy during exclusive motion") ||
      !expect(ligature::evaluateStudioLine(
                  "ME1", 3U, ligature::State::Ready, config)
                      .action == ligature::StudioAction::Reject,
              "Studio enable cannot bypass production arming") ||
      !expect(ligature::productionLookingLine("M30", 3U),
              "unknown production-looking commands never become Studio targets"))
    return 1;
  if (!expect(ligature::evaluateStudioLine(
                  "MQP0.2", 6U, ligature::State::IdleUntrusted, config)
                      .runtimeModified,
              "Studio tuning writes are bounded and volatile") ||
      !expect(ligature::evaluateStudioLine(
                  "MQI2001", 7U, ligature::State::IdleUntrusted, config)
                      .action == ligature::StudioAction::Reject,
              "Studio tuning writes cannot exceed immutable ceilings") ||
      !expect(ligature::evaluateStudioLine(
                  "M-10.0", 6U, ligature::State::Ready, config)
                      .action == ligature::StudioAction::Target,
              "signed Studio targets are accepted only in ready") ||
      !expect(ligature::evaluateStudioLine(
                  "M-10.0", 6U, ligature::State::IdleTrusted, config)
                      .action == ligature::StudioAction::Reject,
              "Studio targets cannot move while disarmed") ||
      !expect(ligature::evaluateStudioLine(
                  "MQP0.2", 6U, ligature::State::Holding, config)
                      .runtimeModified,
              "bounded Studio writes remain available while holding"))
    return 1;

  RecordingSink studioTargetOutput;
  ligature::Controller studioTargetController(config, studioTargetOutput);
  studioTargetController.reset(observation(0), true);
  if (!expect(makeReady(studioTargetController, 10U),
              "Studio target test reaches ready") ||
      !expect(studioTargetController.updateStudioTarget(-10.0F),
              "Studio target inside soft limits is accepted") ||
      !expect(studioTargetController.driveRequest().target == -10.0F,
              "accepted Studio target reaches the drive request") ||
      !expect(!studioTargetController.updateStudioTarget(10.0F),
              "Studio target outside soft limits is rejected"))
    return 1;
  studioTargetController.tick(observation(30, -100.0F));
  if (!expect(studioTargetController.state() == ligature::State::FaultTrusted,
              "Studio target motion faults on an actual soft-limit excursion") ||
      !expect(studioTargetOutput.lastContains("fault SOFT_LIMIT"),
              "Studio soft-limit monitoring emits an unsolicited fault"))
    return 1;

  RecordingSink runtimeLimitOutput;
  ligature::Controller runtimeLimitController(config, runtimeLimitOutput);
  runtimeLimitController.reset(observation(0), true);
  if (!expect(runtimeLimitController.updateRuntimeCurrentLimit(1.2F),
              "bounded Studio current limit reaches the controller"))
    return 1;
  send(runtimeLimitController, "M3", observation(1));
  if (!expect(runtimeLimitController.driveRequest().currentLimitA == 1.2F,
              "production arming uses the volatile current limit"))
    return 1;
  if (!expect(runtimeLimitController.updateRuntimeCurrentLimit(1.0F) &&
                  runtimeLimitController.driveRequest().currentLimitA == 1.0F,
              "active hold applies a bounded current-limit write atomically"))
    return 1;
  send(runtimeLimitController, "?", observation(2));
  if (!expect(runtimeLimitOutput.lastContains("RUNTIME_MODIFIED:1"),
              "status exposes volatile Studio changes")) return 1;
  runtimeLimitController.reset(observation(3), true);
  send(runtimeLimitController, "M3", observation(4));
  if (!expect(runtimeLimitController.driveRequest().currentLimitA == 1.5F,
              "reset restores the compiled current limit")) return 1;

  RecordingSink invalidOutput;
  ligature::CommissionedConfig invalid = validConfig();
  invalid.commissioned = false;
  ligature::Controller invalidController(invalid, invalidOutput);
  invalidController.reset(observation(0), true);
  send(invalidController, "M3", observation(1));
  if (!expect(invalidController.state() == ligature::State::CommissioningOnly,
              "missing commissioned marker fails closed") ||
      !expect(invalidOutput.lastContains("CONFIG_INVALID"),
              "invalid configuration cannot arm")) return 1;

  RecordingSink alignmentCurrentOutput;
  ligature::Controller alignmentCurrentController(invalid,
                                                   alignmentCurrentOutput);
  alignmentCurrentController.reset(observation(0), true);
  send(alignmentCurrentController, "M40", observation(1));
  alignmentCurrentController.tick(observation(2, 0.0F, 0.0F, 3.5F));
  ligature::Observation clippedAlignmentCurrent =
      observation(3, 0.0F, 0.0F, 0.0F);
  clippedAlignmentCurrent.currentAdcClipped = true;
  alignmentCurrentController.tick(clippedAlignmentCurrent);
  ligature::Observation invalidAlignmentCurrent = observation(4);
  invalidAlignmentCurrent.qCurrentA = NAN;
  invalidAlignmentCurrent.currentFinite = false;
  alignmentCurrentController.tick(invalidAlignmentCurrent);
  if (!expect(alignmentCurrentController.state() ==
                  ligature::State::AligningCommissioningOnly,
              "alignment ignores clipped and invalid live current feedback") ||
      !expect(alignmentCurrentOutput.countContains("fault CURRENT_") == 0U,
              "alignment current observations do not raise safety faults"))
    return 1;

  RecordingSink unsafeSpeedOutput;
  ligature::CommissionedConfig unsafeSpeed = validConfig();
  unsafeSpeed.fastSpeedMmS = unsafeSpeed.maximumSpeedMmS + 1.0F;
  ligature::Controller unsafeSpeedController(unsafeSpeed, unsafeSpeedOutput);
  unsafeSpeedController.reset(observation(0), true);
  send(unsafeSpeedController, "M3", observation(1));
  if (!expect(unsafeSpeedController.state() ==
                  ligature::State::CommissioningOnly,
              "configured operating speeds cannot exceed their ceiling"))
    return 1;

  RecordingSink invalidCalibrationOutput;
  ligature::CommissionedConfig invalidCalibration = validConfig();
  invalidCalibration.electrical.sensorDirection = 0;
  ligature::Controller invalidCalibrationController(invalidCalibration,
                                                     invalidCalibrationOutput);
  invalidCalibrationController.reset(observation(0), true);
  if (!expect(invalidCalibrationController.state() ==
                  ligature::State::CommissioningOnly,
              "incomplete electrical calibration fails closed"))
    return 1;

  RecordingSink invalidAxisDirectionOutput;
  ligature::CommissionedConfig invalidAxisDirection = validConfig();
  invalidAxisDirection.liftAxisDirection = 0;
  ligature::Controller invalidAxisDirectionController(
      invalidAxisDirection, invalidAxisDirectionOutput);
  invalidAxisDirectionController.reset(observation(0), true);
  if (!expect(invalidAxisDirectionController.state() ==
                  ligature::State::CommissioningOnly,
              "invalid lift-axis direction fails closed"))
    return 1;

  RecordingSink alignmentTimeoutOutput;
  ligature::Controller alignmentTimeoutController(invalid,
                                                   alignmentTimeoutOutput);
  alignmentTimeoutController.reset(observation(0), true);
  send(alignmentTimeoutController, "M40", observation(1));
  alignmentTimeoutController.tick(observation(60002));
  if (!expect(alignmentTimeoutController.state() ==
                  ligature::State::CommissioningOnly,
              "alignment timeout returns to commissioning-only") ||
      !expect(alignmentTimeoutOutput.lastContains(
                  "error M40 REASON:ALIGNMENT_FAILED"),
              "alignment has a bounded terminal failure") ||
      !expect(alignmentTimeoutOutput.lastContains(
                  "PHASE:CONTROLLER DETAIL:TIMEOUT "
                  "PEAK_PHASE_CURRENT_A:0.000"),
              "alignment failure reports actionable diagnostics"))
    return 1;

  RecordingSink alignmentResultOutput;
  ligature::Controller alignmentResultController(invalid,
                                                  alignmentResultOutput);
  alignmentResultController.reset(observation(0), true);
  send(alignmentResultController, "M40", observation(1));
  const ligature::AlignmentResult alignmentResult = {
      true, 5.235988F, "CCW", 35, 34, -1, 2.0F, -2.0F, 0.0F,
      "COMPLETE", "NONE", 1.25F};
  alignmentResultController.alignmentComplete(alignmentResult,
                                               observation(2));
  if (!expect(alignmentResultOutput.lastContains("CURRENT_PINS:35,34,-1") &&
                  alignmentResultOutput.lastContains(
                      "CURRENT_GAINS:2.000000,-2.000000,0.000000"),
              "alignment reports current-sense mapping and gain signs"))
    return 1;

  RecordingSink alignmentFailureOutput;
  ligature::Controller alignmentFailureController(invalid,
                                                   alignmentFailureOutput);
  alignmentFailureController.reset(observation(0), true);
  send(alignmentFailureController, "M40", observation(1));
  const ligature::AlignmentResult alignmentFailure = {
      false, 0.0F, "UNKNOWN", -1, -1, -1, 0.0F, 0.0F, 0.0F,
      "CURRENT_A_SAMPLE", "CURRENT_RATIO", 1.234F};
  alignmentFailureController.alignmentComplete(alignmentFailure,
                                                observation(2));
  if (!expect(alignmentFailureOutput.lastContains(
                  "PHASE:CURRENT_A_SAMPLE DETAIL:CURRENT_RATIO "
                  "PEAK_PHASE_CURRENT_A:1.234"),
              "alignment reports the hardware failure boundary"))
    return 1;

  RecordingSink calibrationSpeedOutput;
  ligature::CommissionedConfig calibrationSpeed = validConfig();
  calibrationSpeed.calibrationSpeedMmS = 20.0F;
  ligature::Controller calibrationSpeedController(calibrationSpeed,
                                                   calibrationSpeedOutput);
  calibrationSpeedController.reset(observation(0), true);
  if (!expect(makeReady(calibrationSpeedController, 10U),
              "calibration-speed test reaches ready"))
    return 1;
  send(calibrationSpeedController, "M41 R-1", observation(20, -1.0F));
  if (!expect(calibrationSpeedController.driveRequest().speedLimitRadS ==
                  20.0F,
              "M41 uses its dedicated twenty millimetres per second speed"))
    return 1;

  RecordingSink calibrationTimeoutOutput;
  ligature::Controller calibrationTimeoutController(config,
                                                     calibrationTimeoutOutput);
  calibrationTimeoutController.reset(observation(0), true);
  if (!expect(makeReady(calibrationTimeoutController, 10U),
              "calibration-timeout test reaches ready"))
    return 1;
  send(calibrationTimeoutController, "M41 R-1", observation(20, -0.5F));
  ligature::Observation calibrationTimeout =
      observation(1500, -3.5F, 0.0F, 0.3F, false, 0.4F);
  calibrationTimeout.hallState = 5;
  calibrationTimeout.hallTransitions = 17U;
  calibrationTimeoutController.tick(calibrationTimeout);
  if (!calibrationTimeoutOutput.lastContains(
          "error M41 REASON:CALIBRATION_FAILED DETAIL:TIMEOUT "
          "REQUESTED_RAD:-6.283 MOVED_RAD:-3.000 ERROR_RAD:-3.283 "
          "IQ:0.300 REQUESTED_IQ:0.400 HALL:5 TRANSITIONS:17")) {
    fprintf(stderr, "FAIL: M41 timeout diagnostic: %s\n",
            calibrationTimeoutOutput.lines.back().c_str());
    return 1;
  }

  RecordingSink calibrationStallOutput;
  ligature::Controller calibrationStallController(config,
                                                   calibrationStallOutput);
  calibrationStallController.reset(observation(0), true);
  if (!expect(makeReady(calibrationStallController, 10U),
              "calibration-stall test reaches ready"))
    return 1;
  send(calibrationStallController, "M41 R-1", observation(20, -0.5F));
  calibrationStallController.tick(
      observation(200, -0.5F, 0.0F, 0.9F, false, 1.4F));
  ligature::Observation calibrationStall =
      observation(450, -0.5F, 0.0F, 0.9F, false, 1.4F);
  calibrationStall.hallState = 2;
  calibrationStall.hallTransitions = 9U;
  calibrationStallController.tick(calibrationStall);
  if (!calibrationStallOutput.lastContains(
          "error M41 REASON:CALIBRATION_FAILED "
          "DETAIL:CURRENT_LIMIT_NO_PROGRESS REQUESTED_RAD:-6.283 "
          "MOVED_RAD:0.000 ERROR_RAD:-6.283 IQ:0.900 "
          "REQUESTED_IQ:1.400 HALL:2 TRANSITIONS:9")) {
    fprintf(stderr, "FAIL: M41 stall diagnostic: %s\n",
            calibrationStallOutput.lines.back().c_str());
    return 1;
  }

  RecordingSink calibrationResetOutput;
  ligature::Controller calibrationResetController(config,
                                                   calibrationResetOutput);
  calibrationResetController.reset(observation(0), true);
  if (!expect(makeReady(calibrationResetController, 10U),
              "calibration reset test reaches ready")) return 1;
  send(calibrationResetController, "M41 R-1", observation(20, -0.5F));
  calibrationResetController.tick(observation(1400, -6.783185F));
  calibrationResetController.tick(observation(1460, -6.783185F));
  calibrationResetController.reset(observation(1500, -6.783185F), true);
  send(calibrationResetController, "M41 Z-5", observation(1501, -6.783185F));
  if (!expect(calibrationResetOutput.lastContains(
                  "error M41 REASON:CALIBRATION_FAILED"),
              "reset discards a volatile distance-calibration candidate"))
    return 1;

  RecordingSink calibrationOutput;
  ligature::Controller calibrationController(config, calibrationOutput);
  calibrationController.reset(observation(0), true);
  if (!expect(makeReady(calibrationController, 10U),
              "distance-calibration test reaches ready")) return 1;
  send(calibrationController, "M41 R-1", observation(20, -0.5F));
  calibrationController.tick(observation(1350, -6.7F));
  calibrationController.tick(observation(1410, -6.7F));
  if (!calibrationOutput.lastContains("RADIANS:-6.200000")) {
    fprintf(stderr, "FAIL: distance calibration reports measured shaft travel: %s\n",
            calibrationOutput.lines.back().c_str());
    return 1;
  }
  send(calibrationController, "M41 Z-5", observation(1415, -6.7F));
  if (!expect(calibrationOutput.lastContains("done M41 MM_PER_REV:5.067085"),
              "distance conversion uses measured rather than commanded travel"))
    return 1;

  puts("GREEN: production protocol/state-machine conformance passes");
  return 0;
}
