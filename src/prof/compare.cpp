#include "fastboot/compare.hpp"

#include "fastboot/profiler.hpp"

#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace fastboot {
namespace {
struct Json {
  enum class Kind { Null, Scalar, Array, Object } kind{Kind::Null};
  std::string scalar;
  std::vector<Json> array;
  std::map<std::string, Json> object;
};

class Parser {
 public:
  explicit Parser(std::string input) : input_(std::move(input)) {}
  Json parse() {
    Json result = value(0);
    whitespace();
    if (position_ != input_.size()) fail("trailing content");
    return result;
  }

 private:
  std::string input_;
  std::size_t position_{};

  [[noreturn]] void fail(const std::string& message) const {
    throw std::runtime_error("invalid JSON at byte " + std::to_string(position_) + ": " + message);
  }
  void whitespace() {
    while (position_ < input_.size() && (input_[position_] == ' ' || input_[position_] == '\n' ||
           input_[position_] == '\r' || input_[position_] == '\t')) ++position_;
  }
  bool take(char expected) {
    whitespace();
    if (position_ < input_.size() && input_[position_] == expected) { ++position_; return true; }
    return false;
  }
  std::string string() {
    whitespace();
    if (position_ >= input_.size() || input_[position_++] != '"') fail("expected string");
    std::string result;
    while (position_ < input_.size()) {
      const char c = input_[position_++];
      if (c == '"') return result;
      if (static_cast<unsigned char>(c) < 0x20) fail("control character in string");
      if (c != '\\') { result += c; continue; }
      if (position_ >= input_.size()) fail("incomplete escape");
      const char escaped = input_[position_++];
      switch (escaped) {
        case '"': result += '"'; break;
        case '\\': result += '\\'; break;
        case '/': result += '/'; break;
        case 'b': result += '\b'; break;
        case 'f': result += '\f'; break;
        case 'n': result += '\n'; break;
        case 'r': result += '\r'; break;
        case 't': result += '\t'; break;
        case 'u':
          if (input_.size() - position_ < 4) fail("incomplete unicode escape");
          for (int i = 0; i < 4; ++i) {
            const char h = input_[position_++];
            if (!((h >= '0' && h <= '9') || (h >= 'a' && h <= 'f') || (h >= 'A' && h <= 'F')))
              fail("invalid unicode escape");
          }
          result += '?';
          break;
        default: fail("unknown escape");
      }
    }
    fail("unterminated string");
  }
  Json value(unsigned depth) {
    if (depth > 128) fail("nesting limit exceeded");
    whitespace();
    if (position_ >= input_.size()) fail("expected value");
    if (input_[position_] == '"') {
      Json result; result.kind = Json::Kind::Scalar; result.scalar = string(); return result;
    }
    if (take('{')) {
      Json result; result.kind = Json::Kind::Object;
      if (take('}')) return result;
      do {
        const std::string key = string();
        if (!take(':')) fail("expected ':'");
        if (!result.object.emplace(key, value(depth + 1)).second) fail("duplicate object key");
      } while (take(','));
      if (!take('}')) fail("expected '}'");
      return result;
    }
    if (take('[')) {
      Json result; result.kind = Json::Kind::Array;
      if (take(']')) return result;
      do { result.array.push_back(value(depth + 1)); } while (take(','));
      if (!take(']')) fail("expected ']'");
      return result;
    }
    const std::size_t start = position_;
    while (position_ < input_.size() && input_[position_] != ',' && input_[position_] != ']' &&
           input_[position_] != '}' && input_[position_] != ' ' && input_[position_] != '\n' &&
           input_[position_] != '\r' && input_[position_] != '\t') ++position_;
    if (start == position_) fail("expected scalar");
    const std::string token = input_.substr(start, position_ - start);
    if (token != "true" && token != "false" && token != "null") {
      std::size_t digits = token[0] == '-' ? 1 : 0;
      if (digits == token.size()) fail("invalid number");
      for (; digits < token.size(); ++digits)
        if (token[digits] < '0' || token[digits] > '9') fail("expected integer result data");
    }
    Json result; result.kind = Json::Kind::Scalar; result.scalar = token; return result;
  }
};

const Json& field(const Json& object, const std::string& name) {
  if (object.kind != Json::Kind::Object) throw std::runtime_error("expected JSON object");
  const auto found = object.object.find(name);
  if (found == object.object.end()) throw std::runtime_error("missing JSON field: " + name);
  return found->second;
}

std::uint64_t number(const Json& value, const std::string& context) {
  if (value.kind != Json::Kind::Scalar || value.scalar.empty() || value.scalar[0] == '-')
    throw std::runtime_error("expected nonnegative integer for " + context);
  try {
    std::size_t consumed = 0;
    const auto parsed = std::stoull(value.scalar, &consumed);
    if (consumed != value.scalar.size()) throw std::runtime_error("invalid integer");
    return parsed;
  } catch (...) { throw std::runtime_error("invalid integer for " + context); }
}

std::string scalar(const Json& value, const std::string& context) {
  if (value.kind != Json::Kind::Scalar) throw std::runtime_error("expected scalar for " + context);
  return value.scalar;
}

struct Report {
  std::string kind;
  std::string ready_phase;
  std::vector<RunSample> total;
  std::map<std::string, std::vector<RunSample>> phases;
};

Report read_report(const std::string& path) {
  std::ifstream file(path);
  if (!file) throw std::runtime_error("could not open " + path);
  std::ostringstream content;
  content << file.rdbuf();
  const Json root = Parser(content.str()).parse();
  if (number(field(root, "schema_version"), "schema_version") != 1)
    throw std::runtime_error("unsupported schema_version in " + path);
  Report report;
  report.kind = scalar(field(root, "kind"), "kind");
  const auto ready = root.object.find("ready_phase");
  if (ready != root.object.end()) report.ready_phase = scalar(ready->second, "ready_phase");
  const Json& runs = field(root, "runs");
  if (runs.kind != Json::Kind::Array || runs.array.empty()) throw std::runtime_error("runs must be a nonempty array in " + path);
  for (const auto& run : runs.array) {
    const std::uint64_t total_ns = report.kind == "process_startup_profile"
        ? number(field(run, "duration_ns"), "duration_ns")
        : number(field(run, "total_ns"), "total_ns");
    report.total.push_back({total_ns, 0});
    if (report.kind == "firecracker_cold_start") {
      const Json& phases = field(run, "phases");
      if (phases.kind != Json::Kind::Array) throw std::runtime_error("phases must be an array");
      for (const auto& phase : phases.array) {
        const std::string name = scalar(field(phase, "name"), "phase.name");
        const auto start = number(field(phase, "start_ns"), "phase.start_ns");
        const auto end = number(field(phase, "end_ns"), "phase.end_ns");
        if (end < start) throw std::runtime_error("phase end precedes start: " + name);
        report.phases[name].push_back({end - start, 0});
      }
    } else if (report.kind != "process_startup_profile") {
      throw std::runtime_error("unsupported report kind: " + report.kind);
    }
  }
  return report;
}

void print_metric(const std::string& label, const std::vector<RunSample>& before,
                  const std::vector<RunSample>& after) {
  const Summary a = summarize(before);
  const Summary b = summarize(after);
  const double change = a.p50_ns == 0 ? 0.0 : (static_cast<double>(b.p50_ns) - a.p50_ns) * 100.0 / a.p50_ns;
  std::cout << std::left << std::setw(22) << label << std::right << std::setw(14) << a.p50_ns
            << std::setw(14) << b.p50_ns << std::setw(12) << std::fixed << std::setprecision(2)
            << change << "%\n"
            << std::left << std::setw(22) << "  p90 / p99" << std::right << std::setw(14) << a.p90_ns
            << "/" << a.p99_ns << std::setw(14) << b.p90_ns << "/" << b.p99_ns << '\n'
            << std::left << std::setw(22) << "  median 95% CI" << std::right
            << std::setw(14) << a.median_ci95_low_ns << " - " << a.median_ci95_high_ns
            << std::setw(14) << b.median_ci95_low_ns << " - " << b.median_ci95_high_ns << '\n';
}
}  // namespace

