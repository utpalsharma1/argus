# Argus — the interview script

Plain English throughout. Read this one first; `INTERVIEW.md` is the technical
companion for engineer interviewers.

**The one rule:** never quote a number you haven't measured. Everything in this
document with a number attached came off your own laptop.

---

# Part 1 — What to say first

## The 30-second answer to "tell me about your project"

> Argus is CCTV software I wrote in C++. Normal security cameras just record —
> nobody actually watches sixteen screens, so footage gets looked at *after*
> something bad happened. Argus watches continuously and raises an alert the
> moment something looks wrong, with a video clip that starts a few seconds
> *before* the trigger, so whoever responds already knows what they're walking
> into.
>
> It runs on a cheap computer inside the building, so no video ever leaves the
> site.

Stop there. Let them ask.

## If they ask "what's actually hard about that?"

> Detecting a person isn't hard — that's a solved problem, I used an existing
> model for it. Three things were hard.
>
> **First, understanding what people are doing rather than just where they are.**
> A fall isn't a pose, it's a sudden drop followed by stillness. A fight isn't a
> single frame, it's two people closing fast and then thrashing. So I had to
> track people over time and measure how they move.
>
> **Second, making the measurements mean something.** A camera looks down at the
> floor at an angle, so someone far away moves five pixels while someone close
> moves fifty — for exactly the same real movement. I work out the camera's view
> of the floor and convert everything into metres, so "running is above three
> metres per second" is true on any camera.
>
> **Third, and hardest — knowing when to stay quiet.** A security system that
> cries wolf gets switched off within a week, and then it protects nobody at
> all. Most of my work went into *not* alerting.

---

# Part 2 — The whole picture, in order

This is the mental model. If you understand these seven steps, you understand
the project.

## Step 1 — Getting the video in

A security camera doesn't hand you pictures. It sends compressed data over the
network, the same way a video call does. I use FFmpeg to connect to the camera,
pull that data down, and turn it back into pictures.

**Why not the easy one-line option?** OpenCV has a one-line way to open a camera.
I didn't use it, for three reasons:

- It gives you no audio at all, and half my system listens.
- It throws away the compressed data after decoding — which I need (see Step 7).
- It gives you no control when the camera drops out, and cameras drop out
  several times a day on WiFi.

## Step 2 — Not falling behind

The camera sends frames at a fixed rate whether or not I can keep up. So there's
a queue between "receiving frames" and "analysing frames".

**The important bit:** that queue is a fixed size, and when it's full I throw
away the *oldest* frame.

> **Analogy:** taking notes in a fast lecture. If you fall behind, you skip a
> sentence and stay with the lecturer. You do *not* keep writing every word and
> end up ten minutes behind — because then your notes are about something that
> already finished.

A naive program uses an unlimited queue. Memory grows, and worse, the frames
being analysed get older and older. After ten minutes you're faithfully
analysing footage from five minutes ago. **A security system that alerts five
minutes late is worse than useless, because it looks like it works.**

*(Technical name: a bounded queue with a drop-oldest backpressure policy.)*

## Step 3 — Not wasting effort (this is the money-saver)

> **Analogy:** airport security. Everyone walks through the metal detector —
> fast and cheap. A few people get pulled aside for the wand. Almost nobody gets
> a full bag search. You'd never full-search everyone; you'd need a thousand
> staff.

Argus does the same, in three stages:

| Stage | Question | Cost | How often it runs |
|---|---|---|---|
| 1 | Did *anything* change? | 0.44 ms | every frame |
| 2 | Is that a person, and where? | 55 ms | ~5% of frames |
| 3 | What are their bodies doing? | 20 ms | under 1% |

A corridor is empty or boring most of the time, so stages 2 and 3 almost never
run. **On my test footage, stage 1 rejected 95% of frames.** That's why several
cameras fit on one ordinary laptop instead of one.

*(Technical name: a cascade.)*

## Step 4 — Remembering who is who

The detector has no memory. Every frame it says "there are three people" with no
idea whether they're the same three as last frame.

