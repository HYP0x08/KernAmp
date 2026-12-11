# KernAmp optimisation and interface plan (2026-12-11)

Follows docs/REVIEW_PLAN.md step 3 and the DCI playbook rules it adopts (dci-core PLUGIN_REVIEW_PLAYBOOK.md):
every change is measured (callgrind instruction counts on the same render, before and after), nulled (bit-identical
output on the identity-gate rig set), and kept only if it gains. A change that does not gain is reverted and logged
under "Not taken". Firmware never goes to GitHub: every run below happens on a machine that has the owner's kaos.bin.

Owner goal (2026-12-11): 10-15 % off total CPU if realistic, from small wins that add up; a more efficient plug-in
interface for software use. The 10-15 % figure is unmeasured; the profile below says where it could come from.

## Where the CPU goes (author's profile, 2026-11-20, after the DO-loop fix)
| Share | Where | Status |
|---|---|---|
| ~25 % | Cabinet FIR loop (P:$2CD8, 510 taps per output sample) | already in registers; an exact-integer kernel is the next step |
| ~17 % | `KemperCore::renderBlock` loop itself | per-block checks: first change below |
| ~15 % | Peripheral emulation (ESAI clock, interrupts) | in the vendored engine; second phase |

## Done here, without firmware (nothing sent to the Mac or the PC)
1. Engine unit tests (`dsp56kTestRunner`, Linux x86-64, Release): baseline passes (10.8 s).
2. `renderBlock`: the JITINTERP / JITFIXDO bisect-switch checks are decided once per call. When neither switch is set
   (always, in the plug-in) the JIT branch no longer reads the program counter or tests two ranges on every block.
   Branch `perf/render-block-jit-dispatch`. Equivalent by construction (both conditions are false when the switches are
   unset; the config is read only in the constructor). `kempercore` compiles; unit tests unaffected (engine untouched).
   **Not yet measured and not yet nulled**: needs the owner's firmware.

## To run on the PC (callgrind) and the M5 (timing), once the owner says go
Baseline first, on the commit before the change, then the same on the branch:
- `dsp56kTestRunner`, `resampler_test`, `rm_net_test` (no firmware).
- `dsp_bench` and `multi_e2e` with the owner's segment files and rigs: 6505 #2, init, ENGL Morse Lead, SLO100,
  a 14.2.1 Crunch; 44.1 / 48 / 96 kHz. Output hashes must match (identity gate: bit-identical, or a declared change).
- callgrind instruction count of the same render, before and after, per function (`callgrind_annotate --tree=caller`).
- Keep the change only if the count drops. Log it either way in the CHANGELOG with the numbers.

## Next measured candidates (in order of expected worth)
1. **Cabinet FIR kernel** (about 25 %): exact integer multiply-accumulate with an overflow guard, falling back to the
   current loop. Numerical / audio-thread work: CHAT_PROTOCOL section 5 puts it on a stronger model (Opus or Fable).
2. **Remaining `renderBlock` checks** (about 17 %): the SPINSKIP PC scan, the `shiRxCount` reads (up to three per
   pass), the post-exec hook test. Each one separately measured; the order of the reads must not change behaviour.
3. **JIT invalidation on X/Y writes into compiled code** (REVIEW_PLAN 3c): then `jitAfterFrame = 8000` can go and the
   first 8000 frames run compiled. Correctness first (6505 #2 differs from the interpreter by about -43 dB on rig load).
4. **Peripheral emulation** (about 15 %): ESAI clock and interrupt paths in `engine/dsp56300`.
5. **Plug-in side**: `UpdateStatusText` rebuilds its string every idle tick (small allocations, not a real cost);
   cache it only if a profile shows it.
Already cheap, nothing to take: the lock-free rings between the interface and the audio thread; redraws happen only
on change.

## Interface for software (proposals for the owner; nothing built)
The Rack layout mirrors a hardware unit: select a module, then turn a shared knob. Software can do the same job directly.
- **Search first**: one search box over rigs, amps and cabinets, with Recent and Favourites on top (the library view
  already goes this way).
- **Direct editing**: click or type a value on any control; no select-then-turn step.
- **One screen**: the signal chain and the selected module's controls visible together.
- **Chain by drag**: reorder, bypass and swap modules by dragging.
- **Compare and undo**: a visible before / after toggle and an undo history.
The DCI DESIGN_GUIDE.md covers DCI and TUS plug-ins; KernAmp is a fork that is contributed back upstream, so the guide
is a reference here, not a rule.
