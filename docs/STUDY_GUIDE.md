# Argus — everything you need, in plain English

This is the one document to study. Read it, say the script out loud a few times,
and you'll be able to hold a conversation about this project with anyone —
technical or not.

**Two rules for everything below:**

1. **Never claim a number you haven't measured.** Every number here came off
   your own laptop.
2. **Never oversell.** Say what it does, say what it doesn't, and let the work
   speak. "I haven't measured that yet" is a strong answer, not a weak one.

---

# PART 1 — The three-minute script

Say this out loud until it's natural. Don't memorise it word for word — memorise
the *order*, so you sound like you're thinking, not reciting.

---

**The problem** *(~30 seconds)*

> Most CCTV cameras are just recorders. They capture everything, and nobody
> watches. If you put someone in front of sixteen screens, their attention is
> effectively gone in about twenty minutes — that's a known limit, it's not
> about being lazy.
>
> So what actually happens is footage gets reviewed *after* something has
> already happened. It's evidence. It was never protection.

**What I built** *(~30 seconds)*

> I built software called Argus that watches the cameras continuously and
> raises an alert the moment something looks wrong — someone falling, someone
> being followed, a fight starting. It sends a message with a short video clip
> that starts a few seconds *before* the trigger, so whoever responds already
> knows what they're walking into.
>
> It's written in C++ and runs on a cheap computer inside the building, so no
> video ever leaves the site.

**What was actually hard** *(~60 seconds)*

> Detecting a person in a picture wasn't the hard part — that's a solved
> problem and I used an existing model for it. I didn't want to reinvent
> something that already works well.
>
> Three things were hard.
>
> **First, understanding behaviour rather than just presence.** A fall isn't a
> pose, it's a sudden drop followed by stillness. A fight isn't one frame, it's
> two people closing fast and then struggling. So I had to follow each person
> across frames and measure how they moved over several seconds.
>
> **Second, making those measurements mean something.** A camera looks down at
> the floor at an angle. Someone far away moves five pixels while someone close
> moves fifty — for exactly the same real movement. So I work out the camera's
> view of the floor and convert everything into metres. That way a rule like
> "running is above three metres per second" is true on any camera, instead of
> having to be re-tuned for each one.
>
> **Third — and this was genuinely the hardest — knowing when to stay quiet.**
> An alarm system that goes off too often gets switched off, and then it
> protects nobody. So most of my effort went into *not* alerting: requiring
> several pieces of evidence at once, and taking context into account. The same
> behaviour at two in the morning in an empty car park isn't the same as at six
> in the evening on a busy walkway.

**Where it stands** *(~30 seconds)*

> It runs on four cameras at once on my laptop, which is a four-core machine
> with no graphics card. End to end it takes about 200 milliseconds in the
> worst case. Those are measured numbers — I wrote a benchmarking tool because
> I didn't want to guess.
>
> What I haven't done yet is a proper accuracy evaluation against a public
> dataset. I can tell you it works on my test footage and I can show you, but I
> can't give you a precision figure, and I'd rather say that than make one up.
> That's the next piece of work.

---

**That's about three minutes.** Then stop and let them ask.

**If you only remember four sentences, remember these:**

> Cameras record, nobody watches, so footage becomes evidence instead of
> protection.
> I built something that watches continuously and calls for help immediately.
> The hard part wasn't detecting people — it was measuring what they're doing
> in real-world units, and knowing when to stay quiet.
> Four cameras on a laptop, 200 milliseconds, measured.

---

# PART 2 — How it works, in seven steps

Understand these and you understand the project. Each has an analogy — use the
analogy first, always.

## 1. Getting the video

A security camera doesn't hand you pictures. It sends compressed data over the
network, like a video call. I use a library called FFmpeg to connect, pull that
data down, and turn it back into pictures. It also gets the audio, because
cameras have microphones.

**If they ask why not the easy option:** OpenCV has a one-line way to open a
camera. It doesn't give you audio, it gives you no control when the camera drops
out — and cameras drop out several times a day on WiFi — and it throws away the
compressed data, which I need later for the clips. So I used the layer
underneath it.