So I give everyone an invisible name tag and keep it attached. Person #4 walks
behind a pillar and comes out the other side still being #4.

**Why it matters:** without identity you cannot measure anything that takes time
— speed, duration, direction. And every interesting security event takes time.

**The clever part** is the matching. When you have three old people and three new
boxes, which goes with which? The obvious approach — repeatedly pick the best
remaining pair — is wrong exactly when it matters most: **when two people cross
paths.** It can swap their identities, and then everything you calculate about
them afterwards is nonsense.

I use an algorithm that finds the provably best overall matching instead of the
best-looking individual pair. There's a unit test with the exact numbers where
the greedy version fails and mine doesn't.

*(Technical names: multi-object tracking; the Hungarian algorithm.)*

## Step 5 — Turning pixels into metres

This is the part I'm proudest of.

> **Analogy:** look at a photo of a straight road. It appears to narrow into the
> distance, but you know it's the same width all the way — your brain
> automatically corrects for the viewing angle and "flattens" it into a plan
> view.

Argus does that arithmetically. You click four points on the floor and say how
big that rectangle really is. From that it computes a conversion that turns any
floor position in the picture into a real position in metres.

**Why this is the whole ball game:** it means my rules are facts about *people*
rather than facts about *one camera*.

- Pixel-based rule: "moved 50 pixels" — meaningless, needs retuning per camera
- Metre-based rule: "moving at 4 m/s" — that's running, on any camera, anywhere

Point it at a brand-new camera, click four spots, done. **That's the answer to
"how does this work on a camera you've never seen?", and most systems can't
answer it.**

*(Technical name: a homography, or ground-plane calibration.)*

## Step 6 — The rules

Now that everything is in metres and seconds, the rules are just physical
statements:

| Rule | What it measures | The false alarm it's designed to avoid |
|---|---|---|
| Running | speed above 3 m/s, held for 0.6 s | one glitchy frame reading 8 m/s |
| Rapid approach | how fast a gap is closing | two people simply standing near each other |
| Fall | a sudden drop **and** the body going horizontal **and** stillness after | sitting down (slow), crouching (no shape change), bending to pick something up (they get back up) |
| Loitering | staying in a small area for a long time | walking past slowly |
| Convergence | a group **closing on one point** | a queue, a bus stop, a busy corridor |
| Erratic motion | fast limb movement **with repeated direction changes** | waving, which is one smooth arc |

Notice every rule needs **two or three things at once**. That's deliberate — it's
what stops each one firing on its obvious lookalike.

### The question they'll push hardest on: "why not deep learning here?"

Have this ready. It's a strength, not an apology.

> Four reasons, and they're all about it being something someone would actually
> install.
>
> **It can explain itself.** My alerts say *"rapid approach, closing at 3.2
> metres per second, gap now 1.1 metres, with a scream on the microphone."* A
> neural network says *"violence: 0.84"*. The first is something a guard can act
> on and an investigator can audit afterwards. The second is a number nobody can
> argue with or learn from.
>
> **It can be tuned per site.** A loading bay isn't a hospital corridor. With
> rules I change one number. With a black box I'd have to retrain, and I don't
> have that site's data.
>
> **The training data doesn't transfer.** Public violence datasets are mostly
> handheld phone videos of staged fights. A ceiling-mounted camera looking down
> a corridor at 12 frames per second is a completely different kind of picture.
>
> **I can test it.** I can build a fake person that moves at exactly 4 m/s and
> assert the running rule fires. You can't unit-test a neural network.
>
> To be clear, this is the *baseline*, not the ceiling. A learned model is a
> legitimate next step — but it should have to beat this to earn its place, and
> having a baseline is what makes that comparison mean anything.

## Step 7 — Deciding, and the clip

> **Analogy:** a detective. One clue means nothing. Several clues together mean
> something.

Running on its own is somebody catching a bus. Running **at 2am**, **in a
restricted area**, **towards another person**, **after four minutes of
loitering**, **with a scream on the microphone** — that's different.

