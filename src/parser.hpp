#pragma once

#include "model.hpp"

#include <string>

namespace lots {

DumpSnapshot parse_lots(const std::string& text);
std::map<std::string, OptDoc> parse_docs(const std::string& text);

}  // namespace lots
