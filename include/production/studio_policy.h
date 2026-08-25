#pragma once

#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "production/controller.h"

namespace ligature {

enum class StudioAction : uint8_t {
  Reject,
  CommanderGlobal,
  Motor,
};

struct StudioDecision {
  StudioAction action;
  bool write;
  bool runtimeModified;
};

inline bool studioStateAllowsParameters(const State state) {
  return state == State::CommissioningOnly || state == State::IdleUntrusted ||
         state == State::IdleTrusted || state == State::Ready ||
         state == State::Holding;
}

inline bool parseStudioValue(const char* text, float& value) {
  if (text == nullptr || text[0] == '\0') return false;
  char* end = nullptr;
  value = strtof(text, &end);
  return end != text && (*end == '\0' || *end == '\r') && isfinite(value);
}

inline StudioDecision evaluateStudioLine(
    const char* line, const size_t length, const State state,
    const CommissionedConfig& config) {
  const StudioDecision reject = {StudioAction::Reject, false, false};
  if (line == nullptr || length == 0U || length > kMaximumProductionLine) {
    return reject;
  }
  if (line[0] == '@' || line[0] == '#') {
    if (length != 2U || line[1] < '0' || line[1] > '9' ||
        !studioStateAllowsParameters(state)) {
      return reject;
    }
    return {StudioAction::CommanderGlobal, true, false};
  }
  if (line[0] != 'M' || length < 2U ||
      !studioStateAllowsParameters(state)) {
    return reject;
  }

  const char* command = line + 1U;
  const size_t commandLength = length - 1U;
  if (commandLength == 1U && strchr("QDVACETRLK", command[0]) != nullptr) {
    return {StudioAction::Motor, false, false};
  }
  if (commandLength == 2U &&
      ((strchr("QDVA", command[0]) != nullptr &&
        strchr("PIDRLF", command[1]) != nullptr) ||
       (command[0] == 'L' && strchr("UCV", command[1]) != nullptr) ||
       (command[0] == 'M' && strchr("DCS", command[1]) != nullptr))) {
    return {StudioAction::Motor, false, false};
  }
  if (commandLength == 3U && command[0] == 'M' && command[1] == 'G' &&
      command[2] >= '0' && command[2] <= '7') {
    return {StudioAction::Motor, false, false};
  }

  if (commandLength > 2U && command[0] == 'L' &&
      strchr("UC", command[1]) != nullptr) {
    float value = 0.0F;
    if (!parseStudioValue(command + 2U, value) || value <= 0.0F) {
      return reject;
    }
    const float maximum = command[1] == 'U' ? config.maximumVoltageV
                                             : config.maximumCurrentA;
    if (!isfinite(maximum) || value > maximum) return reject;
    return {StudioAction::Motor, true, true};
  }

  if (commandLength > 2U && command[0] == 'M' && command[1] == 'D') {
    float value = 0.0F;
    if (!parseStudioValue(command + 2U, value) || value < 0.0F ||
        value > 10000.0F || value != floorf(value)) {
      return reject;
    }
    return {StudioAction::Motor, true, false};
  }
  if (commandLength >= 3U && command[0] == 'M' && command[1] == 'S') {
    for (size_t index = 2U; index < commandLength; ++index) {
      if (command[index] != '0' && command[index] != '1') return reject;
    }
    return {StudioAction::Motor, true, false};
  }
  if (commandLength == 2U && command[0] == 'M' && command[1] == 'C') {
    return {StudioAction::Motor, true, false};
  }
  return reject;
}

inline bool productionLookingLine(const char* line, const size_t length) {
  if (line == nullptr || length == 0U) return true;
  return line[0] == '?' ||
         ((line[0] == 'G' || line[0] == 'M') && length > 1U &&
          line[1] >= '0' && line[1] <= '9');
}

}  // namespace ligature