So each signal has a weight, they get combined, they fade over time, and the
context adjusts them: night raises the score, being alone raises it, a crowd
lowers it.

### The anti-annoyance mechanism

> **Analogy:** a thermostat. It doesn't click on and off every two seconds when
> the room is exactly at the target temperature. It waits until the room is
> properly cold before switching on, and properly warm before switching off.
> That gap is deliberate.

Argus has two thresholds, not one. The score must climb above the upper one to
fire an alert, but fall all the way below a *lower* one before it resets.
Without that gap, a score hovering at the boundary produces alert-clear-alert-
clear a dozen times in ten seconds. **Twelve alerts is worse than zero, because
after the third one the guard mutes notifications for the night.**

*(Technical name: hysteresis.)*

### The clip

> **Analogy:** a dashcam. It's always recording over itself, so when a crash
> happens you already have the ten seconds *before* it.

Argus keeps the last several seconds of every camera in memory at all times.
When an alert fires, the clip it sends includes the run-up, not just the
aftermath.

**The trick that makes it affordable:** I store the *compressed* data, not the
decoded pictures.

- 10 seconds of decoded 720p video ≈ **675 MB** per camera
- The same 10 seconds compressed ≈ **1.3 MB** per camera

That's 500× less. It's the difference between eight cameras fitting in memory
and not. And it's why I couldn't use the easy one-line camera option in Step 1 —
it throws that compressed data away before you can keep it.

---

# Part 3 — The flow, in one breath

Practise this until you can say it in 90 seconds while drawing it.

```
camera → decode → [queue] → did anything move? → is it a person?
                     ↓              ↓                    ↓
              drop oldest      95% stop here        who is who?
                                                         ↓
microphone → listen ─────────────────────→ turn pixels into metres
                                                         ↓
                                                   apply the rules
                                                         ↓
                                              stack the evidence
                                                         ↓
                                    above threshold, and held? → ALERT
                                                         ↓
                              clip from memory + phone notification
```

Six sentences:

1. FFmpeg pulls video and audio off the camera — one thread per camera, because
   network reads block.
2. A fixed-size queue in between, dropping oldest, so we never fall behind.
3. Three-stage cascade — cheap check gates the expensive one.
4. Track people so they keep an identity, then convert positions to metres.
5. Physical rules produce named signals; they're combined with context and
   hysteresis.
6. A separate thread does all the network work, and the clip is pulled from a
   buffer that was already recording.

---

# Part 4 — The stories

These matter more than the features. They show you measure, you doubt yourself,
and you fix root causes.

## Story 1 — The bug that never crashed

> My tests caught a sign error in the geometry. When a point was above the
> horizon — beyond the vanishing point — a division flipped its sign and folded
> it back into the valid range. So instead of saying "I can't work that out", it
> returned a confident, plausible, completely wrong position.
>
> Nothing crashed. Nothing logged an error. It just quietly produced wrong
> answers. That's the shape of most real bugs in this kind of code, and it's why
> I wrote tests that assert on *refusal* — that the system says "I don't know"
> rather than guessing.

## Story 2 — The nine-times-slower stage

> The whole efficiency argument rests on the first check being nearly free. I
> estimated 0.2 milliseconds. I measured it at **1.8** — nine times worse.
>
> I added timers inside it and found the cause: it was shrinking the picture
> first and converting to greyscale second, so the expensive shrinking ran on
> all three colour channels and then two got thrown away. I swapped the order.
> **1.8 ms → 0.83 ms.**
>
> The lesson wasn't about colour channels. It was that my estimate was wrong by
> 9×, and I'd have shipped it if I hadn't measured.

## Story 3 — The benchmark that lied

> I swept the threading configuration and one setting came out 34% faster. I
> nearly took it.
>
> Then I tested it across the *full* range of camera counts instead of just the
> point where it looked best. With only one or two cameras it was **5.8× worse**
> on latency. I'd optimised for the overloaded case and wrecked the normal one.
>
> I kept the original setting and wrote up the reversal. The lesson is about
> benchmarking, not threading: one operating point gave me a confident, wrong
> recommendation.

