#pragma once

#include "model.hpp"

namespace lots {

int run_tui(const Config& cfg);
void print_snapshot(const DumpSnapshot& dump, const History* hist = nullptr);

}  // namespace lots