int compare_reports(const std::string& baseline_path, const std::string& candidate_path) {
  try {
    const Report baseline = read_report(baseline_path);
    const Report candidate = read_report(candidate_path);
    if (baseline.kind != candidate.kind) throw std::runtime_error("report kinds do not match");
    if (baseline.ready_phase != candidate.ready_phase)
      throw std::runtime_error("ready phases do not match; compare equivalent startup endpoints");
    std::cout << "Latency comparison (candidate change vs baseline; negative is faster)\n"
              << std::left << std::setw(22) << "metric" << std::right << std::setw(14) << "baseline p50"
              << std::setw(14) << "candidate p50" << std::setw(12) << "change" << '\n';
    print_metric("total", baseline.total, candidate.total);
    std::set<std::string> names;
    for (const auto& [name, values] : baseline.phases) { (void)values; names.insert(name); }
    for (const auto& [name, values] : candidate.phases) { (void)values; names.insert(name); }
    for (const auto& name : names) {
      const auto a = baseline.phases.find(name);
      const auto b = candidate.phases.find(name);
      if (a != baseline.phases.end() && b != candidate.phases.end()) print_metric(name, a->second, b->second);
      else std::cout << name << ": only present in one report\n";
    }
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "compare: " << error.what() << '\n';
    return 2;
  }
}

int show_report(const std::string& path) {
  try {
    const Report report = read_report(path);
    const Summary total = summarize(report.total);
    std::cout << "FastBoot result: " << report.kind << "\n"
              << "runs: " << report.total.size() << "\n"
              << std::left << std::setw(24) << "metric" << std::right << std::setw(14) << "p50 (ns)"
              << std::setw(14) << "p90 (ns)" << std::setw(14) << "p99 (ns)" << std::setw(30) << "median 95% CI (ns)" << '\n';
    auto row = [](const std::string& name, const Summary& summary) {
      std::cout << std::left << std::setw(24) << name << std::right << std::setw(14) << summary.p50_ns
                << std::setw(14) << summary.p90_ns << std::setw(14) << summary.p99_ns
                << std::setw(13) << summary.median_ci95_low_ns << " - " << summary.median_ci95_high_ns << '\n';
    };
    row("total", total);
    for (const auto& [name, samples] : report.phases) row(name, summarize(samples));
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "report: " << error.what() << '\n';
    return 2;
  }
}

}  // namespace fastboot