## Story 4 — The test footage that proved me wrong

> I generated three test videos: people walking normally, someone approaching
> another person aggressively, and two friends hugging. I expected the first and
> third to stay quiet and the second to alert.
>
> I got the opposite on two of three. And the reason the approach video stayed
> silent wasn't tuning — it was a hole in my code. Without camera calibration,
> people's positions came back as "unknown", so **four rules that compare two
> people's positions silently never fired at all.** No error. The system looked
> like it was working with a third of its brain switched off.
>
> The hug alerting turned out to be a genuine design flaw too: my crowding rule
> measured how *many* people were near each other, when it should have measured
> whether they were *coming together*. Density is normal — a queue is dense.
> Convergence is the actual signal.
>
> After fixing both, all three videos behave correctly.

---

# Part 5 — Follow-up questions

### "What happens when the AI can't keep up?"

*The question that separates people who've built systems from people who've
written scripts.*

> That was the most important design decision. A naive pipeline uses an
> unlimited queue, so under load the backlog grows forever and you end up
> analysing footage from minutes ago while looking perfectly healthy.
>
> Mine is a fixed-size queue that drops the *oldest* frame. I'd rather analyse
> 6 of every 10 frames right now than all 10 increasingly late. The number of
> dropped frames is a metric, so a rising drop rate tells the operator the box
> is undersized.
>
> The alert queue uses the opposite policy — it blocks rather than drops —
> because frames are replaceable and alarms aren't.

### "How many cameras can it handle?"

> **Four**, at 12 frames per second, with zero dropped frames and 99th-percentile
> latency of 200 milliseconds. That's on a 4-core 15-watt laptop CPU with no
> graphics card.
>
> Worst case — every camera watching continuous motion, so the cheap first stage
> never filters anything — it's **two**. I'd quote both numbers.

### "How accurate is it?"

**Be honest. This is currently the gap.**

> I haven't run a quantitative accuracy evaluation yet, and I'd rather say that
> than quote a number I can't defend.
>
> What I do have is component-level testing — that identity survives occlusion,
> that the alert doesn't flicker, that the geometry refuses to answer rather
> than guessing — plus behavioural tests on real footage. The next piece of work
> is an evaluation harness against a public dataset.

"I know what I haven't measured" reads as maturity. Bluffing gets caught in one
follow-up.

### "Why C++ and not Python?"

> Python has a rule where effectively only one worker can run at a time, no
> matter how many you hire. Fine for one camera, hopeless for eight sharing a
> compute budget.
>
> And the real work is C++ anyway — the AI engine, the video decoder, the image
> library are all C++ underneath. Writing it in Python means writing a thin
> wrapper over a C++ system. I wanted to build the layer that mattered.
>
> Plus it deploys as one binary on a small box next to the cameras.

### "Isn't this just surveillance?"

Have a real answer; it gets asked more than people expect.

> Fair question, and it shaped the design. Three things.
>
> **Nothing leaves the building.** All the analysis happens on-site. No cloud
> account, no company employee who can watch the feeds, and it keeps working
> when the internet drops.
>
> **There's no identity.** No face recognition, no recognising the same person on
> a different camera. It tracks anonymous moving shapes within one camera's view
> and forgets them when they leave. It literally cannot tell you *who* somebody
> is.
>
> **It never decides anything about a person.** It says "a human should look at
> this camera now". A human makes every actual judgement.

### "Could this replace security guards?"

> No — and I'd be suspicious of anyone claiming it could. It makes one guard
> effective across sixteen cameras instead of two. It's an attention amplifier.

### "What would you do differently?"

Never say "nothing".

> **Build the evaluation harness first.** I built the system and then started
> thinking about how to measure whether it was any good. Every tuning decision I
> made before that was based on judgement rather than a number.
>
> **The fall detection uses one camera to estimate a vertical drop**, which a
> single camera fundamentally can't see properly — I estimate it using the
> person's own height as a ruler. That's why the fall rule also requires the
> shape change and the stillness, rather than trusting the drop alone. With two
> cameras it'd be exact.

