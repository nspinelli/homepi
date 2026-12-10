# Runtime helpers

Small C++ helpers shared by native HomePi services.

## Recovery budget

`include/homepi/runtime/recovery-budget.hpp` grants one automatic recovery per hardware episode.

- Call `on_fault` from a real event (USB remove, serial port gone, playback stall). It never schedules another try by itself.
- `Attempt` means run the recovery once.
- `Ignore` means an attempt is already in flight.
- `Exhausted` means the device failed again before the stable window (default 60 seconds). Do not recover until `on_recovered` runs and a later fault happens after that window.
- `cancel_attempt` is for a fault that turned out not to be recoverable, such as a cable that was unplugged rather than a dead USB controller.
