# ADR-0009: Ground-plane homography; thresholds in SI units

**Status:** accepted
**Date:** 2026-07-25

## Context

Every measurement in a video system starts in pixels. The question is whether to
keep it there.

## Decision

Compute a homography from image coordinates to real-world floor coordinates for
each camera. Express every threshold in metres, metres per second, and seconds.
Anchor everything on the person's **feet point** (bottom-centre of the bounding
box) rather than the box centre.

## Reasoning

**Pixel thresholds are a property of one camera, not of the world.**

A camera views the floor at an angle, so the same real motion covers wildly
different pixel counts depending on where in the frame it happens. Near the
camera, 50 pixels is a shuffle; at the far end it is a sprint. A pixel threshold
must therefore be tuned per camera, per lens, per mounting height — and retuned
whenever any of those change.

This is precisely why cheap analytics systems are unusable in practice: the
installer tunes them once, the tuning is fragile, and nobody re-tunes.

**A homography is exact for points on a plane.** Not an approximation. A floor is
a plane. Four correspondences determine the transform, and the result maps any
floor point to real coordinates.

**What this makes possible:**

```
"moving at 4.1 m/s"                     → running, on any camera, anywhere
"gap closed 5 m → 0.5 m in one second"  → a lunge
"stayed within 3 m for 4 minutes"       → loitering
```

Point Argus at a new camera, click four floor points, and the detection logic is
untouched. That is the single strongest answer to *"how does this generalise to a
camera you've never seen?"*

**Feet, not centre.** The box centre sits at torso height and floats above the
plane, so mapping it through a floor homography places the person one to two
metres from where they actually are. Feet touch the floor, which is the only
part of a standing person whose ground position is knowable from one camera.

## Honest limitations

Stated here because they will be asked about:

1. **Only valid for points on the plane.** Hence the feet point. Anything not on
   the floor — a person on stairs, someone lying on a table — is mismeasured.
2. **Degrades toward the horizon.** Near the vanishing point one pixel of
   detector jitter maps to tens of metres. `to_ground()` detects this
   (homogeneous divisor near zero) and returns `nullopt` rather than a confident
   wrong number. Beyond `max_valid_distance_m` it also declines.
3. **Needs a two-minute manual step.** `argus_calibrate` handles it, reports the
   RMS reprojection error, and draws a one-metre grid so the result can be
   checked by eye.
4. **Height is approximate.** Vertical drop for the fall rule is estimated using
   the person's own bounding-box height as a ruler, because a single camera
   cannot see depth. This is why the fall rule requires the shape change and the
   stillness as well, rather than trusting the drop alone.

## Graceful degradation

Uncalibrated cameras are not broken. `metres_per_pixel_from_height()` estimates
scale from how tall the bounding box is versus an assumed 1.70 m person. Much
less accurate, and it assumes the person is upright — but it means Argus does
something sensible out of the box, and the failure mode is degraded precision
rather than nonsense.

## Consequences

- One manual calibration step per camera
- A whole geometry module and its tests
- **In exchange:** thresholds that are facts about human beings rather than facts
  about one lens, and a system that can be installed on a new camera in minutes
