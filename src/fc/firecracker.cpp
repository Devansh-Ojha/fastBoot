#include "fastboot/firecracker.hpp"
#include "fastboot/clock.hpp"

#include <chrono>
#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <poll.h>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <signal.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#include <fcntl.h>

namespace fastboot {
namespace {
using Clock = std::chrono::steady_clock;
std::uint64_t since(std::uint64_t origin) {
  return monotonic_ns() - origin;
}

std::string json_escape(const std::string& value) {
  std::string out;
  for (unsigned char c : value) {
    if (c == '"' || c == '\\') { out += '\\'; out += static_cast<char>(c); }
    else if (c == '\n') out += "\\n";
    else if (c == '\r') out += "\\r";
    else if (c == '\t') out += "\\t";
    else if (c >= 0x20) out += static_cast<char>(c);
  }
  return out;
}

class ReadyListener {
 public:
  explicit ReadyListener(const std::string& base_path) : socket_path_(base_path + "_52") {
    fd_ = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd_ < 0) throw std::runtime_error(std::string("Could not create vsock marker socket: ") + std::strerror(errno));
    fcntl(fd_, F_SETFD, FD_CLOEXEC);
#ifdef SO_NOSIGPIPE
    const int no_sigpipe = 1;
    setsockopt(fd_, SOL_SOCKET, SO_NOSIGPIPE, &no_sigpipe, sizeof(no_sigpipe));
#endif
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    if (socket_path_.size() >= sizeof(address.sun_path)) {
      close(fd_);
      fd_ = -1;
      throw std::runtime_error("Guest marker socket path is too long");
    }
    std::memcpy(address.sun_path, socket_path_.c_str(), socket_path_.size() + 1);
    if (bind(fd_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) < 0 || listen(fd_, 4) < 0) {
      const std::string message = std::string("Could not listen for guest markers: ") + std::strerror(errno);
      close(fd_);
      fd_ = -1;
      throw std::runtime_error(message);
    }
  }
  ~ReadyListener() {
    if (fd_ >= 0) close(fd_);
    if (!socket_path_.empty()) unlink(socket_path_.c_str());
  }
  ReadyListener(const ReadyListener&) = delete;
  ReadyListener& operator=(const ReadyListener&) = delete;
  int fd() const { return fd_; }

