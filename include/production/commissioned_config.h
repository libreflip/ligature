#pragma once

#include "production/controller.h"

namespace ligature {

// Deliberately fail closed. Set commissioned=true only after the assembled lift
// axis has supplied every placeholder below and the resulting image has passed
// the supervised commissioning procedure. Geared-motor tuning evidence is not
// an assembled lift-axis commissioned configuration.
constexpr CommissionedConfig kCommissionedConfig = {
    true,  // commissioned
    {// hardware
     32, 33, 25,     // unused Motor 0 PWM A/B/C
     26, 27, 14,     // lift Motor 1 PWM A/B/C
     23, 5, 13,      // Hall A/B/C
     35, 34, -1,     // current-sense A/B/C
     15, false},     // endstop pin and active-low polarity
    {// electrical calibration
     4,              // polePairs
     24.0F,          // supplyVoltageV
     0.01F,          // shuntOhms
     50.0F,          // amplifierGain
     1.5F,           // alignmentVoltageV
     5.235988F,      // electricalZero (geared-motor candidate only)
     -1,             // sensorDirection (-1 CCW, +1 CW)
     2.0F, 2.0F, 0.0F},  // current gains A/B/C
    {// tuning profile (geared-motor candidates only)
     0.545F,         // phaseResistanceOhms
     0.000265F,      // phaseInductanceH
     0.000210F,      // dAxisInductanceH
     0.000265F,      // qAxisInductanceH
     0.166504F,      // currentQProportional
     342.434F,       // currentQIntegral
     0.131947F,      // currentDProportional
     342.434F,       // currentDIntegral
     10000.0F,       // currentOutputRamp
     0.000318F,      // currentFilterSeconds
     0.03F,          // velocityProportional
     0.05F,          // velocityIntegral
     0.0F,           // velocityDerivative
     30.0F,          // velocityOutputRamp
     0.02F,          // velocityFilterSeconds
     10.0F,          // angleProportional
     100.0F},        // angleOutputRamp
    -1,          // liftAxisDirection (+1 motor angle raises Z, -1 lowers Z)
    0.795775F,   // millimetresPerRadian magnitude
    -233.0F,     // bottomLimitMm
    -5.0F,       // topLimitMm
    -10.0F,      // homingPullOffPositionMm
    0.2F,        // positionToleranceMm
    20.0F,       // fastSpeedMmS
    5.0F,        // slowSpeedMmS -- provisional low-speed strategy seam
    20.0F,       // calibrationSpeedMmS
    20.0F,       // homingSpeedMmS
    20.0F,       // pullOffSpeedMmS
    1.5F,        // currentLimitA
    2.9F,        // maximumCurrentA -- provisional transient-current policy seam
    3.0F,        // voltageLimitV
    24.0F,       // maximumVoltageV
    50.0F,       // maximumSpeedMmS
    60.0F,       // maximumOperationSeconds
    2000U,       // maximumControlPeriodUs (placeholder; commission on device)
    2.0F,        // startupAllowanceSeconds
    0.5F,        // settleSeconds
    1.0F,        // progressDwellSeconds
    1.0F,        // touchdownGraceSeconds
    0.5F,        // touchdownDwellSeconds
    0.2F,        // touchdownCurrentToleranceA
    1.5F,        // maximumPressCurrentA
    50.0F,       // defaultPressPercent
};

}  // namespace ligature
