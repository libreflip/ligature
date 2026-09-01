# Production firmware integration status

The `production` PlatformIO environment contains the host-testable Ligature
production firmware. Its platform-independent core is in
`include/production/controller.h` and `src/production/controller.cpp`; the ESP32
adapter is in `src/production/main.cpp`.

## Safety status

This checkout is **not production-ready and must not be used for powered
lift-axis motion yet**.

`include/production/commissioned_config.h` deliberately has
`commissioned=false` and an invalid distance conversion. The image therefore
boots `COMMISSIONING_ONLY`, keeps PWM off, and rejects `M3`. Before that marker
can change, the assembled lift axis still needs:

- a confirmed endstop GPIO and polarity (`hardware.endstopPin` is currently
  unset in the commissioned configuration);
- the accepted assembled-axis distance conversion, bottom limit, tuning,
  homing, touchdown, and press-level values;
- device validation of the cooperative `M40` alignment sequence under its
  fixed alignment-voltage ceiling;
- confirmation of the compiled electrical zero, current-sense mapping and
  gain signs on the assembled controller;
- acceptance of the direct Hall-feedback request at every commissioned
  operational speed;
- device verification of boot/reset PWM behavior, stored electrical
  calibration, Hall feedback, current feedback, endstop behavior, motion,
  homing, touchdown, hold, stop latency, serial scheduling, and capture timing.

The source now includes cooperative Hall/electrical/current-sense alignment,
control-deadline fault observations, a bounded Studio adapter, signed Studio
targets in `READY`, position-settle deadband behavior, and complete capture
fields. Alignment uses its fixed voltage ceiling and ignores live current
limit, clipping, and feedback-validity faults while active. Its settled
current-sense samples must still yield a valid channel and polarity mapping.
Normal operation retains immediate current and ADC-clipping faults. The single
commissioned configuration owns the pins, lift-axis direction, electrical
calibration, current-sense mapping and gains, tuning profile, and motion limits.
The normal-operation current-fault rule and direct Hall-feedback speed request
are the accepted issue #21 policies. Existing Hall, smoke-test, and
geared-motor evidence still does not validate the assembled lift axis.

## Offline conformance

Build and run the host harness with an ordinary C++ compiler:

```sh
c++ -std=c++11 -Wall -Wextra -Werror -Iinclude \
  src/production/controller.cpp \
  test/production_conformance/test_main.cpp \
  -o /tmp/ligature-production-conformance
/tmp/ligature-production-conformance
```

The harness covers fail-closed configuration, strict and malformed grammar,
command permissions, trust gates, the one-command relative override, homing and
the negative-Z frame, soft limits, travel and alignment deadlines, operation
framing, `M53`/`M112`, reset/reconnect behavior, synthetic Hall/current/endstop/
control-deadline faults, heartbeat interleaving, touchdown saturation and hold,
bounded Studio commands, and complete buffered capture transfer. It is
simulation, not physical validation.

Build the firmware with:

```sh
/Users/hrmny/.platformio/penv/bin/pio run -e production
```
