#pragma once

#include <cstdint>
#include <chrono>
#include <string>
#include <vector>

namespace fastboot {

struct PhaseSample {
  std::string name;
  std::uint64_t start_ns{};
  std::uint64_t end_ns{};
};

struct FirecrackerRun {
  std::vector<PhaseSample> phases;
  std::uint64_t total_ns{};
  bool guest_ready_measured{false};
};

struct FirecrackerConfig {
  std::string binary{"firecracker"};
  std::string kernel;
  std::string rootfs;
  std::string boot_args{"console=ttyS0 reboot=k panic=1 pci=off"};
  std::uint32_t vcpus{1};
  std::uint64_t mem_mib{128};
  bool wait_guest_ready{false};
  std::chrono::milliseconds ready_timeout{60000};
  bool cold_image_cache{false};
  std::string tap_device;
  std::string guest_mac;
  std::uint64_t net_claim_ns{};
};

FirecrackerRun launch_firecracker(const FirecrackerConfig& config);

}  // namespace fastboot
