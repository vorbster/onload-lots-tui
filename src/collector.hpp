#pragma once

#include "model.hpp"

#include <string>

namespace lots {

struct CollectResult {
  std::string output;
  int status = 0;
  std::string error;
  double elapsed_ms = 0;
};

CollectResult collect_lots(const Config& cfg);
CollectResult collect_docs(const Config& cfg);

// Prompt / validate sudo so only onload_stackdump runs as root.
// Uses `sudo -n` when a password is not required; otherwise reads a
// password from the terminal (echo off) and stores it on cfg for `sudo -S`.
bool prepare_sudo(Config& cfg, std::string* err);

void wipe_secret(std::string& s);

}  // namespace lots
