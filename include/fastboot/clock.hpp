#pragma once

#include <chrono>
#include <cstdint>
#include <ctime>

namespace fastboot {

inline std::uint64_t monotonic_ns() {
#if defined(CLOCK_MONOTONIC_RAW)
  timespec time{};
  if (clock_gettime(CLOCK_MONOTONIC_RAW, &time) == 0)
    return static_cast<std::uint64_t>(time.tv_sec) * 1000000000ULL + static_cast<std::uint64_t>(time.tv_nsec);
#endif
  return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count());
}

inline constexpr const char* clock_name() {
#if defined(CLOCK_MONOTONIC_RAW)
  return "CLOCK_MONOTONIC_RAW";
#else
  return "steady_clock";
#endif
}

}  // namespace fastboot