### "How would you scale to 100 cameras?"

> First I'd say what breaks: video decoding, not the AI. Decoding scales
> linearly with camera count while the AI cost stays sub-linear because of the
> cheap first stage.
>
> Then three things in order: move decoding onto the graphics chip, which my
> ingest layer already isolates to one file; shard across several machines,
> which works because there's no shared state between cameras; then re-measure
> rather than assume the bottleneck moved where I expect.

---

# Part 6 — Proving you built it

This tends to come up implicitly rather than as a direct question. What
convinces people:

**1. You know the decisions, not just the code.** There are ten written decision
records in `docs/decisions/`, each one saying what you chose, what you rejected,
and what it cost. Nobody writes those for code they didn't write.

**2. You know the bugs.** The four stories in Part 4 are things only the author
knows. Someone who copied a project can describe what it does; they can't tell
you about the sign error that made the geometry return confident wrong answers.

**3. The git history tells the story.** Commits go from "initial" through
"measured benchmarks" to three separate bug fixes, each with the reasoning in the
commit message.

**4. You can say what's wrong with it.** Volunteering the weaknesses before
they're asked is the strongest possible signal. "You're about to ask about
accuracy — I haven't measured it, here's my plan" ends the doubt immediately.

**5. You can change it live.** If someone says "what if running were 4 m/s
instead of 3?", you know it's one line in a config file and you can show them.

---

# Part 7 — The demo

Two minutes, in this order.

**1. Show it running on your own webcam.** Two terminals, box appears round you,
your speed in metres per second updates as you move. This is the moment that
lands, because it's obviously live and obviously yours.

**2. Show the walking video.** Point at the score sitting near zero. *"This is
the boring case, and it's the one most projects get wrong. It stays quiet."*

**3. Show the approach video.** The alert fires and reads:
`rapid_approach — closing at 1.6 m/s, gap now 4.7 m`.
*"Note it tells me the actual measurement, not just a confidence number."*

**4. Show the hug video.** *"Two people running at each other and colliding.
Looks alarming, and an earlier version of my system did alert on it. It's
daytime, there are eighteen other people around, nobody goes to the ground —
so it stays quiet. Knowing when not to fire is most of the work."*

**5. Show the benchmark table.** *"Four cameras, measured, on this laptop."*

Finish on the hug. It's the most memorable thing you have, because it's the
opposite of what people expect a demo to show.

---

# Part 8 — The cheat sheet

| Term | Ten-second version |
|---|---|
| Cascade | Airport security — everyone through the metal detector, almost nobody gets the full search |
| Backpressure | Notes in a fast lecture — skip a sentence, stay current |
| Hysteresis | A thermostat's deadband, so it doesn't click on and off |
| Homography | Flattening a tilted view of the floor into a floor plan, so distances are real |
| Tracking | Invisible name tags that stay attached |
| Hungarian algorithm | Best overall pairing, not best-looking single pair — greedy swaps identities when people cross |
| Sensor fusion | A detective stacking clues |
| Pre-roll buffer | A dashcam — already recording when the crash happens |
| Pose estimation | Finding 17 body landmarks, so you can tell a fall from a crouch |
| Percentile not average | One frame taking 2 seconds hides in an average; p99 tells the truth |

## Numbers to memorise

| | |
|---|---|
| Cameras supported | **4** realistic, **2** worst case |
| End-to-end latency | p50 **2.6 ms**, p99 **200 ms** |
| Detector | **55 ms** per inference |
| First-stage check | **0.44 ms** — 126× cheaper than the detector |
| Frames rejected by stage 1 | **95%** |
| Audio cost | **0.3%** of one CPU core per camera |
| Pre-roll memory | **~1 MB** per camera instead of ~675 MB |
| Tests | **69**, all passing |
| Hardware | 4-core, 15-watt laptop CPU, **no GPU** |