 private:
  int fd_{-1};
  std::string socket_path_;
};

bool receive_guest_ready(ReadyListener& listener, std::uint64_t origin,
                        std::chrono::milliseconds timeout, std::uint64_t start_ns,
                        FirecrackerRun& result) {
  const auto deadline = Clock::now() + timeout;
  auto remaining_ms = [&]() {
    const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
    return static_cast<int>(std::max<std::int64_t>(0, remaining));
  };
  pollfd server{listener.fd(), POLLIN, 0};
  if (poll(&server, 1, remaining_ms()) <= 0) return false;
  const int client = accept(listener.fd(), nullptr, nullptr);
  if (client < 0) return false;
  std::string pending;
  char buffer[512];
  bool ready = false;
  while (!ready) {
    pollfd connection{client, POLLIN, 0};
    if (poll(&connection, 1, remaining_ms()) <= 0) break;
    const ssize_t count = recv(client, buffer, sizeof(buffer), 0);
    if (count <= 0) {
      if (count < 0 && errno == EINTR) continue;
      break;
    }
    pending.append(buffer, static_cast<std::size_t>(count));
    for (;;) {
      const auto newline = pending.find('\n');
      if (newline == std::string::npos) break;
      const std::string marker = pending.substr(0, newline);
      pending.erase(0, newline + 1);
      const auto marker_ns = since(origin);
      if (marker == "agent_start") {
        result.phases.push_back({"guest_agent_start", start_ns, marker_ns});
      } else if (marker == "workload_ready") {
        result.phases.push_back({"workload_ready", start_ns, marker_ns});
        result.total_ns = marker_ns;
        result.guest_ready_measured = true;
        ready = true;
        break;
      }
    }
  }
  close(client);
  return ready;
}

std::string read_response(int fd) {
  std::string response;
  char buffer[4096];
  for (;;) {
    const ssize_t n = recv(fd, buffer, sizeof(buffer), 0);
    if (n == 0) break;
    if (n < 0) {
      if (errno == EINTR) continue;
      throw std::runtime_error(std::string("Firecracker API read failed: ") + std::strerror(errno));
    }
    response.append(buffer, static_cast<std::size_t>(n));
  }
  return response;
}

void api_put(const std::string& socket_path, const std::string& endpoint,
             const std::string& body) {
  const int fd = socket(AF_UNIX, SOCK_STREAM, 0);
  if (fd < 0) throw std::runtime_error(std::string("Could not create API socket: ") + std::strerror(errno));
#ifdef SO_NOSIGPIPE
  const int no_sigpipe = 1;
  setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &no_sigpipe, sizeof(no_sigpipe));
#endif
  sockaddr_un address{};
  address.sun_family = AF_UNIX;
  if (socket_path.size() >= sizeof(address.sun_path)) {
    close(fd);
    throw std::runtime_error("Firecracker API socket path is too long");
  }
  std::memcpy(address.sun_path, socket_path.c_str(), socket_path.size() + 1);
  if (connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) < 0) {
    const std::string message = std::string("Could not connect to Firecracker API: ") + std::strerror(errno);
    close(fd);
    throw std::runtime_error(message);
  }
  const std::string request = "PUT " + endpoint + " HTTP/1.1\r\nHost: localhost\r\nContent-Type: application/json\r\nContent-Length: " +
      std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
  std::size_t sent = 0;
  while (sent < request.size()) {
    int send_flags = 0;
#ifdef MSG_NOSIGNAL
    send_flags = MSG_NOSIGNAL;
#endif
    const ssize_t n = send(fd, request.data() + sent, request.size() - sent, send_flags);
    if (n < 0) {
      if (errno == EINTR) continue;
      const std::string message = std::string("Firecracker API write failed: ") + std::strerror(errno);
      close(fd);
      throw std::runtime_error(message);
    }
    sent += static_cast<std::size_t>(n);
  }
  const std::string response = read_response(fd);
  close(fd);
  const auto line_end = response.find("\r\n");
  const std::string status_line = response.substr(0, line_end);
  if (status_line.find(" 2") == std::string::npos) {
    throw std::runtime_error("Firecracker API request " + endpoint + " failed: " + status_line +
                             (line_end == std::string::npos ? "" : " (" + response.substr(line_end + 2) + ")"));
  }
}

int wait_for_api(const std::string& socket_path, pid_t pid) {
  for (int i = 0; i < 500; ++i) {
    if (std::filesystem::exists(socket_path)) return 0;
    siginfo_t info{};
    if (waitid(P_PID, static_cast<id_t>(pid), &info, WEXITED | WNOHANG | WNOWAIT) == 0 && info.si_pid == pid)
      return info.si_code == CLD_EXITED ? info.si_status : 128;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return -1;
}

void stop_child(pid_t pid) {
  if (pid <= 0) return;
  kill(pid, SIGTERM);
  for (int i = 0; i < 100; ++i) {
    int status = 0;
    if (waitpid(pid, &status, WNOHANG) == pid) return;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  kill(pid, SIGKILL);
  while (waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {}
}

void prepare_image_cache(const std::string& path, bool cold) {
  if (!cold) return;
#if defined(__linux__) && defined(POSIX_FADV_DONTNEED)
  const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) throw std::runtime_error("Could not open image for cache advice: " + path + ": " + std::strerror(errno));
  const int advised = posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED);
  close(fd);
  if (advised != 0) throw std::runtime_error("Could not request cold image cache for " + path + ": " + std::strerror(advised));
#else
  (void)path;
  throw std::runtime_error("cold image-cache mode requires Linux posix_fadvise support");
#endif
}
}  // namespace

