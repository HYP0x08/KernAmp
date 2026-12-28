// input_stage_test: the analog guitar input (InputStage.h) without firmware: stage + the firmware's shelf must be flat, the
// headroom, NaN / inf. That the shelf is the firmware's was measured with the firmware (AGENTS.md).
#include "InputStage.h"
#include "Dsp24.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdio>
#include <limits>

static int g_fail = 0;
#define CHECK(c, ...) do { if (!(c)) { ++g_fail; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

int main()
{
  using kernamp::InputStage;
  const double pi = 3.14159265358979323846;
  double worst = 0;
  for (int per : {1, 2, 3, 4, 6, 10, 16, 26, 45, 60, 80, 94})   // n * 44100 / 192 Hz
  {
    const std::complex<double> d = std::polar(1.0, -2 * pi * per / 192.0);   // z^-1
    const double shelf = 20 * std::log10(std::abs((1.0 - InputStage::kZero * d) / (1.0 - InputStage::kPole * d) / InputStage::kInvGain));
    InputStage in;
    std::complex<double> z = 0;
    for (int i = 0; i < 192 * 20; ++i)
    {
      const double w = 2 * pi * per * i / 192.0;
      const double y = in.Process(0.1 * std::sin(w)) / 8388608.0;
      if (i >= 192 * 10) z += y * std::polar(1.0, -w);
    }
    const double sum = 20 * std::log10(2 * std::abs(z) / 1920 / 0.1) + shelf;
    worst = std::max(worst, std::fabs(sum));
    CHECK(std::fabs(sum) < 0.005, "%.0f Hz: stage + firmware %.4f dB, want 0", per * 44100.0 / 192, sum);
  }
  printf("stage + firmware response: within %.4f dB of flat\n", worst);

  { // DC gain 4 (+12.04 dB), headroom past 24 bits, and the limit
    InputStage in; int32_t v = 0;
    for (int i = 0; i < 2000; ++i) v = in.Process(0.1);
    CHECK(std::abs(v - (int32_t)(0.4 * 8388608)) <= 1, "DC gain: %d", v);
    for (int i = 0; i < 2000; ++i) v = in.Process(1.0);
    CHECK(std::abs(v - 4 * 8388608) <= 1, "full scale DC must not clip here: %d", v);
    for (int i = 0; i < 2000; ++i) v = in.Process(1e30);
    CHECK(v == 134217727, "limit: %d", v);
  }
  { // NaN / inf do not stick
    InputStage in;
    CHECK(in.Process(std::numeric_limits<double>::quiet_NaN()) == 0, "NaN is silence");
    in.Process(std::numeric_limits<double>::infinity()); in.Process(-std::numeric_limits<double>::infinity());
    int32_t v = 1; for (int i = 0; i < 4000; ++i) v = in.Process(0.0);
    CHECK(v == 0, "silence after inf: %d", v);
    in.Process(0.5); in.Reset();
    CHECK(in.Process(0.0) == 0, "Reset");
  }
  printf(g_fail ? "input_stage_test: %d FAILED\n" : "input_stage_test: all passed\n", g_fail);
  return g_fail ? 1 : 0;
}
