#pragma once

#include <string>
#include <vector>

namespace fw {

void init_console_utf8();

std::vector<std::string> command_line_args(int argc, char** argv);

} // namespace fw
