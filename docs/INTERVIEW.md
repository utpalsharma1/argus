# Interview guide

Everything you need to talk about Argus — to a non-technical interviewer, to an
engineer, and to whoever asks the awkward follow-up.

Read this alongside `docs/decisions/`. This file is the *script*; those files are
the *reasoning*.

> **Rule zero.** Never claim a number you have not measured on your own machine.
> Run `argus_bench` and write the real results into `docs/BENCHMARKS.md`. A
> measured 5 streams beats an invented 8 every single time, because you can
> defend it.

---

## 1. The thirty-second version

> Argus is surveillance software written in C++ that watches CCTV cameras
> continuously and raises an alert the moment something looks wrong — a fall, a
> fight, someone being followed — instead of the footage only being reviewed
> afterwards. It runs on a cheap computer inside the building, so no video ever
> leaves the site.

If they want one more sentence:

> The interesting part isn't detecting people — that's a solved problem. It's
> measuring what they're doing in real-world metres so the same thresholds work
> on any camera, combining several weak clues into one confident decision, and
> knowing when to stay quiet, because an alarm system that cries wolf gets
> switched off within a week.

---

## 2. The two-minute version, for a non-technical interviewer

Use plain language and one concrete story. Do not lead with architecture.

**The problem.** Most CCTV is a dumb recorder. Nobody watches sixteen screens —
human attention on a monitoring task collapses after about twenty minutes. So
footage gets watched *after* something bad happened. It's evidence, not
protection.

**What it does.** Argus watches permanently and taps someone on the shoulder the
moment something looks wrong.

**How it stays cheap.** Think airport security. Everyone goes through the metal
detector — fast. A few get the wand. Almost nobody gets a full bag search. Argus
does the same: a nearly-free check asks *"did anything move?"*, and only if
something did does it ask the expensive question *"is that a person?"*, and only
if people are close together does it ask the very expensive one *"what are their
bodies doing?"* A corridor is empty most of the time, so the expensive work
almost never runs. That's why several cameras fit on one ordinary laptop.

**The clever bit.** A camera views the floor at an angle, so someone far away
looks tiny. "Moved 50 pixels" therefore means nothing — it's a shuffle up close
and a sprint at distance. Argus works out the angle and flattens the scene into
a floor plan, so it thinks in metres. Now "running is above 3 metres per second"
is a fact about people, not about one camera. Point it at a new camera, click
four spots on the floor, and it works.

**The hardest bit.** Not crying wolf. A smoke alarm that goes off every time you
make toast gets its battery pulled — and then it doesn't save your life. So
Argus stacks evidence like a detective. Running alone is someone catching a bus.
Running, at 2am, in a restricted area, towards another person, after four
minutes of loitering, with a scream on the microphone — that's different.

**Then tell the car-park story** (see §3). Stories stick; feature lists don't.

---

## 3. The story to tell

**A university staff car park, 11:40 PM. One camera. Nobody watching.**

- **23:38** — A person has been standing near the wall for four minutes. Argus
  notes it. No alert — standing around isn't a crime.
- **23:41:12** — A second person walks out toward their car. Argus measures
  1.3 m/s. Normal walking. Nothing.
- **23:41:19** — The first person starts moving. On its own, nothing.
- **23:41:22** — The gap has gone from 12 metres to 3 metres in three seconds.
  That's over 3 m/s of approach — not walking over to say hello. Argus stacks it
  up: loitering, plus fast direct approach, plus 23:41, plus nobody else around.
- **23:41:23** — Threshold crossed. Alert fires. About four seconds after the
  approach began.
- **23:41:24** — The guard's phone buzzes. Not "motion on camera 7" — a video
  clip that *starts at 23:41:09*, fourteen seconds earlier, so they can see the
  loitering and the approach and understand the situation before they arrive.

**Then the framing that matters:** Argus never decided "this is an assault." It
cannot know that. What it decided was *"this pattern is unusual enough that a
human should look at this camera right now."* It's a triage system. It turns
sixteen screens nobody is watching into one screen someone is watching at the
right moment.

---

## 4. The story that makes you sound senior

