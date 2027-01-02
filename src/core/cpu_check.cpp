// SPDX-License-Identifier: GPL-3.0-or-later
// Says so when the processor lacks what the program was built for (TM_X86_V3: AVX2, BMI2, FMA), instead of dying on an illegal
// instruction. Runs before every other initialiser and is compiled for any x86-64 (src/app and src/place CMakeLists).
#include <unistd.h>

#include <cstdlib>

namespace {

[[gnu::constructor(101)]] void check_cpu() {
  __builtin_cpu_init();
  if (__builtin_cpu_supports("avx2") && __builtin_cpu_supports("bmi") && __builtin_cpu_supports("bmi2") && __builtin_cpu_supports("fma")) return;
  constexpr char text[] =
      "tracemaker: this build needs a processor with AVX2, BMI2 and FMA, and this one (or this virtual machine's) does not report them.\n"
      "Build from source with -DTM_X86_V3=OFF, or give the virtual machine the host's processor type.\n";
  [[maybe_unused]] const auto n = ::write(2, text, sizeof text - 1);
  ::_exit(1);
}

}  // namespace
