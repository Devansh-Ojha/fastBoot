#include "fastboot/net_pool.hpp"

#include <atomic>
#include <cerrno>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <fcntl.h>
#include <linux/if_link.h>
#include <linux/if_tun.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <memory>
#include <mutex>
#include <net/if.h>
#include <set>
#include <stdexcept>
#include <string>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

namespace fastboot {
namespace {
std::atomic<std::uint32_t> next_tap{1};
std::atomic<std::uint32_t> next_sequence{1};

std::string mac_for(const std::string& name) {
  std::uint32_t hash = 2166136261U;
  for (unsigned char byte : name) { hash ^= byte; hash *= 16777619U; }
  char value[18]{};
  std::snprintf(value, sizeof(value), "02:fb:%02x:%02x:%02x:%02x",
                (hash >> 24) & 0xffU, (hash >> 16) & 0xffU,
                (hash >> 8) & 0xffU, hash & 0xffU);
  return value;
}

void add_attribute(nlmsghdr* header, std::size_t capacity, int type,
                   const void* data, std::size_t size) {
  const std::size_t offset = NLMSG_ALIGN(header->nlmsg_len);
  const std::size_t length = RTA_LENGTH(size);
  if (offset + RTA_ALIGN(length) > capacity) throw std::runtime_error("netlink request buffer too small");
  auto* attribute = reinterpret_cast<rtattr*>(reinterpret_cast<char*>(header) + offset);
  attribute->rta_type = static_cast<unsigned short>(type);
  attribute->rta_len = static_cast<unsigned short>(length);
  std::memcpy(RTA_DATA(attribute), data, size);
  header->nlmsg_len = static_cast<unsigned int>(offset + RTA_ALIGN(length));
}

void netlink_request(nlmsghdr* request) {
  const int fd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_ROUTE);
  if (fd < 0) throw std::runtime_error(std::string("netlink socket failed: ") + std::strerror(errno));
  sockaddr_nl kernel{};
  kernel.nl_family = AF_NETLINK;
  request->nlmsg_flags = NLM_F_REQUEST | NLM_F_ACK;
  request->nlmsg_seq = next_sequence.fetch_add(1);
  iovec vector{request, request->nlmsg_len};
  msghdr message{};
  message.msg_name = &kernel;
  message.msg_namelen = sizeof(kernel);
  message.msg_iov = &vector;
  message.msg_iovlen = 1;
  if (sendmsg(fd, &message, 0) < 0) {
    const std::string error = std::string("netlink send failed: ") + std::strerror(errno);
    close(fd);
    throw std::runtime_error(error);
  }
  alignas(nlmsghdr) char response[8192];
  for (;;) {
    const ssize_t count = recv(fd, response, sizeof(response), 0);
    if (count < 0 && errno == EINTR) continue;
    if (count < 0) {
      const std::string error = std::string("netlink receive failed: ") + std::strerror(errno);
      close(fd);
      throw std::runtime_error(error);
    }
    int remaining = static_cast<int>(count);
    for (auto* header = reinterpret_cast<nlmsghdr*>(response);
         NLMSG_OK(header, remaining);
         header = NLMSG_NEXT(header, remaining)) {
      if (header->nlmsg_seq != request->nlmsg_seq || header->nlmsg_type != NLMSG_ERROR) continue;
      const int error_code = reinterpret_cast<nlmsgerr*>(NLMSG_DATA(header))->error;
      close(fd);
      if (error_code != 0) throw std::runtime_error(std::string("netlink operation failed: ") + std::strerror(-error_code));
      return;
    }
  }
}

void configure_link(unsigned index, unsigned bridge_index) {
  struct Request {
    nlmsghdr header;
    ifinfomsg info;
    char attributes[128];
  } request{};
  request.header.nlmsg_len = NLMSG_LENGTH(sizeof(ifinfomsg));
  request.header.nlmsg_type = RTM_NEWLINK;
  request.info.ifi_family = AF_UNSPEC;
  request.info.ifi_index = static_cast<int>(index);
  request.info.ifi_flags = IFF_UP;
  request.info.ifi_change = IFF_UP;
  add_attribute(&request.header, sizeof(request), IFLA_MASTER, &bridge_index, sizeof(bridge_index));
  netlink_request(&request.header);
}

void delete_link(const std::string& name) noexcept {
  const unsigned index = if_nametoindex(name.c_str());
  if (index == 0) return;
  struct Request { nlmsghdr header; ifinfomsg info; } request{};
  request.header.nlmsg_len = NLMSG_LENGTH(sizeof(ifinfomsg));
  request.header.nlmsg_type = RTM_DELLINK;
  request.info.ifi_family = AF_UNSPEC;
  request.info.ifi_index = static_cast<int>(index);
  try { netlink_request(&request.header); } catch (...) {}
}

std::string create_tap(unsigned bridge_index) {
  const int fd = open("/dev/net/tun", O_RDWR | O_CLOEXEC);
  if (fd < 0) throw std::runtime_error(std::string("cannot open /dev/net/tun: ") + std::strerror(errno));
  std::string name;
  for (int attempt = 0; attempt < 32; ++attempt) {
    char value[IFNAMSIZ]{};
    const auto id = next_tap.fetch_add(1);
    std::snprintf(value, sizeof(value), "fb%06x%06x", static_cast<unsigned>(getpid()) & 0xffffffU, id & 0xffffffU);
    ifreq request{};
    request.ifr_flags = IFF_TAP | IFF_NO_PI;
    std::strncpy(request.ifr_name, value, IFNAMSIZ - 1);
    if (ioctl(fd, TUNSETIFF, &request) == 0) { name = request.ifr_name; break; }
    if (errno != EBUSY && errno != EEXIST) {
      const std::string error = std::string("TUNSETIFF failed: ") + std::strerror(errno);
      close(fd);
      throw std::runtime_error(error);
    }
  }
  if (name.empty()) { close(fd); throw std::runtime_error("could not allocate a unique TAP interface name"); }
  int persistent = 1;
  if (ioctl(fd, TUNSETPERSIST, persistent) < 0) {
    const std::string error = std::string("TUNSETPERSIST failed: ") + std::strerror(errno);
    close(fd);
    throw std::runtime_error(error);
  }
  close(fd);
  try { configure_link(if_nametoindex(name.c_str()), bridge_index); }
  catch (...) { delete_link(name); throw; }
  return name;
}
}  // namespace

