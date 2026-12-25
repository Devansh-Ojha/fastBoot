#include "fastboot/environment.hpp"

#include <cerrno>
#include <cctype>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <sys/types.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>
#ifdef __APPLE__
#include <sys/sysctl.h>
#endif

namespace fastboot {
namespace {
std::string trim(std::string value) {
  const auto first = value.find_first_not_of(" \t\r\n");
  if (first == std::string::npos) return {};
  const auto last = value.find_last_not_of(" \t\r\n");
  return value.substr(first, last - first + 1);
}

std::string run_version(const std::string& binary) {
  int pipes[2];
  if (pipe(pipes) < 0) return "unavailable";
  const pid_t pid = fork();
  if (pid < 0) { close(pipes[0]); close(pipes[1]); return "unavailable"; }
  if (pid == 0) {
    close(pipes[0]);
    dup2(pipes[1], STDOUT_FILENO);
    dup2(pipes[1], STDERR_FILENO);
    close(pipes[1]);
    execlp(binary.c_str(), binary.c_str(), "--version", static_cast<char*>(nullptr));
    _exit(127);
  }
  close(pipes[1]);
  std::string output;
  char buffer[512];
  for (;;) {
    const ssize_t count = read(pipes[0], buffer, sizeof(buffer));
    if (count == 0) break;
    if (count < 0) {
      if (errno == EINTR) continue;
      break;
    }
    if (output.size() < 4096) output.append(buffer, static_cast<std::size_t>(count));
  }
  close(pipes[0]);
  int status = 0;
  while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
  if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) return "unavailable";
  output = trim(output);
  return output.empty() ? "unavailable" : output;
}

void read_hugepages(EnvironmentInfo& info) {
  std::ifstream file("/proc/meminfo");
  std::string line;
  while (std::getline(file, line)) {
    const auto colon = line.find(':');
    if (colon == std::string::npos) continue;
    const std::string key = line.substr(0, colon);
    const std::string value = trim(line.substr(colon + 1));
    if (key == "HugePages_Total") info.hugepages_total = value;
    else if (key == "Hugepagesize") info.hugepages_size_kb = value;
  }
}

std::string nested_value(const std::string& path) {
  std::ifstream file(path);
  std::string value;
  if (!file) return {};
  std::getline(file, value);
  value = trim(value);
  if (value == "Y" || value == "1") return "enabled";
  if (value == "N" || value == "0") return "disabled";
  return value;
}
}  // namespace

EnvironmentInfo collect_environment(const std::string& firecracker_binary) {
  EnvironmentInfo info;
  struct utsname host{};
  if (uname(&host) == 0) {
    info.os = host.sysname;
    info.kernel_release = host.release;
    info.machine = host.machine;
  }
  std::ifstream cpuinfo("/proc/cpuinfo");
  std::string line;
  while (std::getline(cpuinfo, line)) {
    const auto colon = line.find(':');
    if (colon == std::string::npos) continue;
    const std::string key = trim(line.substr(0, colon));
    if (key == "model name" || key == "Hardware" || key == "Processor") {
      info.cpu_model = trim(line.substr(colon + 1));
      break;
    }
  }
#ifdef __APPLE__
  if (info.cpu_model == "unknown") {
    char model[256]{};
    std::size_t length = sizeof(model);
    if (sysctlbyname("machdep.cpu.brand_string", model, &length, nullptr, 0) == 0)
      info.cpu_model = trim(model);
    else {
      length = sizeof(model);
      if (sysctlbyname("hw.model", model, &length, nullptr, 0) == 0) info.cpu_model = trim(model);
    }
  }
#endif
  if (access("/dev/kvm", F_OK) != 0) info.kvm_access = "missing";
  else if (access("/dev/kvm", R_OK | W_OK) != 0) info.kvm_access = "permission_denied";
  else info.kvm_access = "available";
  read_hugepages(info);
  info.nested_virtualization = nested_value("/sys/module/kvm_intel/parameters/nested");
  if (info.nested_virtualization.empty())
    info.nested_virtualization = nested_value("/sys/module/kvm_amd/parameters/nested");
  if (info.nested_virtualization.empty()) info.nested_virtualization = "not_reported";
  info.firecracker_version = run_version(firecracker_binary);
  return info;
}

}  // namespace fastboot
