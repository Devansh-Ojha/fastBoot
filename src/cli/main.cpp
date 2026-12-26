#include "fastboot/profiler.hpp"
#include "fastboot/firecracker.hpp"
#include "fastboot/compare.hpp"
#include "fastboot/clock.hpp"
#include "fastboot/environment.hpp"
#include "fastboot/net_pool.hpp"

#include <chrono>
#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <atomic>
#include <exception>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

namespace {
std::string json_escape(const std::string& value) {
  std::string out;
  for (unsigned char c : value) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default: if (c >= 0x20) out += static_cast<char>(c);
    }
  }
  return out;
}

void usage(std::ostream& out) {
  out << "FastBoot startup profiler\n\n"
      << "Usage:\n"
      << "  fastboot doctor\n"
      << "  fastboot prof --runs N --out PREFIX -- COMMAND [ARG ...]\n\n"
      << "  fastboot fc-prof --kernel KERNEL --rootfs ROOTFS [--runs N] [--concurrency N] [options]\n\n"
      << "  fastboot compare BASELINE.json CANDIDATE.json\n\n"
      << "  fastboot report RESULT.json\n\n"
      << "Profiles repeated process startup and writes PREFIX.json and PREFIX.csv.\n";
}

std::uint64_t parse_unsigned(const std::string& value) {
  if (value.empty() || value.front() < '0' || value.front() > '9')
    throw std::invalid_argument("expected unsigned decimal integer");
  for (char digit : value)
    if (digit < '0' || digit > '9') throw std::invalid_argument("expected unsigned decimal integer");
  std::size_t consumed = 0;
  const auto parsed = std::stoull(value, &consumed);
  if (consumed != value.size()) throw std::invalid_argument("trailing characters");
  return parsed;
}

int run_child(const std::vector<std::string>& command) {
  const pid_t pid = fork();
  if (pid < 0) { perror("fork"); return 127; }
  if (pid == 0) {
    std::vector<char*> argv;
    argv.reserve(command.size() + 1);
    for (const auto& arg : command) argv.push_back(const_cast<char*>(arg.c_str()));
    argv.push_back(nullptr);
    execvp(argv[0], argv.data());
    perror("execvp");
    _exit(127);
  }
  int status = 0;
  for (;;) {
    const pid_t waited = waitpid(pid, &status, 0);
    if (waited == pid) break;
    if (waited < 0 && errno == EINTR) continue;
    perror("waitpid");
    return 127;
  }
  if (WIFEXITED(status)) return WEXITSTATUS(status);
  if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
  return 127;
}

int doctor() {
  const auto environment = fastboot::collect_environment();
  const bool linux = environment.os == "Linux";
  const bool kvm = environment.kvm_access == "available";
  std::cout << "FastBoot host check\n"
            << "  platform: " << environment.os << ' ' << environment.machine << '\n'
            << "  kernel: " << environment.kernel_release << '\n'
            << "  CPU: " << environment.cpu_model << '\n'
            << "  /dev/kvm: " << environment.kvm_access << '\n'
            << "  Firecracker: " << environment.firecracker_version << '\n'
            << "  huge pages: " << environment.hugepages_total << " pages of "
            << environment.hugepages_size_kb << " kB\n"
            << "  nested virtualization: " << environment.nested_virtualization << '\n';
  if (!linux) std::cout << "  note: VM launch features require a Linux host with KVM.\n";
  if (linux && !kvm) std::cout << "  note: grant this user access to /dev/kvm to run microVMs.\n";
  return linux && kvm && environment.firecracker_version != "unavailable" ? 0 : 2;
}

