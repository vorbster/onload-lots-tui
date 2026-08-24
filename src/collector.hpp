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

}  // namespace lots
