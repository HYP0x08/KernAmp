// The host-sample to DSP-word conversion (24-bit, saturating). Its own header so a test can reach it.
#pragma once
#include <cstdint>

namespace kernamp {

// 2026-12-11 (DCI playbooks, "NaN / inf at the input"): a NaN used to be cast to int32_t, which is undefined: x86-64 gives
// INT_MIN (a full-scale negative step into the firmware), arm64 gives 0. A NaN is now silence on both; +-inf saturates.
inline int32_t ToDsp24(double x, double scale = 8388608.0)
{
  double v = x * scale;
  if (v != v) return 0;
  if (v > 8388607.0) v = 8388607.0;
  if (v < -8388608.0) v = -8388608.0;
  return (int32_t)v;
}

}  // namespace kernamp