## 2. Not falling behind

> **Analogy:** taking notes in a fast lecture. If you fall behind, you skip a
> sentence and stay with the lecturer. You don't keep writing every word and end
> up ten minutes behind — because then your notes are about something that
> already finished.

There's a queue between "receiving frames" and "analysing frames", and it's a
**fixed size**. When it's full, I throw away the *oldest* frame.

**Why it matters:** the obvious way is an unlimited queue. But then if the
computer can't keep up, the backlog grows forever and you end up analysing
footage from five minutes ago — while the system looks perfectly healthy. **A
security system that alerts five minutes late is worse than useless, because it
looks like it's working.**

## 3. Not wasting effort

> **Analogy:** airport security. Everyone goes through the metal detector —
> quick and cheap. A few get pulled aside for the wand. Almost nobody gets a
> full bag search. You'd never full-search everyone; you'd need a thousand
> staff.

Argus asks three questions in increasing order of cost:

| Question | Cost | How often |
|---|---|---|
| Did anything change at all? | 0.4 ms | every frame |
| Is that a person, and where? | 55 ms | ~5% of frames |
| What are their bodies doing? | 20 ms | under 1% |

A corridor is empty most of the time, so the expensive questions almost never
get asked. **On my test footage the first check rejected 95% of frames.** That's
why four cameras fit on one laptop instead of one.

## 4. Remembering who is who

The detector has no memory. Every frame it says "there are three people" with no
idea if they're the same three as last frame.

> **Analogy:** invisible name tags that stay attached.

Person #4 walks behind a pillar and comes out still being #4.

**Why it matters:** without identity you can't measure anything that takes time —
speed, direction, how long someone's been there. And every interesting security
event takes time.

**The subtle part:** when you have three old people and three new boxes, which
goes with which? The obvious method — repeatedly pick the best-looking pair —
fails exactly when it matters most: **when two people cross paths.** It can swap
their identities, and then everything you calculate about them afterwards is
wrong. I use a method that finds the best *overall* matching instead. There's a
test with the exact numbers where the simple approach fails and mine doesn't.

## 5. Turning pixels into metres

This is the part I'd talk about most.

> **Analogy:** look at a photo of a straight road. It looks like it narrows into
> the distance, but you know it's the same width all the way — your brain
> corrects for the angle automatically.

Argus does that with arithmetic. You click four points on the floor and say how
big that rectangle really is. From that it can convert any floor position in the
picture into a real position in metres.

**Why this matters more than anything else:** it means the rules are facts about
*people*, not facts about *one camera*.

- "Moved 50 pixels" — meaningless, needs re-tuning for every camera
- "Moving at 4 metres per second" — that's running, on any camera, anywhere

Point it at a brand-new camera, click four spots, done. **That's the answer to
"how does this work on a camera you've never seen?", and it's the thing most
systems can't answer.**

## 6. The rules

Now that everything is in metres and seconds, the rules are physical statements:

| Rule | What it measures | The mistake it's designed to avoid |
|---|---|---|
| Running | speed above 3 m/s, held for half a second | one glitchy frame reading 8 m/s |
| Rapid approach | how fast a gap is closing | two people just standing near each other |
| Fall | sudden drop **and** body going horizontal **and** stillness after | sitting down (too slow), crouching (no shape change), picking something up (they get back up) |
| Loitering | staying in a small area a long time | walking past slowly |
| Convergence | a group **closing on one point** | a queue, a bus stop, a busy corridor |
| Struggling | fast arm movement **with repeated direction changes** | waving, which is one smooth arc |

**Notice every rule needs two or three things at once.** That's deliberate — it's
what stops each one firing on its obvious lookalike.

## 7. Deciding, and the clip

> **Analogy:** a detective. One clue means nothing. Several together mean
> something.

Running on its own is someone catching a bus. Running **at 2am**, **in a
restricted area**, **towards another person**, **after four minutes of standing
around** — that's different.