struct NetPool::Impl {
  explicit Impl(NetPoolConfig input) : config(std::move(input)) {
    if (config.bridge_name.empty()) throw std::invalid_argument("NetPool requires an existing bridge name");
    if (config.high_watermark == 0 || config.low_watermark > config.high_watermark)
      throw std::invalid_argument("NetPool watermarks must satisfy 0 <= low <= high and high > 0");
    if (config.refill_threads == 0 || config.refill_threads > 64)
      throw std::invalid_argument("NetPool refill_threads must be between 1 and 64");
    bridge_index = if_nametoindex(config.bridge_name.c_str());
    if (bridge_index == 0) throw std::runtime_error("network bridge does not exist: " + config.bridge_name);
    try {
      for (std::size_t i = 0; i < config.low_watermark; ++i) {
        const auto name = create_tap(bridge_index);
        all.insert(name);
        available.push_back(name);
      }
      for (std::size_t i = 0; i < config.refill_threads; ++i)
        workers.emplace_back([this] { refill(); });
    } catch (...) {
      {
        std::lock_guard lock(mutex);
        stopping = true;
      }
      changed.notify_all();
      for (auto& worker : workers) if (worker.joinable()) worker.join();
      for (const auto& name : all) delete_link(name);
      throw;
    }
  }

  ~Impl() {
    {
      std::lock_guard lock(mutex);
      stopping = true;
    }
    changed.notify_all();
    for (auto& worker : workers) if (worker.joinable()) worker.join();
    for (const auto& name : all) delete_link(name);
  }

  NetPoolConfig config;
  unsigned bridge_index{};
  mutable std::mutex mutex;
  std::condition_variable changed;
  std::deque<std::string> available;
  std::set<std::string> in_use;
  std::set<std::string> all;
  std::vector<std::thread> workers;
  std::size_t building{};
  bool stopping{};
  std::string last_error;
  std::uint64_t claims{};
  std::uint64_t misses{};

  void refill() {
    for (;;) {
      {
        std::unique_lock lock(mutex);
        changed.wait(lock, [&] { return stopping || available.size() + building < config.high_watermark; });
        if (stopping) return;
        ++building;
      }
      std::string name;
      try { name = create_tap(bridge_index); }
      catch (const std::exception& error) {
        std::unique_lock lock(mutex);
        --building;
        last_error = error.what();
        changed.notify_all();
        changed.wait_for(lock, std::chrono::milliseconds(250), [&] { return stopping; });
        if (stopping) return;
        continue;
      }
      bool discard = false;
      {
        std::lock_guard lock(mutex);
        --building;
        if (!stopping && available.size() < config.high_watermark) {
          all.insert(name);
          available.push_back(name);
        } else if (stopping) {
          all.insert(name);
        } else discard = true;
        last_error.clear();
      }
      if (discard) delete_link(name);
      changed.notify_all();
    }
  }
};

NetPool::NetPool(NetPoolConfig config) : impl_(std::make_unique<Impl>(std::move(config))) {}
NetPool::~NetPool() = default;

NetSlot NetPool::Claim(std::chrono::milliseconds timeout) {
  if (timeout.count() < 0) throw std::invalid_argument("NetPool claim timeout cannot be negative");
  std::unique_lock lock(impl_->mutex);
  if (impl_->available.empty()) {
    ++impl_->misses;
    impl_->changed.notify_all();
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    if (!impl_->changed.wait_until(lock, deadline, [&] { return impl_->stopping || !impl_->available.empty(); }))
      throw std::runtime_error(impl_->last_error.empty() ? "timed out waiting for a TAP slot" :
                               "timed out waiting for a TAP slot: " + impl_->last_error);
  }
  if (impl_->stopping) throw std::runtime_error("NetPool is stopping");
  const std::string name = std::move(impl_->available.front());
  impl_->available.pop_front();
  impl_->in_use.insert(name);
  ++impl_->claims;
  impl_->changed.notify_all();
  return {name, mac_for(name)};
}

void NetPool::Release(const NetSlot& slot) {
  bool destroy = false;
  {
    std::lock_guard lock(impl_->mutex);
    if (impl_->in_use.erase(slot.device_name) != 1)
      throw std::invalid_argument("TAP slot is not currently claimed by this pool: " + slot.device_name);
    if (impl_->available.size() >= impl_->config.high_watermark) {
      impl_->all.erase(slot.device_name);
      destroy = true;
    } else {
      impl_->available.push_back(slot.device_name);
    }
  }
  if (destroy) delete_link(slot.device_name);
  impl_->changed.notify_all();
}

NetPoolStats NetPool::Stats() const {
  std::lock_guard lock(impl_->mutex);
  return {impl_->available.size(), impl_->in_use.size(), impl_->claims, impl_->misses, impl_->all.size()};
}

}  // namespace fastboot