int profile(int argc, char** argv) {
  std::size_t runs = 1;
  std::size_t warmups = 1;
  std::string prefix = "fastboot-profile";
  int delimiter = -1;
  for (int i = 2; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--") { delimiter = i; break; }
    if ((arg == "--runs" || arg == "--warmups" || arg == "--out") && i + 1 < argc) {
      const std::string value = argv[++i];
      if (arg == "--out") prefix = value;
      else {
        try {
          const auto parsed = parse_unsigned(value);
          if (arg == "--runs") runs = parsed;
          else warmups = parsed;
        } catch (...) {
          std::cerr << "Invalid value for " << arg << ": " << value << '\n';
          return 2;
        }
      }
    } else {
      std::cerr << "Unknown or incomplete option: " << arg << '\n';
      return 2;
    }
  }
  if (delimiter < 0 || delimiter + 1 >= argc || runs == 0 || runs > 100000 || warmups > 100000) {
    usage(std::cerr);
    return 2;
  }
  std::vector<std::string> command;
  for (int i = delimiter + 1; i < argc; ++i) command.emplace_back(argv[i]);
  for (std::size_t i = 0; i < warmups; ++i) {
    const int code = run_child(command);
    std::cerr << "warmup " << (i + 1) << '/' << warmups << ": exit " << code << '\n';
  }
  std::vector<fastboot::RunSample> samples;
  samples.reserve(runs);
  for (std::size_t i = 0; i < runs; ++i) {
    const auto start = fastboot::monotonic_ns();
    const int code = run_child(command);
    const auto ns = fastboot::monotonic_ns() - start;
    samples.push_back({ns, code});
    std::cerr << "run " << (i + 1) << '/' << runs << ": " << ns << " ns, exit " << code << '\n';
  }
  const auto stats = fastboot::summarize(samples);
  const std::filesystem::path base(prefix);
  if (!base.parent_path().empty()) std::filesystem::create_directories(base.parent_path());
  std::ofstream csv(prefix + ".csv");
  std::ofstream json(prefix + ".json");
  if (!csv || !json) { std::cerr << "Could not create output files for " << prefix << '\n'; return 1; }
  csv << "run,duration_ns,exit_code\n";
  for (std::size_t i = 0; i < samples.size(); ++i)
    csv << (i + 1) << ',' << samples[i].duration_ns << ',' << samples[i].exit_code << '\n';
  json << "{\n  \"schema_version\": 1,\n  \"kind\": \"process_startup_profile\",\n"
       << "  \"clock\": \"" << fastboot::clock_name() << "\",\n  \"command\": [";
  for (std::size_t i = 0; i < command.size(); ++i)
    json << (i ? ", " : "") << '"' << json_escape(command[i]) << '"';
  const auto environment = fastboot::collect_environment();
  json << "],\n  \"environment\": {\"os\": \"" << json_escape(environment.os)
       << "\", \"kernel_release\": \"" << json_escape(environment.kernel_release)
       << "\", \"machine\": \"" << json_escape(environment.machine)
       << "\", \"cpu_model\": \"" << json_escape(environment.cpu_model)
       << "\", \"kvm_access\": \"" << json_escape(environment.kvm_access)
       << "\", \"hugepages_total\": \"" << json_escape(environment.hugepages_total)
       << "\", \"hugepages_size_kb\": \"" << json_escape(environment.hugepages_size_kb)
       << "\", \"nested_virtualization\": \"" << json_escape(environment.nested_virtualization)
       << "\", \"firecracker_version\": \"" << json_escape(environment.firecracker_version)
       << "\"},\n  \"warmups_discarded\": " << warmups << ",\n  \"runs\": [\n";
  for (std::size_t i = 0; i < samples.size(); ++i)
    json << "    {\"duration_ns\": " << samples[i].duration_ns << ", \"exit_code\": "
         << samples[i].exit_code << "}" << (i + 1 == samples.size() ? "\n" : ",\n");
  json << "  ],\n  \"summary_ns\": {\"min\": " << stats.min_ns << ", \"mean\": "
       << std::fixed << std::setprecision(0) << stats.mean_ns << ", \"p50\": " << stats.p50_ns
       << ", \"p90\": " << stats.p90_ns << ", \"p99\": " << stats.p99_ns
       << ", \"median_ci95_low\": " << stats.median_ci95_low_ns
       << ", \"median_ci95_high\": " << stats.median_ci95_high_ns
       << ", \"max\": " << stats.max_ns << "}\n}\n";
  std::cout << "Wrote " << prefix << ".json and " << prefix << ".csv\n"
            << "p50=" << stats.p50_ns << " ns p90=" << stats.p90_ns
            << " ns p99=" << stats.p99_ns << " ns\n";
  return 0;
}

