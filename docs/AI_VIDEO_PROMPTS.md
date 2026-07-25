# Prompts for generating test footage

Paste these into an AI video generator (Sora, Veo, Kling, Runway, Pika — any of
them). Save each result into `data/test_footage/` with the filename given.

---

## The part that matters most

Every prompt below starts with the same block. **Do not drop it** — it is what
makes the output usable rather than pretty. A moving camera defeats the motion
gate entirely, and a camera at eye level makes the ground-plane maths
unreliable.

> **Static security camera footage. The camera is completely fixed and mounted
> high on a wall, about 3 metres up, angled downward at roughly 30 degrees so
> the floor fills the lower two thirds of the frame. No camera movement, no
> pan, no tilt, no zoom, no handheld shake. Wide shot. Whole bodies visible
> including feet. Even, consistent lighting. Plain realistic CCTV look, no
> cinematic effects, no colour grading, no slow motion.**

Then add the scene.

---

## 1. `walking.mp4` — the baseline

This is the most important one, and it's the one people skip. It tests that the
system stays **quiet**. If this fires an alert, something is wrong.

> *[static camera block]* Two people walk calmly across an empty office
> corridor at normal walking pace, passing each other in the middle without
> interacting. They walk from one end of the frame to the other. Nothing
> dramatic happens. Daytime, lights on.

**Expect:** boxes and stable track IDs, speeds around 1.2–1.5 m/s, threat score
near zero, no alert.

---

## 2. `running.mp4` — the speed rule

> *[static camera block]* A single person runs quickly across an empty car park,
> entering from the left and exiting right. They are clearly sprinting, not
> jogging. Daytime.

**Expect:** speed above 3 m/s, a `running` signal, box turns red in the
overlay. On its own it should *not* produce a high-severity alert — running by
itself is someone catching a bus.

---

## 3. `approach.mp4` — the rapid approach rule

> *[static camera block]* One person stands still near a wall in an empty
> underground car park at night. A second person enters from the far side and
> walks toward them, slowly at first, then accelerating quickly over the last
> few metres until they are close. The standing person does not move. Dim
> overhead lighting.

**Expect:** the strongest scenario in the set. Loitering, then closing speed
above 2 m/s, at night, with only two people present → `rapid_approach` plus the
night and isolation multipliers → this is the one that should alert.

---

## 4. `fall.mp4` — the fall rule

> *[static camera block]* A person walks across a warehouse floor, suddenly
> loses their balance and falls forward onto the ground, then stays lying
> motionless on the floor for several seconds. Nobody else is present. Bright
> industrial lighting.

**Expect:** rapid vertical drop, bounding box flipping from tall-and-thin to
short-and-wide, then stillness. All three are required — that conjunction is
what stops the rule firing on people sitting down.

**Ask for the longest clip the tool allows.** The rule needs ~2 seconds of
stillness *after* the fall, and short clips often cut before that.

---

## 5. `hug.mp4` — the false positive that must NOT fire

The most valuable clip in the set, and the one that makes the best interview
demo — showing what the system *doesn't* do.

> *[static camera block]* Two friends spot each other on a busy university
> walkway in the late afternoon, run toward each other and embrace in a hug.
> Around ten other people are walking past in the background. Bright daylight.

**Expect:** fast approach and high closing speed — but daytime, a crowd
present, and nobody goes to the ground. The context multipliers should damp it
below threshold. **No alert.**

---

## 6. `loitering.mp4` — duration

> *[static camera block]* A person stands near a doorway in an alley, shifting
> their weight and occasionally looking around, but staying in the same small
> area the entire time. Nobody else passes. Evening, dim light.

**Expect:** the person stays inside a small radius. Note the default threshold
is **180 seconds**, so a 10-second clip will *not* trigger it — for testing,
temporarily set `rules.loiter_duration_s` to `8` in `config/argus.json`.

---

## 7. `crowd.mp4` — group behaviour

> *[static camera block]* Five or six people converge quickly from different
> directions toward a single point in a plaza, forming a tight group. Daytime.

**Expect:** a `crowding` signal once enough people are within the crowd radius.

---

## 8. `night_empty.mp4` — the quiet test

Nothing happens on purpose. It tests the cascade, not the detector.

> *[static camera block]* An empty office corridor at night, lit only by
> emergency lighting. Completely still, nobody present, nothing moves.

**Expect:** motion gate pass rate near zero, the detector barely running, near-
zero CPU. This clip is how you *demonstrate* the cascade rather than assert it.

---

## Priority, if you only make a few

1. **`walking.mp4`** — proves it stays quiet
2. **`approach.mp4`** — proves it fires when it should
3. **`hug.mp4`** — proves it knows when *not* to
4. `fall.mp4`
5. the rest

That set of three tells the whole story: it detects, it reasons about context,
and it exercises restraint.

---

## Settings to request, whatever tool you use

| Setting | Value | Why |
|---|---|---|
| Resolution | 1280×720 or higher | matches a real CCTV substream |
| Frame rate | 24–30 fps | Argus samples down to 12 anyway |
| Duration | **as long as possible** | temporal rules need seconds |
| Aspect | 16:9 | |
| Motion | **static camera** | say it again in the negative prompt |

**Negative prompt, if the tool supports one:**

> camera movement, panning, zooming, handheld, shaky, drone shot, close-up,
> slow motion, cinematic, film grain, colour grading, text overlay, watermark

---

## After you generate them

Drop the files into `data/test_footage/` and tell me the names. I'll point
Argus at them, run it, and we'll look at the overlays and the signals together.

Before trusting any result, sanity-check two things yourself:

1. **Did the camera actually stay still?** Compare the first and last frame.
2. **Do the people stay the same person?** If someone morphs into somebody
   else, the tracker will split them — that's the video, not the code.
