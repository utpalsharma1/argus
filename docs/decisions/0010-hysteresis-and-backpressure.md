# ADR-0010: Two-threshold hysteresis and drop-oldest backpressure

**Status:** accepted
**Date:** 2026-07-25

## Context

Two failure modes destroy alarm systems in the field, and neither shows up in a
demo:

1. **Chattering.** The alert flickers on and off, and the operator mutes it.
2. **Lagging.** The system falls behind and alerts about things that happened
   minutes ago, while appearing to work perfectly.

Both are decided by a handful of lines, and both are invisible until deployment.

## Decision A: hysteresis on the alert state

Two thresholds, not one:

```
raise_threshold = 0.62    // must climb above this to fire
clear_threshold = 0.38    // must fall below this to reset
```

Plus a sustain requirement (the score must hold above `raise` for 0.5 s) and a
cooldown after firing.

`Config::validate()` **refuses to start** if `clear >= raise`.

### Reasoning

With a single threshold, a score hovering at the boundary produces
alert-clear-alert-clear a dozen times in ten seconds. Twelve notifications is
worse than zero: after the third, the guard mutes notifications for the night,
and the system now protects nobody.

The gap between the two thresholds is a deadband — exactly what a thermostat
uses to avoid clicking on and off when the room sits at the target temperature.

The sustain requirement handles a different case: a single-frame spike from one
bad detection. It costs half a second of latency and removes an entire class of
false alert.

Escalation deliberately bypasses the cooldown. If a situation gets materially
worse while an alert is already active, that is worth a second notification —
suppressing it would be the wrong kind of quiet.

`tests/test_behaviour.cpp` asserts this directly: oscillate the score across the
raise threshold thirty times and fewer than four alerts may fire.

## Decision B: bounded queues with an explicit overflow policy

```cpp
BoundedQueue<Frame>  frames_{4,  OverflowPolicy::DropOldest};
BoundedQueue<Alert>  queue_ {64, OverflowPolicy::Block};
```

### Reasoning

A naive pipeline uses an unbounded queue. When inference is slower than the
camera, the backlog grows forever: memory climbs, and — far worse — the frames
being analysed get older and older. After ten minutes you are faithfully
analysing footage from five minutes ago. **A security system that alerts five
minutes late is worse than useless, because it looks like it works.**

So the queue is fixed-size and the overflow behaviour is a stated decision, not
an accident:

- **Video frames: drop-oldest.** Under overload, discard the stalest frame and
  keep the freshest. Better to analyse 6 of every 10 frames in real time than
  all 10 increasingly late. Freshness beats completeness.
- **Alerts: block.** The opposite policy, for the opposite reason. Frames are
  replaceable; alarms are not. If the delivery thread has fallen far enough
  behind to fill 64 slots, something is badly wrong and applying backpressure
  beats silently discarding an alarm.

The queue depth of 4 is deliberately shallow. A deeper queue does not help — it
only means analysing older frames — while adding latency and hiding the problem.

The drop counter is exported as a metric, so a rising drop rate is the signal
that the machine is undersized. That is the number to watch during
`argus_bench --scale`.

## Consequences

- Up to 0.5 s of extra alert latency from the sustain requirement — accepted, it
  buys a large reduction in false alerts
- Frames are genuinely discarded under load, and that is visible in the metrics
  rather than hidden
- Two config values whose relationship is load-bearing, so it is validated at
  startup with a message that explains why
