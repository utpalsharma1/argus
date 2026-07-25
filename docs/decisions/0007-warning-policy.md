# ADR-0007: Warning policy

**Status:** accepted
**Date:** 2026-07-25

## Context

The initial build used a maximal warning set including `-Wconversion`,
`-Wsign-conversion` and `-Wold-style-cast`.

## Decision

Enable `-Wall -Wextra -Wpedantic -Wshadow -Wnon-virtual-dtor -Wcast-align
-Wunused -Woverloaded-virtual -Wdouble-promotion -Wnull-dereference -Wformat=2`.

Do **not** enable `-Wconversion`, `-Wsign-conversion`, or `-Wold-style-cast`.

Mark OpenCV and FFmpeg include directories as `SYSTEM`.

## Reasoning

Argus talks to three large C and C-style APIs. Their headers are full of
C-style casts and implicit narrowing, much of it inside macros that expand into
*our* translation units:

```c
#define AV_NOPTS_VALUE ((int64_t)UINT64_C(0x8000000000000000))
```

With `-Wold-style-cast`, every use of `AV_NOPTS_VALUE` warns, and there is no
way to fix it short of not using FFmpeg. `-Wconversion` produces similar volume
from OpenCV's `int`/`float`/`size_t` interplay.

**The failure mode this avoids is social, not technical.** A build that prints
three thousand unfixable warnings is a build where nobody reads warnings. The
first genuine one — a real narrowing bug in our own code — scrolls past
unnoticed. A smaller warning set that stays at zero is worth more than a larger
one that is permanently ignored.

Marking third-party includes as `SYSTEM` suppresses warnings originating inside
those headers, which recovers part of the benefit without the noise.

## What is retained

`-Wshadow` in particular is kept, because shadowed variables are a genuine
source of bugs in code that mixes similarly-named locals and members — which
this codebase does throughout the tracker and pipeline.

## Consequences

- Some implicit conversions go unflagged; explicit `static_cast` is used
  deliberately at every boundary that matters, as a convention rather than a
  compiler-enforced rule
- The build stays at zero warnings, so a new warning is a signal
- If Argus ever dropped to a single C dependency, revisiting this would be worth
  it
