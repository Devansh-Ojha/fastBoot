#pragma once

#include <algorithm>
#include <cmath>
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
  std::uint64_t median_ci95_low_ns{};
  std::uint64_t median_ci95_high_ns{};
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
  const auto center = static_cast<double>(durations.size() - 1) / 2.0;
  const auto radius = durations.size() < 30 ? center : 0.98 * std::sqrt(static_cast<double>(durations.size()));
  const auto lower = static_cast<std::size_t>(std::max(0.0, std::floor(center - radius)));
  const auto upper = static_cast<std::size_t>(std::min(static_cast<double>(durations.size() - 1), std::ceil(center + radius)));
  return {durations.front(), durations.back(), static_cast<double>(total / durations.size()),
          percentile(durations, 50), percentile(durations, 90), percentile(durations, 99),
          durations[lower], durations[upper]};
}

}  // namespace fastboot
