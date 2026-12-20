#pragma once

#include <string>

void cleanup_old_binary();
int run_check_deps();
int run_version_info();
int run_self_update();
int compare_semver(const std::string& a, const std::string& b);
