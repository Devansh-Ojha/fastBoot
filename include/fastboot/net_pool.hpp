#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace fastboot {

struct NetSlot {
  std::string device_name;
  std::string guest_mac;
};

struct NetPoolConfig {
  std::string bridge_name;
  std::size_t low_watermark{2};
  std::size_t high_watermark{8};
  std::size_t refill_threads{1};
};

struct NetPoolStats {
  std::size_t free_slots{};
  std::size_t in_use{};
  std::uint64_t claims{};
  std::uint64_t misses{};
  std::uint64_t created{};
};

class NetPool {
 public:
  explicit NetPool(NetPoolConfig config);
  ~NetPool();
  NetPool(const NetPool&) = delete;
  NetPool& operator=(const NetPool&) = delete;

  NetSlot Claim(std::chrono::milliseconds timeout);
  void Release(const NetSlot& slot);
  NetPoolStats Stats() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace fastboot