**The alarm that correctly does not go off.**

Campus walkway, 6:30 PM. Two students spot each other, shout, run at each other,
and collide in a hug.

On paper that's alarming: fast approach, high closing speed, sudden contact, a
shout on the microphone. A naive system fires. Argus doesn't, because:

- it's 6:30 PM, not 2 AM
- eleven other people are in view — isolation is a major factor
- it's a main walkway, not a restricted zone
- nobody goes to the ground; both stay upright afterwards

No single fact cleared it. The *combination* did.

> Anyone can build something that fires. Building something that knows when
> *not* to fire is the actual engineering.

---

## 5. Drawing the architecture

Practise this until you can draw it in ninety seconds from memory.

```
   camera ──► decode ──► [queue] ──► motion? ──► detect ──► track ──► metres
                            │                      │                     │
                       drop-oldest             shared pool               ▼
                                                              rules ──► fuse ──► alert
   microphone ──► FFT ──► classify ─────────────────────────────► (same fuse)
                                                                        │
   compressed packets ──► 10s ring buffer ─────────────────────────► clip
```

Six sentences to narrate it:

1. **Ingest** — FFmpeg pulls RTSP off the camera; one thread per camera because
   network reads block.
2. **A bounded queue with drop-oldest** — if analysis falls behind we discard the
   *stalest* frame, so we always analyse recent video instead of an ever-growing
   backlog.
3. **A cascade** — a nearly-free motion check gates an expensive detector, which
   gates a very expensive pose model.
4. **Tracking + ground plane** — persistent identity via Hungarian assignment and
   Kalman filters, then a homography converts positions to metres.
5. **Rules and fusion** — explicit physical rules produce named signals; fusion
   combines them with decay, context, and hysteresis.
6. **Alerting** — a separate thread does all the network work, and the clip is
   remuxed straight out of a ring buffer of compressed packets.

---

## 6. The questions you will be asked

### "Why C++ and not Python?"

> Because this is a systems problem, not a scripting problem. Python has a
> global interpreter lock, so threads can't run Python code in parallel — one
> camera per process, and you can't share a compute budget between them. In C++
> I have real threads, so N cameras run in one process with an inference pool
> that bounds total concurrency.
>
> The other half: all the actual work is C++ anyway. PyTorch, ONNX Runtime,
> OpenCV, FFmpeg — the kernels are C++ and CUDA. Writing it in Python means
> writing a thin veneer over a C++ system. I wanted to build the layer that
> matters: the pipeline, the backpressure, the latency budget.
>
> And it deploys. One binary on a small box next to the cameras.

If they push — *"isn't Python fast enough?"*:

> For one camera, yes. The moment you want eight on one machine with a bounded
> latency budget, no. And that's the difference between a demo and a product.

### "What's your end-to-end latency, and where does it go?"

Have real numbers ready. Then:

> It's measured per stage, not estimated — every stage feeds a histogram, and I
> report p50/p90/p99 rather than averages, because an average hides the
> failures. Ninety-nine frames at 10 ms and one at 2 seconds averages to a
> comfortable 30 ms, while somebody actually waited two seconds.
>
> Run `argus_bench --micro` and it prints the breakdown. On my machine the
> dominant cost is [X], which is why [the thing you did about it].

### "What happens when the AI can't keep up with the cameras?" ★

This is the question that separates people who've built systems from people who
have written scripts. Answer it well.

> That's the most important design decision in the project. A naive pipeline
> uses an unbounded queue, so the backlog grows forever: memory climbs and —
> much worse — the frames being analysed get older and older. After ten minutes
> you're faithfully analysing footage from five minutes ago. A security system
> that alerts five minutes late is worse than useless, because it *looks* like
> it works.
>
> So my frame queue is fixed-size with an explicit overflow policy: drop-oldest.
> Under overload I throw away the stalest frame and keep the freshest. I'd
> rather analyse 6 of every 10 frames in real time than all 10 increasingly
> late. The drop count is exported as a metric, so a rising drop rate is the
> signal that the box is undersized.

If they ask *"why not drop-newest?"*:

