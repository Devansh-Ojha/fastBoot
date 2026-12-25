#include "fastboot/profiler.hpp"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <string>
#include <vector>

#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

namespace {
using Clock = std::chrono::steady_clock;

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
      << "Profiles repeated process startup and writes PREFIX.json and PREFIX.csv.\n";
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
  while (waitpid(pid, &status, 0) < 0) {}
  if (WIFEXITED(status)) return WEXITSTATUS(status);
  if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
  return 127;
}

int doctor() {
  const bool linux = std::filesystem::exists("/proc/sys/kernel/osrelease");
  const bool kvm = std::filesystem::exists("/dev/kvm");
  std::cout << "FastBoot host check\n"
            << "  platform: " << (linux ? "Linux" : "non-Linux") << '\n'
            << "  /dev/kvm: " << (kvm ? "available" : "not available") << '\n'
            << "  Firecracker: ";
  const int found = std::system("command -v firecracker >/dev/null 2>&1");
  std::cout << (found == 0 ? "found on PATH\n" : "not found on PATH\n");
  if (!linux) std::cout << "  note: VM launch features require a Linux host with KVM.\n";
  if (linux && !kvm) std::cout << "  note: grant this user access to /dev/kvm to run microVMs.\n";
  return linux && kvm ? 0 : 2;
}

int profile(int argc, char** argv) {
  std::size_t runs = 1;
  std::string prefix = "fastboot-profile";
  int delimiter = -1;
  for (int i = 2; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--") { delimiter = i; break; }
    if ((arg == "--runs" || arg == "--out") && i + 1 < argc) {
      const std::string value = argv[++i];
      if (arg == "--out") prefix = value;
      else {
        try { runs = std::stoull(value); } catch (...) { runs = 0; }
      }
    } else {
      std::cerr << "Unknown or incomplete option: " << arg << '\n';
      return 2;
    }
  }
  if (delimiter < 0 || delimiter + 1 >= argc || runs == 0 || runs > 100000) {
    usage(std::cerr);
    return 2;
  }
  std::vector<std::string> command;
  for (int i = delimiter + 1; i < argc; ++i) command.emplace_back(argv[i]);
  std::vector<fastboot::RunSample> samples;
  samples.reserve(runs);
  for (std::size_t i = 0; i < runs; ++i) {
    const auto start = Clock::now();
    const int code = run_child(command);
    const auto end = Clock::now();
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count();
    samples.push_back({static_cast<std::uint64_t>(ns), code});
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
       << "  \"clock\": \"steady_clock\",\n  \"command\": [";
  for (std::size_t i = 0; i < command.size(); ++i)
    json << (i ? ", " : "") << '"' << json_escape(command[i]) << '"';
  json << "],\n  \"runs\": [\n";
  for (std::size_t i = 0; i < samples.size(); ++i)
    json << "    {\"duration_ns\": " << samples[i].duration_ns << ", \"exit_code\": "
         << samples[i].exit_code << "}" << (i + 1 == samples.size() ? "\n" : ",\n");
  json << "  ],\n  \"summary_ns\": {\"min\": " << stats.min_ns << ", \"mean\": "
       << std::fixed << std::setprecision(0) << stats.mean_ns << ", \"p50\": " << stats.p50_ns
       << ", \"p90\": " << stats.p90_ns << ", \"p99\": " << stats.p99_ns
       << ", \"max\": " << stats.max_ns << "}\n}\n";
  std::cout << "Wrote " << prefix << ".json and " << prefix << ".csv\n"
            << "p50=" << stats.p50_ns << " ns p90=" << stats.p90_ns
            << " ns p99=" << stats.p99_ns << " ns\n";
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
  std::cerr << "Unknown subcommand: " << subcommand << '\n';
  usage(std::cerr);
  return 2;
}