So each signal has a weight, they get combined, they fade over time, and the
context adjusts them. Being alone raises the score. A crowd lowers it — because a
crowd isn't just context, it's *help*.

**The anti-annoyance part:**

> **Analogy:** a thermostat. It doesn't click on and off every two seconds when
> the room is exactly at target. It waits until it's properly cold to switch on,
> and properly warm to switch off. That gap is deliberate.

Argus has two thresholds. The score has to climb above the higher one to fire,
but fall below a *lower* one to reset. Without that gap, a score sitting near the
boundary would send alert-clear-alert-clear a dozen times in ten seconds. **And
twelve alerts is worse than zero, because after the third one the guard mutes
notifications for the night.**

**The clip:**

> **Analogy:** a dashcam. It's always recording over itself, so when a crash
> happens you already have the ten seconds before.

Argus always keeps the last several seconds of every camera in memory. When
something fires, the clip includes the run-up **and** what happened next.

The trick that makes it affordable: I store the *compressed* data, not the
decoded pictures. Ten seconds of decoded video is about 675 MB per camera. The
same ten seconds compressed is about 1.3 MB. That's 500 times less, and it's the
difference between eight cameras fitting in memory and not.

---

# PART 3 — Questions, with genuine answers

## "Why C++ and not Python?"

> Python has a rule where effectively only one worker can run at a time, no
> matter how many you hire. That's fine for one camera. For eight sharing one
> computer it doesn't work.
>
> Also, the heavy lifting is C++ anyway — the AI engine, the video decoder, the
> image library are all C++ underneath. Writing it in Python means writing a thin
> wrapper around a C++ system. I wanted to build the part that actually mattered.
>
> And it ends up as one program you can drop on a small box next to the cameras.

## "What happens when the computer can't keep up?"

*This is the one that separates people who've built systems from people who've
written scripts. Take your time.*

> That was the most important decision in the project. The naive approach uses an
> unlimited queue, and under load the backlog just grows — so you end up
> analysing footage from minutes ago while everything looks fine.
>
> Mine is a fixed-size queue that throws away the *oldest* frame. I'd rather
> analyse six out of every ten frames right now than all ten increasingly late.
>
> The number of dropped frames is tracked, so if it starts climbing, that tells
> the operator the computer is undersized. It's visible rather than hidden.

## "How many cameras can it handle?"

> Four, at twelve frames a second, with nothing dropped. That's on a four-core
> laptop with no graphics card.
>
> Worst case — every camera pointing at constant motion, so that cheap first
> check never filters anything — it's two. I'd quote both numbers.

## "How accurate is it?"

**Be honest. This is the real gap. Don't dress it up.**

> I haven't measured that yet, and I'd rather tell you that than give you a
> number I can't back up.
>
> What I do have is tests for the individual parts — that someone keeps the same
> identity when they walk behind a pillar, that the alert doesn't flicker, that
> the geometry refuses to answer rather than guessing when it can't. And I've
> tested it on video where I know what should and shouldn't fire.
>
> But a proper precision-and-recall figure against a public dataset is the next
> piece of work, and until I've done it I don't have one.

**Why this is a good answer:** knowing what you haven't measured is the same
skill as measuring. Bluffing gets caught in one follow-up.

## "Why did you write rules instead of using deep learning for the decisions?"

> Four reasons, and they're all about it being something someone would actually
> install.
>
> **It can explain itself.** My alerts say "rapid approach, closing at three
> metres per second, gap now one metre". A neural network says "violence: 0.84".
> The first is something a guard can act on and someone can review afterwards.
> The second is a number you can't argue with or learn from.
>
> **It can be adjusted per site.** A loading bay isn't a hospital corridor. With
> rules I change one number. With a black box I'd have to retrain it, and I don't
> have that site's data.
>
> **The available training data doesn't match.** The public datasets are mostly
> phone videos of staged fights. A ceiling camera looking down a corridor is a
> completely different kind of picture.
>
> **I can test it.** I can make a fake person that moves at exactly four metres
> per second and check the rule fires. You can't do that with a neural network.
>
> I'd say this is the baseline, not the ceiling. A learned model is a reasonable
> next step — but it should have to beat this to earn its place.