> Because freshness is the whole point. Old frames describe a situation that has
> already moved on. The alert queue uses the opposite policy — it *blocks*
> rather than drops — because frames are replaceable and alarms are not.

### "How do you avoid false positives?"

> Four mechanisms, deliberately layered.
>
> **Confirmation.** A detection has to appear several frames in a row before the
> tracker calls it a person, so single-frame detector noise never becomes an
> event.
>
> **Conjunction.** Rules require multiple conditions. The fall rule needs a rapid
> vertical drop *and* the bounding box going from tall-and-thin to short-and-wide
> *and* stillness afterwards. That's what separates a fall from sitting down
> (too slow), crouching (no shape change), and picking something up (they get
> back up).
>
> **Fusion with context.** No single signal fires an alert. Evidence is combined
> with a noisy-OR, decays over time, and is modulated by context — night raises
> the score, being in a crowd lowers it.
>
> **Hysteresis.** Two thresholds. The score must climb above the upper one to
> fire, but fall all the way below a lower one to reset. Without that deadband a
> score hovering at the boundary produces alert-clear-alert-clear a dozen times
> in ten seconds — and twelve alerts is worse than zero, because after the third
> the guard mutes notifications for the night.

### "Why rules instead of a deep learning model?" ★★

The question they will push hardest on. Do not sound defensive — this is a
strength.

> Four reasons, and they're all about it being a system somebody would actually
> install.
>
> **It can explain itself.** My alerts say *"rapid approach, closing at 3.2 m/s,
> gap now 1.1 m, with a scream on audio"*. A classifier says *"violence: 0.84"*.
> The first is something a guard can act on and an investigator can audit. The
> second is a number nobody can argue with or learn from.
>
> **It can be tuned per site.** A loading bay is not a hospital corridor. With
> rules I change one threshold. With a black box I retrain — and I probably
> don't have that site's data.
>
> **The training data doesn't transfer.** Public violence datasets are mostly
> hand-held phone footage of staged fights. A ceiling-mounted camera at 12 fps
> looking down a corridor is a different distribution entirely.
>
> **It's testable.** I can build a synthetic track that moves at exactly 4 m/s
> and assert the running signal fires. You cannot unit-test a classifier.
>
> To be clear, this is the *baseline*, not the ceiling. A learned temporal model
> is a legitimate next step — but it should have to beat this baseline to earn
> its place, and having a baseline to compare against is what makes that
> comparison meaningful in the first place.

### "How would you scale to 100 cameras?"

Do not say "just add more threads."

> First I'd say what breaks: decoding. At my measured numbers, video decode
> dominates, and it scales linearly with camera count while inference is
> sub-linear thanks to the motion gate. So the first wall is decode CPU.
>
> Three things, in order.
>
> **Hardware decode.** VAAPI or NVDEC moves decode off the CPU entirely. That's
> the single biggest win, and my ingest layer already isolates the change to one
> file.
>
> **Horizontal sharding.** The architecture is already shared-nothing per camera
> — no cross-camera state — so 100 cameras is five boxes of 20, not one heroic
> machine. That's also how the industry actually does it.
>
> **Then measure again.** I'd re-run the scaling benchmark rather than assume the
> bottleneck moved where I expect.

### "What's your accuracy? How did you measure it?" ★

**Be honest here.** A fabricated number is the fastest way to lose an interview.

If you have run an evaluation:

> On [dataset], precision X and recall Y at threshold T — here's the PR curve.
> The interesting part is the trade-off: in a security system a false alarm has
> a real cost, because an operator who gets one an hour disables the system. So
> I tune for precision and accept lower recall, and the threshold is a config
> value precisely so a site can make that call themselves.

If you have not yet:

> I haven't run a full quantitative evaluation yet, and I'd rather say that than
> quote a number I can't defend. What I do have is component-level tests —
> tracking through occlusion, ground-plane accuracy with a measured reprojection
> error, the hysteresis behaviour — and the evaluation harness is the next
> piece. I'd run it against RWF-2000 and UCF-Crime.

**That answer is strong.** "I know what I haven't measured" reads as maturity.
Bluffing reads as the opposite, and gets caught in one follow-up.

