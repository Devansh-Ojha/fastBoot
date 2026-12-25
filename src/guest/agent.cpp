#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>
#include <thread>

#include <linux/vm_sockets.h>
#include <sys/socket.h>
#include <unistd.h>

namespace {
bool send_line(int fd, const std::string& value) {
  const std::string line = value + "\n";
  std::size_t sent = 0;
  while (sent < line.size()) {
    const ssize_t count = send(fd, line.data() + sent, line.size() - sent, 0);
    if (count < 0 && errno == EINTR) continue;
    if (count <= 0) return false;
    sent += static_cast<std::size_t>(count);
  }
  return true;
}

bool connect_host(unsigned port, int timeout_ms, int* result) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  for (;;) {
    const int fd = socket(AF_VSOCK, SOCK_STREAM, 0);
    if (fd >= 0) {
      sockaddr_vm address{};
      address.svm_family = AF_VSOCK;
      address.svm_cid = VMADDR_CID_HOST;
      address.svm_port = port;
      if (connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0) {
        *result = fd;
        return true;
      }
      close(fd);
    }
    if (std::chrono::steady_clock::now() >= deadline) return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
}
}  // namespace

int main(int argc, char** argv) {
  std::string ready_file = "/run/fastboot-ready";
  std::uint64_t port = 52;
  int timeout_ms = 300000;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (i + 1 >= argc) { std::cerr << "Missing value for " << arg << '\n'; return 2; }
    const std::string value = argv[++i];
    try {
      if (arg == "--ready-file") ready_file = value;
      else if (arg == "--port") port = std::stoull(value);
      else if (arg == "--timeout-ms") timeout_ms = std::stoi(value);
      else { std::cerr << "Unknown option: " << arg << '\n'; return 2; }
    } catch (...) { std::cerr << "Invalid value for " << arg << '\n'; return 2; }
  }
  if (port == 0 || port > 0xffffffffULL || timeout_ms <= 0) {
    std::cerr << "Port and timeout must be positive\n";
    return 2;
  }
  int fd = -1;
  if (!connect_host(static_cast<unsigned>(port), timeout_ms, &fd)) {
    std::cerr << "Could not connect to FastBoot host vsock port " << port << '\n';
    return 1;
  }
  if (!send_line(fd, "agent_start")) { close(fd); return 1; }
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (!std::filesystem::exists(ready_file)) {
    if (std::chrono::steady_clock::now() >= deadline) {
      std::cerr << "Timed out waiting for ready file " << ready_file << '\n';
      close(fd);
      return 1;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  const bool sent = send_line(fd, "workload_ready");
  close(fd);
  if (!sent) { std::cerr << "Could not send workload_ready marker\n"; return 1; }
  return 0;
}
