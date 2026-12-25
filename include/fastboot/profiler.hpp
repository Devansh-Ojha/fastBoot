#pragma once

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace fastboot {

struct RunSample {
  std::uint64_t duration_ns{};
  int exit_code{};
};

struct Summary {
  std::uint64_t min_ns{};
  std::uint64_t max_ns{};
  double mean_ns{};
  std::uint64_t p50_ns{};
  std::uint64_t p90_ns{};
  std::uint64_t p99_ns{};
};

inline std::uint64_t percentile(std::vector<std::uint64_t> values, double p) {
  if (values.empty()) return 0;
  std::sort(values.begin(), values.end());
  const auto index = static_cast<std::size_t>((p / 100.0) * (values.size() - 1));
  return values[index];
}

inline Summary summarize(const std::vector<RunSample>& samples) {
  std::vector<std::uint64_t> durations;
  durations.reserve(samples.size());
  long double total = 0;
  for (const auto& sample : samples) {
    durations.push_back(sample.duration_ns);
    total += sample.duration_ns;
  }
  std::sort(durations.begin(), durations.end());
  if (durations.empty()) return {};
  return {durations.front(), durations.back(), static_cast<double>(total / durations.size()),
          percentile(durations, 50), percentile(durations, 90), percentile(durations, 99)};
}

}  // namespace fastboot