int firecracker_profile(int argc, char** argv) {
  fastboot::FirecrackerConfig config;
  std::size_t runs = 1;
  std::size_t warmups = 1;
  std::size_t concurrency = 1;
  std::string prefix = "fastboot-firecracker";
  std::string netpool_bridge;
  std::optional<std::size_t> netpool_low;
  std::optional<std::size_t> netpool_high;
  std::size_t netpool_refill_threads = 1;
  std::size_t netpool_low_effective = 0;
  std::size_t netpool_high_effective = 0;
  for (int i = 2; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--wait-ready") { config.wait_guest_ready = true; continue; }
    if (i + 1 >= argc) { std::cerr << "Missing value for " << arg << '\n'; return 2; }
    const std::string value = argv[++i];
    try {
      if (arg == "--kernel") config.kernel = value;
      else if (arg == "--rootfs") config.rootfs = value;
      else if (arg == "--firecracker") config.binary = value;
      else if (arg == "--boot-args") config.boot_args = value;
      else if (arg == "--ready-timeout-ms") {
        const auto timeout = parse_unsigned(value);
        if (timeout == 0 || timeout > static_cast<std::uint64_t>(std::numeric_limits<std::chrono::milliseconds::rep>::max()))
          throw std::out_of_range("ready timeout out of range");
        config.ready_timeout = std::chrono::milliseconds(timeout);
      }
      else if (arg == "--cache-state") {
        if (value == "warm") config.cold_image_cache = false;
        else if (value == "cold") config.cold_image_cache = true;
        else throw std::invalid_argument("cache state must be warm or cold");
      }
      else if (arg == "--tap-device") config.tap_device = value;
      else if (arg == "--guest-mac") config.guest_mac = value;
      else if (arg == "--netpool-bridge") netpool_bridge = value;
      else if (arg == "--netpool-low") netpool_low = static_cast<std::size_t>(parse_unsigned(value));
      else if (arg == "--netpool-high") netpool_high = static_cast<std::size_t>(parse_unsigned(value));
      else if (arg == "--netpool-refill-threads") netpool_refill_threads = static_cast<std::size_t>(parse_unsigned(value));
      else if (arg == "--out") prefix = value;
      else if (arg == "--runs") runs = static_cast<std::size_t>(parse_unsigned(value));
      else if (arg == "--warmups") warmups = static_cast<std::size_t>(parse_unsigned(value));
      else if (arg == "--concurrency") concurrency = static_cast<std::size_t>(parse_unsigned(value));
      else if (arg == "--vcpus") {
        const auto count = parse_unsigned(value);
        if (count > std::numeric_limits<std::uint32_t>::max()) throw std::out_of_range("vCPUs out of range");
        config.vcpus = static_cast<std::uint32_t>(count);
      }
      else if (arg == "--mem-mib") config.mem_mib = parse_unsigned(value);
      else { std::cerr << "Unknown option: " << arg << '\n'; return 2; }
    } catch (...) { std::cerr << "Invalid value for " << arg << ": " << value << '\n'; return 2; }
  }
  if (config.kernel.empty() || config.rootfs.empty() || runs == 0 || runs > 10000 ||
      concurrency == 0 || concurrency > 1000 || concurrency > runs || warmups > 1000 ||
      netpool_refill_threads == 0 || netpool_refill_threads > 64 ||
      (netpool_bridge.empty() && (netpool_low.has_value() || netpool_high.has_value())) ||
      (netpool_bridge.empty() && netpool_refill_threads != 1) ||
      (!netpool_bridge.empty() && (!config.tap_device.empty() || !config.guest_mac.empty())) ||
      (config.tap_device.empty() && !config.guest_mac.empty())) {
    std::cerr << "Usage: fastboot fc-prof --kernel KERNEL --rootfs ROOTFS [--runs N] [--warmups N] [--concurrency N] [--cache-state warm|cold] [--netpool-bridge BRIDGE] [--netpool-low N] [--netpool-high N] [--out PREFIX] [--vcpus N] [--mem-mib N] [--boot-args ARGS] [--firecracker PATH]\n";
    return 2;
  }
  if (access("/dev/kvm", R_OK | W_OK) != 0) {
    std::cerr << "fc-prof requires read/write access to /dev/kvm. Run 'fastboot doctor' for host details.\n";
    return 2;
  }
  std::unique_ptr<fastboot::NetPool> netpool;
  if (!netpool_bridge.empty()) {
    netpool_high_effective = netpool_high.value_or(concurrency);
    netpool_low_effective = netpool_low.value_or(std::min<std::size_t>(2, netpool_high_effective));
    try {
      netpool = std::make_unique<fastboot::NetPool>(fastboot::NetPoolConfig{
          netpool_bridge, netpool_low_effective, netpool_high_effective, netpool_refill_threads});
    } catch (const std::exception& error) {
      std::cerr << "Could not initialize NetPool: " << error.what() << '\n';
      return 1;
    }
  }
  std::vector<fastboot::FirecrackerRun> results(runs);
  try {
    auto run_one = [&]() {
      if (!netpool) return fastboot::launch_firecracker(config);
      const std::uint64_t run_origin = fastboot::monotonic_ns();
      const std::uint64_t claim_start = run_origin;
      const auto slot = netpool->Claim(std::chrono::seconds(30));
      fastboot::FirecrackerConfig run_config = config;
      run_config.tap_device = slot.device_name;
      run_config.guest_mac = slot.guest_mac;
      run_config.net_claim_ns = fastboot::monotonic_ns() - claim_start;
      fastboot::FirecrackerRun result;
      try { result = fastboot::launch_firecracker(run_config); }
      catch (...) { netpool->Release(slot); throw; }
      const auto release_start = fastboot::monotonic_ns() - run_origin;
      netpool->Release(slot);
      result.phases.push_back({"net_release", release_start, fastboot::monotonic_ns() - run_origin});
      return result;
    };
    for (std::size_t i = 0; i < warmups; ++i) {
      run_one();
      std::cerr << "warmup " << (i + 1) << '/' << warmups << " complete\n";
    }
    std::atomic<std::size_t> next{0};
    std::vector<std::exception_ptr> errors(runs);
    std::vector<std::jthread> workers;
    const std::size_t worker_count = std::min(concurrency, runs);
    workers.reserve(worker_count);
    for (std::size_t worker = 0; worker < worker_count; ++worker) {
      workers.emplace_back([&] {
        for (;;) {
          const std::size_t index = next.fetch_add(1);
          if (index >= runs) break;
          try { results[index] = run_one(); }
          catch (...) { errors[index] = std::current_exception(); }
        }
      });
    }
    for (auto& worker : workers) worker.join();
    for (std::size_t i = 0; i < runs; ++i) {
      if (errors[i]) std::rethrow_exception(errors[i]);
      std::cerr << "run " << (i + 1) << '/' << runs << ": ready=" << results[i].total_ns << " ns\n";
    }
  } catch (const std::exception& error) {
    std::cerr << "Firecracker profile failed: " << error.what() << '\n';
    return 1;
  }
  const fastboot::NetPoolStats pool_stats = netpool ? netpool->Stats() : fastboot::NetPoolStats{};
  const std::filesystem::path base(prefix);
  if (!base.parent_path().empty()) std::filesystem::create_directories(base.parent_path());
  std::ofstream csv(prefix + ".csv");
  std::ofstream json(prefix + ".json");
  if (!csv || !json) { std::cerr << "Could not create output files for " << prefix << '\n'; return 1; }
  csv << "run,phase,start_ns,end_ns,duration_ns\n";
  std::map<std::string, std::vector<fastboot::RunSample>> phase_stats;
  for (std::size_t i = 0; i < results.size(); ++i) {
    for (const auto& phase : results[i].phases) {
      csv << i + 1 << ',' << phase.name << ',' << phase.start_ns << ',' << phase.end_ns << ',' << phase.end_ns - phase.start_ns << '\n';
      phase_stats[phase.name].push_back({phase.end_ns - phase.start_ns, 0});
    }
  }
  const auto environment = fastboot::collect_environment(config.binary);
  json << "{\n  \"schema_version\": 1,\n  \"kind\": \"firecracker_cold_start\",\n"
       << "  \"ready_phase\": \"" << (config.wait_guest_ready ? "workload_ready_vsock_marker" : "instance_start_api_response") << "\",\n"
       << "  \"guest_ready_measured\": " << (config.wait_guest_ready ? "true" : "false") << ",\n"
       << "  \"environment\": {\"os\": \"" << json_escape(environment.os)
       << "\", \"kernel_release\": \"" << json_escape(environment.kernel_release)
       << "\", \"machine\": \"" << json_escape(environment.machine)
       << "\", \"cpu_model\": \"" << json_escape(environment.cpu_model)
       << "\", \"kvm_access\": \"" << json_escape(environment.kvm_access)
       << "\", \"hugepages_total\": \"" << json_escape(environment.hugepages_total)
       << "\", \"hugepages_size_kb\": \"" << json_escape(environment.hugepages_size_kb)
       << "\", \"nested_virtualization\": \"" << json_escape(environment.nested_virtualization)
       << "\", \"firecracker_version\": \"" << json_escape(environment.firecracker_version) << "\"},\n"
       << "  \"config\": {\"firecracker_binary\": \"" << json_escape(config.binary)
       << "\", \"kernel\": \"" << json_escape(config.kernel)
       << "\", \"rootfs\": \"" << json_escape(config.rootfs)
       << "\", \"boot_args\": \"" << json_escape(config.boot_args) << "\", \"vcpus\": " << config.vcpus
       << ", \"mem_mib\": " << config.mem_mib << ", \"cache_state\": \""
       << (config.cold_image_cache ? "cold_advice" : "warm") << "\", \"tap_device\": \""
       << json_escape(config.tap_device) << "\", \"guest_mac\": \"" << json_escape(config.guest_mac) << "\"},\n"
       << "  \"netpool\": {\"enabled\": " << (netpool ? "true" : "false")
       << ", \"bridge\": \"" << json_escape(netpool_bridge)
       << "\", \"low_watermark\": " << netpool_low_effective << ", \"high_watermark\": " << netpool_high_effective
       << ", \"refill_threads\": " << netpool_refill_threads
       << "\", \"created\": " << pool_stats.created << ", \"free_slots\": " << pool_stats.free_slots
       << ", \"in_use\": " << pool_stats.in_use << ", \"claims\": " << pool_stats.claims
       << ", \"misses\": " << pool_stats.misses << "},\n"
       << "  \"warmups_discarded\": " << warmups << ",\n"
       << "  \"concurrency\": " << concurrency << ",\n  \"runs\": [\n";
  for (std::size_t i = 0; i < results.size(); ++i) {
    json << "    {\"total_ns\": " << results[i].total_ns << ", \"phases\": [";
    for (std::size_t j = 0; j < results[i].phases.size(); ++j) {
      const auto& phase = results[i].phases[j];
      json << (j ? ", " : "") << "{\"name\": \"" << phase.name << "\", \"start_ns\": "
           << phase.start_ns << ", \"end_ns\": " << phase.end_ns << '}';
    }
    json << "]}" << (i + 1 == results.size() ? "\n" : ",\n");
  }
  for (const auto& result : results) phase_stats["total"].push_back({result.total_ns, 0});
  json << "  ],\n  \"summary_ns\": {\n";
  std::size_t index = 0;
  for (const auto& [name, samples] : phase_stats) {
    const auto summary = fastboot::summarize(samples);
    json << "    \"" << name << "\": {\"p50\": " << summary.p50_ns << ", \"p90\": "
         << summary.p90_ns << ", \"p99\": " << summary.p99_ns
         << ", \"median_ci95_low\": " << summary.median_ci95_low_ns
         << ", \"median_ci95_high\": " << summary.median_ci95_high_ns << "}"
         << (++index == phase_stats.size() ? "\n" : ",\n");
  }
  json << "  }\n}\n";
  std::cout << "Wrote " << prefix << ".json and " << prefix << ".csv\n";
  return 0;
}
}  // namespace

int main(int argc, char** argv) {
  if (argc < 2 || std::string(argv[1]) == "--help" || std::string(argv[1]) == "-h") {
    usage(argc < 2 ? std::cout : std::cerr);
    return argc < 2 ? 2 : 0;
  }
  const std::string subcommand = argv[1];
  if (subcommand == "doctor") return doctor();
  if (subcommand == "prof") return profile(argc, argv);
  if (subcommand == "fc-prof") return firecracker_profile(argc, argv);
  if (subcommand == "compare") {
    if (argc != 4) { usage(std::cerr); return 2; }
    return fastboot::compare_reports(argv[2], argv[3]);
  }
  if (subcommand == "report") {
    if (argc != 3) { usage(std::cerr); return 2; }
    return fastboot::show_report(argv[2]);
  }
  std::cerr << "Unknown subcommand: " << subcommand << '\n';
  usage(std::cerr);
  return 2;
}
