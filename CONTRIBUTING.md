# Contributing to KernAmp

Thanks for your interest. KernAmp is a small project. Bug reports, test results and pull requests are welcome.
Issues and pull requests on GitHub are the place for all of it.

## Ways to help

- **A/B against a real Profiler.** This is the most valuable contribution right now. Use the same rig, the same
  DI track and the same output (main L/R) on the device and in KernAmp, and describe or measure the difference.
  Name the rig and the OS version, but do not attach the rig file itself.
- **Bug reports.** Include your OS, your DAW (or the standalone app), the host sample rate and buffer size, the
  Profiler OS version you imported, what you did, what you expected and what happened. The text on the DSP Info
  page and the status line helps. For a sound problem, a short clip of KernAmp's output is fine; a clip of the
  real device's output for comparison is even better.
- **Code.** Fixes, platform work (Linux, native Windows builds) and checks of effect types against the hardware
  are all useful. For anything large, such as a new subsystem or an engine change, open an issue first so the
  approach can be discussed before you invest the time.

## Ground rules

- **No Kemper data in the repository, issues or pull requests.** That means firmware, update files, DSP segment
  files, unpacked firmware resources, rigs, performances and recordings from the device. `.gitignore` blocks the
  usual file types; do not work around it, and do not embed such data or constants derived from it in code.
- **Producing the DSP segment files is out of scope.** KernAmp works with segment files the user supplies. Pull
  requests that derive them from an update file or a device will not be merged.
- **Bit-exactness.** Do not build with `-ffast-math` or anything else that changes fixed-point results.
- **Signal-path changes need evidence.** A passing build is not enough for anything that can change the sound.
  Say how you verified the change, for example:
  - output identical to the interpreter (`kernamp_render -int`, or the e2e tests)
  - output identical before and after the change
  - a measured difference that you can explain
  - an A/B with real hardware
- **Engine changes:** run `dsp56kTestRunner` (it needs no firmware). If you change JIT semantics, change both the
  x64 and the aarch64 backend.
- **Rig streams:** `tools/kipr2stream.py` and `vst/KernAmp/panel/Kipr.cpp` must produce byte-identical streams.
  Change both together.

[AGENTS.md](AGENTS.md) holds the detailed engineering notes: the runtime data flow, engine constants, threading
rules, known pitfalls and how each feature was verified. Read it before you touch the engine, the JIT or the
audio thread.

## Pull requests

- Branch from `master` and open the pull request against `master`. Small, focused pull requests are much easier
  to review.
- Commit messages follow [Conventional Commits](https://www.conventionalcommits.org/) (`fix(jit): ...`,
  `feat(vst): ...`, `docs: ...`).
- Match the existing C++17 style. Keep the explanatory comments: they record why things are the way they are,
  often with the measurements behind them.
- By opening a pull request you agree that your contribution is licensed under the GPLv3 (see
  [LICENSE](LICENSE)). There is no separate CLA.

## Conduct

Be respectful and assume good faith. This is a spare-time project, and not every request or pull request can be
taken up.