### "Why the Hungarian algorithm? Isn't greedy fine?"

> Greedy fails exactly when it matters most: two people crossing paths. Greedy
> takes the globally cheapest pair first, which can force a terrible second
> pairing — and the two people swap identities mid-crossing. Everything computed
> from their histories afterwards is then wrong.
>
> It's the assignment problem, it has an exact O(n³) solution, and my matrices
> are rarely bigger than 20×20 so it runs in microseconds. There's no reason to
> accept greedy's mistakes.
>
> There's a unit test for this — `hungarian beats greedy on the crossing case` —
> with the specific cost matrix where greedy scores 1.20 and the optimum is 0.67.

### "Why a Kalman filter? Why not just difference positions?"

> Because detector boxes jitter. A person standing perfectly still gets a box
> that wobbles a few pixels every frame, and differencing raw positions turns
> that jitter into fake velocity — which at distance can read as several metres
> per second and trip the running rule on a stationary person.
>
> The filter blends a motion model with each noisy measurement, weighted by how
> much it trusts each. Two extra benefits matter as much as the smoothing:
> velocity comes out directly as part of the state rather than being
> differenced out, and when someone is briefly occluded it keeps predicting
> where they must be, so identity survives.
>
> One implementation detail I'd point out: I use the Joseph form for the
> covariance update. The textbook shorthand is algebraically equivalent but
> loses symmetry to floating-point rounding over thousands of updates, and the
> filter slowly diverges.

### "Why not just use OpenCV's VideoCapture? It's one line."

> Three reasons, and the third decided it.
>
> No audio at all — that's half the system's senses gone. No control over
> reconnection or timeouts, and an RTSP camera on flaky WiFi drops several times
> a day. And critically: it decodes and throws the compressed data away.
>
> My pre-roll buffer needs the *compressed* packets. Ten seconds of decoded 720p
> is about 675 MB per camera; the same ten seconds compressed is about 1.3 MB.
> That's a factor of five hundred, and it decides whether eight cameras fit in
> RAM. VideoCapture discards that option before you ever see it.

### "How does the pre-roll clip actually work?"

> A fixed-size ring buffer of compressed packets per camera — a dashcam,
> essentially. When an alert fires I snapshot it and remux the packets straight
> into an MP4. No decoding, no re-encoding, no quality loss, and it completes in
> milliseconds.
>
> The subtlety that breaks naive implementations: compressed video can only be
> decoded starting from a keyframe, because most frames only describe the
> difference from the one before. So before exporting I rewind to the most
> recent keyframe. Start anywhere else and the file opens, reports the right
> duration, and renders grey mush.

### "Is a mutex-based queue not a bottleneck? Why not lock-free?"

> I measured before deciding. At about 100 pushes per second per stream, an
> uncontended mutex costs roughly 20 nanoseconds and the queue is nowhere near a
> bottleneck — the profile is dominated by inference and decode.
>
> Lock-free queues are hard to get right, effectively impossible to debug when
> they're wrong, and they'd buy nothing here. I'd adopt one if a profile showed
> real contention. That's in the decision log as ADR-0006.

### "What about privacy? Isn't this surveillance?"

Have a real answer. This question is asked more often than people expect.

> It's a fair question and it shaped the architecture. Three things.
>
> **Nothing leaves the building.** All analysis is on a box on-site. There's no
> cloud account, no vendor employee who can watch the feeds, and it keeps
> working when the internet drops.
>
> **No identity.** There's no face recognition and no re-identification. Argus
> tracks anonymous moving shapes within a single camera's view and forgets them
> when they leave. It cannot tell you *who* someone is, by design.
>
> **It's a triage tool, not a decision-maker.** It never concludes anything about
> a person — it says "a human should look at this camera now." A human makes
> every actual judgement.
>
> The deployment context matters too. A women's hostel choosing to run this on
> its own hardware, with footage that never leaves the premises, is a very
> different thing from a city-wide face-recognition network. The architecture is
> what makes the first possible and the second inconvenient.

### "What would you do differently?"

Never say "nothing." Have two real answers.