## "Isn't this just surveillance?"

*Ask them nothing, answer directly. It comes up more than people expect.*

> Fair question, and it shaped how I built it.
>
> **Nothing leaves the building.** All the analysis happens on a box on site.
> There's no cloud account and no company employee who can watch the feeds.
>
> **There's no identity.** No face recognition, and no recognising the same
> person on a different camera. It follows anonymous shapes within one camera's
> view and forgets them when they leave. It genuinely cannot tell you who
> somebody is.
>
> **It never decides anything about a person.** It says "a human should look at
> this camera now". A person makes every actual judgement.

## "Could this replace security guards?"

> No, and I'd be sceptical of anyone saying it could. It makes one guard useful
> across sixteen cameras instead of two. It's an attention aid.

## "What would you do differently?"

*Never say "nothing". Have two real answers.*

> **I'd build the measuring tool first.** I built the system and then started
> thinking about how to tell whether it was any good. Every decision I made
> before that was based on judgement rather than evidence.
>
> **The fall detection is the weakest part.** A single camera can't really see
> depth, so I estimate how far someone dropped using their own height as a
> ruler. It's approximate. That's why the fall rule also requires the body to go
> horizontal and then stay still — I don't trust the drop measurement on its own.

## "How would you scale it to a hundred cameras?"

> First I'd say what breaks: the video decoding, not the AI. Decoding grows
> directly with camera count, while the AI cost grows more slowly because of that
> cheap first check.
>
> Then three things in order. Move decoding onto the graphics chip — my code
> already keeps that in one file. Then split across several machines, which works
> because cameras don't share anything. Then measure again, rather than assume
> the bottleneck moved where I expect.

## "Did you build this yourself?"

*This gets asked indirectly more than directly. The answer is your bug stories.*

> Yes, solo. The clearest way to show that is probably the mistakes — I can tell
> you about four bugs I found and what caused each one, and there's a written
> record of every design decision including the ones I got wrong and reversed.

---

# PART 4 — The four bug stories

These are worth more than the features. They show you measure, you doubt
yourself, and you fix causes rather than symptoms. Pick whichever fits the
conversation.

## 1. The bug that never crashed

> My tests caught a sign error in the geometry. When a point was beyond the
> horizon, a division flipped its sign and folded it back into the valid range.
> So instead of saying "I can't work that out", it returned a confident,
> sensible-looking, completely wrong position.
>
> Nothing crashed, nothing logged an error. That's the shape of most real bugs in
> this kind of code, and it's why I now have tests that check the system *refuses
> to answer* rather than guessing.

## 2. The stage that was nine times slower than I thought

> The whole efficiency argument depends on that first cheap check being nearly
> free. I estimated it at 0.2 milliseconds. I measured 1.8.
>
> I put timers inside it and found the cause: it was shrinking the picture first
> and converting to black and white second, so the expensive shrinking was
> happening on all three colour channels and then two got thrown away. I swapped
> the order — 1.8 down to 0.83.
>
> The lesson wasn't about colour channels. It was that my estimate was wrong by
> nine times and I'd have shipped it if I hadn't checked.

## 3. The benchmark that lied to me

> I tested different threading settings and one came out 34% faster. I nearly
> took it.
>
> Then I tested it across the full range of camera counts instead of just the
> point where it looked best — and with one or two cameras it was nearly six
> times *worse* on response time. I'd optimised for the overloaded case and
> wrecked the normal one.
>
> I kept the original setting and wrote up why. The lesson is about testing, not
> threading: one measurement gave me a confident, wrong answer.

## 4. The clip that stopped before the event

*Use this one if you can only use one. It's the most human.*

