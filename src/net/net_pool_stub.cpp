#include "fastboot/net_pool.hpp"

#include <stdexcept>
#include <utility>

namespace fastboot {

struct NetPool::Impl {};

NetPool::NetPool(NetPoolConfig) {
  throw std::runtime_error("NetPool requires Linux TAP and rtnetlink support");
}
NetPool::~NetPool() = default;
NetSlot NetPool::Claim(std::chrono::milliseconds) { throw std::runtime_error("NetPool requires Linux"); }
void NetPool::Release(const NetSlot&) { throw std::runtime_error("NetPool requires Linux"); }
NetPoolStats NetPool::Stats() const { return {}; }

}  // namespace fastboot
