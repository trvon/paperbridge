#pragma once
#include <string>

namespace CLI {
class App;
}

namespace paperbridge {
// A completion script for bash, fish or zsh with every command and option of the program.
[[nodiscard]] std::string completionScript(const CLI::App& app, const std::string& shell);
} // namespace paperbridge
