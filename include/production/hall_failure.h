#pragma once

#include <stdint.h>

namespace ligature {

enum class HallFailureKind : uint8_t {
  None,
  RawState,
  SkippedState,
};

struct HallFailure {
  HallFailureKind kind;
  int8_t fromState;
  int8_t toState;
};

}  // namespace ligature