FirecrackerRun launch_firecracker(const FirecrackerConfig& config) {
  if (config.vcpus == 0 || config.mem_mib == 0) throw std::runtime_error("vCPUs and memory must be greater than zero");
  if (!config.tap_device.empty() && config.guest_mac.empty())
    throw std::runtime_error("a guest MAC address is required when a TAP device is configured");
  const auto kernel = std::filesystem::absolute(config.kernel).string();
  const auto rootfs = std::filesystem::absolute(config.rootfs).string();
  if (!std::filesystem::is_regular_file(kernel)) throw std::runtime_error("Kernel image does not exist: " + kernel);
  if (!std::filesystem::is_regular_file(rootfs)) throw std::runtime_error("Rootfs image does not exist: " + rootfs);
  prepare_image_cache(kernel, config.cold_image_cache);
  prepare_image_cache(rootfs, config.cold_image_cache);

  std::string pattern = (std::filesystem::temp_directory_path() / "fastboot-XXXXXX").string();
  std::vector<char> directory(pattern.begin(), pattern.end());
  directory.push_back('\0');
  if (!mkdtemp(directory.data())) throw std::runtime_error(std::string("mkdtemp failed: ") + std::strerror(errno));
  const std::string workdir(directory.data());
  const std::string socket_path = workdir + "/api.sock";
  std::unique_ptr<ReadyListener> guest_listener;
  if (config.wait_guest_ready) guest_listener = std::make_unique<ReadyListener>(workdir + "/guest-vsock");
  const std::uint64_t origin = monotonic_ns() - config.net_claim_ns;
  pid_t pid = fork();
  if (pid < 0) {
    std::filesystem::remove_all(workdir);
    throw std::runtime_error(std::string("fork failed: ") + std::strerror(errno));
  }
  if (pid == 0) {
    execlp(config.binary.c_str(), config.binary.c_str(), "--api-sock", socket_path.c_str(), static_cast<char*>(nullptr));
    _exit(127);
  }

  FirecrackerRun result;
  try {
    const int ready = wait_for_api(socket_path, pid);
    if (ready != 0) throw std::runtime_error(ready < 0 ? "Timed out waiting for Firecracker API socket" :
                                              "Firecracker exited before API startup (exit " + std::to_string(ready) + ")");
    if (config.net_claim_ns != 0) result.phases.push_back({"net_claim", 0, config.net_claim_ns});
    result.phases.push_back({"vmm_spawn", config.net_claim_ns, since(origin)});
    const auto config_start = since(origin);
    api_put(socket_path, "/machine-config", "{\"vcpu_count\":" + std::to_string(config.vcpus) +
            ",\"mem_size_mib\":" + std::to_string(config.mem_mib) + ",\"smt\":false}");
    api_put(socket_path, "/boot-source", "{\"kernel_image_path\":\"" + json_escape(kernel) + "\",\"boot_args\":\"" + json_escape(config.boot_args) + "\"}");
    api_put(socket_path, "/drives/rootfs", "{\"drive_id\":\"rootfs\",\"path_on_host\":\"" + json_escape(rootfs) +
            "\",\"is_root_device\":true,\"is_read_only\":false}");
    if (guest_listener) {
      api_put(socket_path, "/vsock", "{\"guest_cid\":3,\"uds_path\":\"" + json_escape(workdir + "/guest-vsock") + "\"}");
    }
    if (!config.tap_device.empty()) {
      api_put(socket_path, "/network-interfaces/eth0", "{\"iface_id\":\"eth0\",\"host_dev_name\":\"" +
              json_escape(config.tap_device) + "\",\"guest_mac\":\"" + json_escape(config.guest_mac) + "\"}");
    }
    result.phases.push_back({"vmm_configure", config_start, since(origin)});
    const auto start_begin = since(origin);
    api_put(socket_path, "/actions", "{\"action_type\":\"InstanceStart\"}");
    const auto instance_start_end = since(origin);
    result.phases.push_back({"instance_start", start_begin, instance_start_end});
    result.total_ns = since(origin);
    if (guest_listener) {
      if (!receive_guest_ready(*guest_listener, origin, config.ready_timeout, instance_start_end, result)) {
        throw std::runtime_error("Timed out waiting for guest workload_ready marker over vsock");
      }
    }
  } catch (...) {
    stop_child(pid);
    std::filesystem::remove_all(workdir);
    throw;
  }
  const auto teardown_start = since(origin);
  stop_child(pid);
  result.phases.push_back({"teardown", teardown_start, since(origin)});
  std::filesystem::remove_all(workdir);
  return result;
}

}  // namespace fastboot
