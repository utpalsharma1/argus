# ADR-0008: Interpretable rules for the threat logic

**Status:** accepted
**Date:** 2026-07-25

## Context

The headline capability — deciding that something is wrong — could be a learned
model. The obvious path is to fine-tune a video classifier on a public violence
dataset and report an accuracy figure.

## Decision

Implement the threat logic as explicit rules over physical measurements. Treat a
learned temporal model as a possible future upgrade that must beat this
baseline.

Pretrained networks are still used for the commodity parts: person detection and
pose estimation. Those are solved problems and reinventing them would be a worse
use of the time.

## Reasoning

**1. Explainability is a functional requirement, not a nicety.**

```
rapid_approach  track 7 → track 4,  closing 3.2 m/s,  gap now 1.1 m
```
versus
```
violence: 0.84
```

The first is something a guard can act on, an investigator can audit after an
incident, and an engineer can debug when it misfires. The second is a number
nobody can argue with or learn from.

**2. Per-site tuning.** A loading bay is not a hospital corridor. With rules,
adapting to a site is changing one threshold in a config file. With a black box
it is retraining — and the site's data does not exist.

**3. Training data does not transfer.** Public violence datasets (RWF-2000, RLVS)
are predominantly hand-held phone footage of staged fights: close, well-lit,
centred, 30 fps. A ceiling-mounted camera at 12 fps looking down a corridor is a
different distribution. Models trained on the former degrade badly on the
latter, and the reported accuracy is measured on the wrong thing.

**4. Testability.** `tests/test_behaviour.cpp` builds a synthetic track moving at
a known speed and asserts the correct signal fires. It asserts the alert does
not chatter when the score oscillates. It asserts identity survives occlusion.
None of that is possible against a classifier.

**5. Honesty about authorship.** "I fine-tuned a notebook" and "I designed a
kinematic rule engine over ground-plane measurements with evidence accumulation
and hysteresis" are different claims, and only one of them survives a follow-up
question.

## The rules

Each is a physical statement, with the conjunction that prevents its obvious
false positive:

| Signal | Measurement | The false positive it guards against |
|---|---|---|
| Running | ground speed > 3 m/s, sustained 0.6 s | one noisy frame reading 8 m/s |
| Rapid approach | closing speed, gap, distance closed | two people simply standing near each other |
| Fall | vertical drop **and** aspect-ratio flip **and** stillness | sitting (slow), crouching (no shape change), bending (they get up) |
| Loitering | containment radius **and** duration | walking past slowly |
| Erratic motion | limb speed **and** direction reversals | a wave, which is one smooth arc |
| Crowding | people within a radius | a queue |
| Tailgating | gap **and** both moving **and** duration | two people chatting |

## Alternatives rejected

**Fine-tune a video classifier.** Rejected on all five points above. It remains
the natural Phase 2, and having this baseline is what would make that comparison
meaningful.

**Rules on raw pixel measurements.** Rejected — see ADR-0009. Pixel thresholds do
not transfer between cameras, which destroys most of the value of having rules
at all.

## Consequences

- Thresholds are judgements that need tuning, and the initial values are
  educated guesses rather than fitted parameters
- Some genuine events with no clean physical signature will be missed
- **In exchange:** every alert explains itself, every rule is unit-tested, and
  the system can be adapted to a new site in minutes
- The small audio classifier follows the same philosophy: named spectral
  features with stated thresholds, and an optional learned refinement that is
  absent by default