> I set up the phone alerts, sent myself a test, and watched the video — and it
> showed two people walking normally and then just stopped, right as the
> interesting part began. The clip ended at the exact moment the alert fired.
>
> Two separate causes. I had a setting for "record a few seconds after the
> trigger" that I'd documented and never actually implemented. And the buffer
> holding the video was trimming itself in the wrong direction, turning fourteen
> seconds of footage into under four.
>
> What makes it worth mentioning is that **neither one broke anything.** A short
> clip is still a valid video file. Nothing in the system could tell it was
> wrong — it needed a person to watch it and say "that's not the bit I wanted".
> Tests and metrics don't catch everything.

---

# PART 5 — The demo, in order

Two minutes. Practise the order.

**1. Your own webcam, live.** Box around you, your speed in metres per second
updating as you move. This lands because it's obviously live and obviously
yours.

**2. The "walking" video.** Point at the score sitting near zero.
> "This is the boring case, and it's the one most projects get wrong. Nothing
> happens, so nothing should fire."

**3. The "approach" video.** The alert fires and reads
`rapid approach — closing at 1.6 m/s, gap now 4.7 m`.
> "Notice it tells me the actual measurement, not just a confidence score."

**4. The "hug" video.** *Finish here.*
> "Two people running at each other and hugging. It looks alarming — and an
> earlier version of mine did alert on it. But it's daytime, there are eighteen
> other people around, and nobody goes to the ground. So it stays quiet.
> Knowing when *not* to fire was most of the work."

Ending on something that deliberately does nothing is memorable, because it's
the opposite of what a demo usually shows.

---

# PART 6 — Things to memorise

## Numbers

| | |
|---|---|
| Cameras supported | **4** normally, **2** worst case |
| Response time | about **200 ms** worst case |
| Time to detect a person | **55 ms** |
| Time for the cheap first check | **0.4 ms** — 126× cheaper |
| Frames rejected by that check | **95%** |
| Audio cost | **0.3%** of one core per camera |
| Video kept in memory | about **1 MB** per camera, not 675 MB |
| Tests | **70**, all passing |
| Hardware | 4-core laptop, 15 watts, **no graphics card** |

## One-line explanations

| Term | What to say |
|---|---|
| The cheap-check idea | "Airport security — everyone through the metal detector, almost nobody gets the full search" |
| Dropping frames under load | "Notes in a fast lecture — skip a sentence, stay current" |
| Two thresholds | "A thermostat, so it doesn't click on and off" |
| Pixels to metres | "Flattening a tilted view of the floor into a floor plan" |
| Following people | "Invisible name tags that stay attached" |
| Best overall matching | "Pick the best overall pairing, not the best-looking single pair — otherwise two people swap identities when they cross" |
| Combining clues | "A detective stacking evidence" |
| The clip buffer | "A dashcam — already recording when the crash happens" |
| Body landmarks | "Finding 17 points on the body, so you can tell a fall from a crouch" |
| Why not averages | "One frame taking two seconds hides in an average. I report the worst 1%." |

---

# PART 7 — How to study this

**Day 1.** Read Part 1 and say the three-minute script out loud five times. Not
memorised — just until the order is natural.

**Day 2.** Read Part 2. For each of the seven steps, close the document and
explain it out loud using the analogy. If you get stuck on one, re-read only
that one.

**Day 3.** Read Part 3. Cover the answers and try each question cold. The two
that matter most are "what happens when it can't keep up" and "how accurate is
it".

**Day 4.** Learn the four bug stories in Part 4. Pick your favourite two and be
able to tell them in under a minute each.

**Day 5.** Run the demo yourself three times in the order in Part 5, out loud,
as if someone's watching. Then memorise the numbers in Part 6.

**Before the interview.** Run `./build/bin/argus_tests` so you know it's green,
run the webcam demo once so you know it works, and re-read Part 6.

---

## The single best thing you can do in the interview

**Say the weakness before they ask.**

> "The gap in this is that I haven't done a proper accuracy evaluation yet. I can
> show you it working and I can tell you the speed numbers because I measured
> those — but I can't give you a precision figure, and I didn't want to invent
> one."

Nothing else you can say will build as much trust as quickly. It tells them you
know the difference between what you've proven and what you've assumed, and that
is the whole job.
