#pragma once

#include <string>

namespace fastboot {

struct EnvironmentInfo {
  std::string os{"unknown"};
  std::string kernel_release{"unknown"};
  std::string machine{"unknown"};
  std::string cpu_model{"unknown"};
  std::string kvm_access{"unavailable"};
  std::string hugepages_total{"unknown"};
  std::string hugepages_size_kb{"unknown"};
  std::string nested_virtualization{"unknown"};
  std::string firecracker_version{"unknown"};
};

EnvironmentInfo collect_environment(const std::string& firecracker_binary = "firecracker");

}  // namespace fastboot
