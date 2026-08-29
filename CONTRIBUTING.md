# Contributing to Zamphenom

Thanks for your interest in Zamphenom. This is a solo reverse-engineering project, currently
maintained by a single lead maintainer ([@andrezaiats](https://github.com/andrezaiats)) who makes
the final call on scope, architecture, and what gets merged. Outside contributions, testing, and
ideas are genuinely welcome — this note just sets expectations up front so nobody is surprised.

Chat/questions: [Discord](https://discord.gg/T4gN9Yrxw). Bugs and code go through GitHub issues
and PRs as described below.

## Ways to help

- **Test on real hardware.** If you own a Kemper Profiler, A/B comparisons between the real unit
  and Zamphenom's output (same rig, same input) are the single most valuable thing you can
  contribute right now — see "Current Status" in the [README](README.md) for what's still
  unvalidated (most stomp/effect types, cabinet simulation).
- **Report bugs.** Open a GitHub issue. Include: your OS/DAW, the rig you loaded (name is enough,
  you don't need to attach the file), what you expected vs. what you heard, and a short audio
  clip if the issue is about tone/artifacts rather than a crash.
- **Platform builds.** Windows and macOS VST3 builds are not yet set up — help getting the build
  working cross-platform (see "Building" in the README) is welcome.
- **Code.** Bug fixes and stomp/effect validation work are the most useful category right now.
  For anything larger (architecture changes, new subsystems), open an issue to discuss the
  approach before investing time in a PR — it avoids wasted work if the direction doesn't fit.

## Known gap: DSP segment extraction from a firmware update file

Zamphenom is BYOF (Bring Your Own Firmware), but the repo currently only gets you partway there:
`tools/kaos_decode.py`/`kaos_unpack.py` decode a Kemper firmware update file down to its ARM
image, and `tools/extract_dsp_bootstrap.py` pulls two small boot-stage loaders out of that image
— see the README's "Bring Your Own Firmware" section for exactly what these do and don't cover.
**Deriving the actual 18 DSP segment files a real Profiler runs is not implemented here.**

This is a known, open gap, not an oversight. It's a nontrivial reverse-engineering problem in its
own right, and closing it is **not something the maintainer is committing to build or support on
any timeline**. `dsp_segments/1421/MANIFEST.md5` exists so that however you end up with a set of
segments, you can verify it's the right one. If you make progress here and want to contribute it
back, open an issue first — there are real legal-risk tradeoffs involved (see the README's Legal
section) that need to be thought through before anything in this area gets merged.

## Pull requests

- Fork, branch, PR against `main`. Small, focused PRs are much easier to review than large ones.
- By submitting a PR you agree your contribution is licensed under the project's GPLv3 license
  (see [LICENSE](LICENSE)) — no separate CLA.
- Match the existing C++17 style in the codebase. Don't add `-ffast-math` or anything else that
  breaks the fixed-point bit-exactness the DSP56720 emulation depends on.
- If your change affects audio output, say how you verified it (A/B against real hardware,
  listening test, etc.) — "it compiles" isn't enough for anything touching the signal path.

## Code of conduct

Be respectful. This is a hobby project built and maintained in spare time — assume good faith,
and remember the maintainer isn't obligated to accept every PR or implement every request.
