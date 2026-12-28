// The analog guitar input of the Profiler, in front of the emulated ADC (2026-12-28).
//
// Why: a user compared KernAmp with a Profiler Player (same rig, the DI recorded over the Player's USB): "everything is
// great BUT the input is about 11-12 dB lower on KernAmp". Until then the host sample went to the ADC slot unchanged
// (host full scale = ADC full scale), but the converters do not see the guitar like that. The firmware sends the
// guitar input to its USB / S/PDIF DI outputs through a first-order shelf: -12.04 dB (x 1/4) at low frequencies, falling
// to -19.9 dB at the top (the same for the MK1 / MK2 / Stage / Player hardware models, OS 14.2.1 and 14.2.2, input -50 to
// -10 dBFS; the fit below is within 0.0002 dB from 230 Hz to 21.6 kHz). That only makes sense as the
// counterpart of an analog treble boost in front of the converters (pre-emphasis; the circuit itself was not seen), and a DI
// recorded from the device is flat because of it. Fed straight into the ADC slot, a flat DI came out 12 dB too low in the
// bass and 20 dB too low in the treble: less drive, and duller. This class is the missing analog part: the inverse shelf.
//
// Reference: a DI recorded over the device's USB / S/PDIF with Clean Sens at 0 dB. The recorded DI follows the rig's Clean
// Sens 1:1 (a rig with Clean Sens -4.7 dB records a DI 4.7 dB lower), the amp's drive does not; the DI's own level is
// all we get, so such a recording needs the opposite correction in the host.
//
// Checked against the firmware's own reamp input (which takes a recorded DI back digitally): research/di_level_probe,
// numbers in AGENTS.md.
#pragma once
#include <cstdint>

namespace kernamp {

class InputStage
{
public:
  // the shelf at 44.1 kHz (the DSP rate): firmware H(z) = g (1 - kZero z^-1) / (1 - kPole z^-1), 1/4 at DC
  static constexpr double kPole = 0.840283;   // 1221 Hz
  static constexpr double kZero = 0.647044;   // 3056 Hz
  static constexpr double kInvGain = 4.0 * (1.0 - kZero) / (1.0 - kPole);   // 1 / g

  void Reset() { mX = mY = 0.0; }

  // One host sample at 44.1 kHz -> the DSP input word. 24-bit full scale = the high-gain ADC slot's full scale; the result
  // may be up to 24 dB louder, which KemperCore clips for that slot only (the low-gain slot has the headroom, like the
  // device's second ADC). A NaN is silence and does not stay in the filter.
  int32_t Process(double x)
  {
    if (x != x) x = 0.0;
    x = x > kMaxIn ? kMaxIn : x < -kMaxIn ? -kMaxIn : x;
    const double y = kInvGain * (x - kPole * mX) + kZero * mY;
    mX = x;
    mY = y > -1e-15 && y < 1e-15 ? 0.0 : y;   // no denormals after the guitar stops
    const double v = y * 8388608.0;
    return (int32_t)(v > kMaxWord ? kMaxWord : v < -kMaxWord ? -kMaxWord : v);
  }

private:
  static constexpr double kMaxIn = 16.0;             // +24 dBFS: a float host may go past full scale, inf must not get in
  static constexpr double kMaxWord = 134217727.0;    // 2^27 - 1 = 24-bit full scale + 24 dB
  double mX = 0.0, mY = 0.0;
};

}  // namespace kernamp