> **Evaluation earlier.** I built the system and then started thinking about how
> to measure its accuracy. I should have built the evaluation harness first, so
> every tuning decision had a number attached instead of a feeling.
>
> **The fall detector's use of a single camera.** I estimate vertical drop by
> converting pixel movement using the person's own bounding-box height as a
> ruler. That's approximate — a single camera genuinely cannot see the third
> dimension. It's why the fall rule requires the shape change and the stillness
> as well, rather than trusting the drop measurement alone. With a second camera
> or a depth sensor it'd be exact.

### "What was the hardest bug?"

Have one ready. A real one is best — write yours down as you hit them. This is a
genuine one from this design:

> Getting the pre-roll clip to actually play. The file was the right size, the
> right duration, and rendered as grey mush.
>
> Two causes. First, I was starting the clip wherever the buffer happened to
> begin, rather than at a keyframe — so the decoder had nothing to apply the
> difference frames to. Second, I wasn't copying the codec extradata, which for
> H.264 holds the SPS and PPS headers that tell the decoder how to interpret
> every subsequent frame.
>
> What made it instructive is that neither failure produced an error. Everything
> reported success. That's the shape of most real bugs in media code — the
> failure is silent and only visible in the output.

---

## 7. Traps, and how not to walk into them

| Trap | What not to say | What to say |
|---|---|---|
| "So you trained the AI?" | "Yes" | "No — object detection is commodity, I used pretrained YOLOv8. What's mine is the pipeline, the ground-plane reasoning, and the decision logic. Reinventing the detector would have been a worse use of the time." |
| "What's the accuracy?" | An invented number | Real numbers, or "I haven't measured that yet, and here's my plan." |
| "Is it real-time?" | "Yes, very fast" | "p50 X ms, p99 Y ms end-to-end on N streams, measured on a 4-core 15 W laptop CPU." |
| "Could this replace guards?" | "Yes" | "No — it makes one guard effective across sixteen cameras instead of two. It's an attention amplifier, not a replacement." |
| "Does it work in the dark?" | "Yes" | "The video path degrades with the camera — IR helps, and audio doesn't care about light at all, which is part of why it's there." |
| "Was this a team project?" | Fudging it | The truth. If solo, say solo. |

---

## 8. Ten-second answers to keep in your pocket

- **Cascade** — "Airport security: everyone through the metal detector, few get
  the full search."
- **Backpressure** — "Taking notes in a fast lecture: better to skip a sentence
  and stay current than fall further behind."
- **Hysteresis** — "A thermostat's deadband. Otherwise it clicks on and off at
  the boundary."
- **Homography** — "Flattening a tilted view of the floor into a plan view, so
  distances are real."
- **Kalman filter** — "Blends where you predict something is with where you
  measured it, weighted by how much you trust each."
- **Hungarian** — "Optimal assignment. Greedy swaps two people's identities when
  they cross; this doesn't."
- **Noisy-OR** — "One minus the chance that every clue is independently a false
  alarm."
- **Pre-roll ring buffer** — "A dashcam. It's already recording when the crash
  happens."
- **NMS** — "One person produces fourteen overlapping boxes; this keeps the best
  one."
- **Mel scale** — "Frequency spacing that matches how ears actually hear."

---

## 9. Before the interview

- [ ] Run `argus_bench --micro` and `--scale`; write the numbers in
      `docs/BENCHMARKS.md` and memorise three of them
- [ ] Run `argus_tests` and know what the behavioural tests assert
- [ ] Be able to draw the architecture in 90 seconds from memory
- [ ] Have a 30-second demo ready: run it on a video, show the overlay with
      speeds in m/s, show an alert with its evidence
- [ ] Know your three weakest points and be ready to name them first
- [ ] Re-read `docs/decisions/` — every ADR is a follow-up question with the
      answer already written
- [ ] Practise the car-park story out loud until it takes 60 seconds

**The single best move in the whole interview:** when they ask about a weakness
you already know about, say so before they finish the question. "You're about to
ask about the single-camera depth limitation — yes, that's the weakest part, and
here's how I bounded it." Nothing else signals engineering maturity as fast.
