#pragma once

#include <string>

namespace fastboot {

int compare_reports(const std::string& baseline_path, const std::string& candidate_path);
int show_report(const std::string& path);

}  // namespace fastboot
