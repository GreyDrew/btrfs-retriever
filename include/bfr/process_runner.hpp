#pragma once

#include <bfr/extraction.hpp>

#include <memory>
#include <string>
#include <vector>

namespace bfr {

// Captured output from a process (for GUI/logging). Separate from the
// extraction ProcessRunner, which only needs an exit code.
struct CapturedProcessResult {
  int exit_code = -1;
  std::string stdout_output;
  std::string stderr_output;
  std::string command_line;
  bool launched = false;
};

class CommandRunner {
 public:
  virtual ~CommandRunner() = default;
  virtual CapturedProcessResult execute(const std::string& executable,
                                        const std::vector<std::string>& arguments) = 0;
  virtual CapturedProcessResult execute(const std::vector<std::string>& args) {
    if (args.empty()) return {-1, {}, {}, {}, false};
    return execute(args[0], std::vector<std::string>(args.begin() + 1, args.end()));
  }
  virtual std::string find_executable(const std::string& name) = 0;
  static std::unique_ptr<CommandRunner> create_default();
};

// Cross-platform implementation of the extraction ProcessRunner interface.
class SystemProcessRunner final : public ProcessRunner {
 public:
  CommandResult run(const std::vector<std::string>& argv) override;
};

}  // namespace bfr