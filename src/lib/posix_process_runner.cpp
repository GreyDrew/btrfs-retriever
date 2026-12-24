/**
 * @file posix_process_runner.cpp
 * @brief POSIX implementation of CommandRunner and SystemProcessRunner.
 */

#include <bfr/process_runner.hpp>

#ifndef _WIN32

#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <string>
#include <vector>

namespace bfr {
namespace {

std::string quote_for_log(const std::string& s) {
  if (s.find_first_of(" \t\"'") == std::string::npos) return s;
  std::string out = "\"";
  for (char c : s) {
    if (c == '"' || c == '\\') out += '\\';
    out += c;
  }
  out += '"';
  return out;
}

std::string join_command(const std::vector<std::string>& argv) {
  std::string out;
  for (std::size_t i = 0; i < argv.size(); ++i) {
    if (i) out += ' ';
    out += quote_for_log(argv[i]);
  }
  return out;
}

std::string read_fd(int fd) {
  std::string result;
  std::array<char, 4096> buffer{};
  for (;;) {
    const ssize_t n = ::read(fd, buffer.data(), buffer.size());
    if (n > 0) {
      result.append(buffer.data(), static_cast<std::size_t>(n));
      continue;
    }
    if (n == 0) break;
    if (errno == EINTR) continue;
    break;
  }
  return result;
}

}  // namespace

class PosixCommandRunner final : public CommandRunner {
 public:
  CapturedProcessResult execute(const std::string& executable,
                                const std::vector<std::string>& arguments) override {
    std::vector<std::string> argv;
    argv.push_back(executable);
    argv.insert(argv.end(), arguments.begin(), arguments.end());
    return execute(argv);
  }

  CapturedProcessResult execute(const std::vector<std::string>& argv) override {
    CapturedProcessResult result;
    result.command_line = join_command(argv);
    if (argv.empty()) {
      result.stderr_output = "empty argument vector";
      return result;
    }

    int stdout_pipe[2] = {-1, -1};
    int stderr_pipe[2] = {-1, -1};
    if (::pipe(stdout_pipe) != 0 || ::pipe(stderr_pipe) != 0) {
      result.stderr_output = "pipe() failed";
      if (stdout_pipe[0] >= 0) ::close(stdout_pipe[0]);
      if (stdout_pipe[1] >= 0) ::close(stdout_pipe[1]);
      if (stderr_pipe[0] >= 0) ::close(stderr_pipe[0]);
      if (stderr_pipe[1] >= 0) ::close(stderr_pipe[1]);
      return result;
    }

    const pid_t pid = ::fork();
    if (pid < 0) {
      ::close(stdout_pipe[0]); ::close(stdout_pipe[1]);
      ::close(stderr_pipe[0]); ::close(stderr_pipe[1]);
      result.stderr_output = "fork() failed";
      return result;
    }

    if (pid == 0) {
      ::dup2(stdout_pipe[1], STDOUT_FILENO);
      ::dup2(stderr_pipe[1], STDERR_FILENO);
      ::close(stdout_pipe[0]); ::close(stdout_pipe[1]);
      ::close(stderr_pipe[0]); ::close(stderr_pipe[1]);

      std::vector<char*> raw;
      raw.reserve(argv.size() + 1);
      for (const auto& arg : argv) raw.push_back(const_cast<char*>(arg.c_str()));
      raw.push_back(nullptr);
      ::execvp(raw[0], raw.data());
      _exit(127);
    }

    ::close(stdout_pipe[1]);
    ::close(stderr_pipe[1]);
    result.stdout_output = read_fd(stdout_pipe[0]);
    result.stderr_output = read_fd(stderr_pipe[0]);
    ::close(stdout_pipe[0]);
    ::close(stderr_pipe[0]);

    int status = 0;
    pid_t waited = -1;
    do {
      waited = ::waitpid(pid, &status, 0);
    } while (waited < 0 && errno == EINTR);

    if (waited < 0) {
      result.stderr_output += "\nwaitpid() failed";
      return result;
    }
    result.launched = true;
    if (WIFEXITED(status)) {
      result.exit_code = WEXITSTATUS(status);
    } else if (WIFSIGNALED(status)) {
      result.exit_code = 128 + WTERMSIG(status);
      result.stderr_output += "\nterminated by signal " + std::to_string(WTERMSIG(status));
    }
    return result;
  }

  std::string find_executable(const std::string& name) override {
    if (name.empty()) return {};
    if (name.find('/') != std::string::npos) return ::access(name.c_str(), X_OK) == 0 ? name : std::string();
    const char* path_env = std::getenv("PATH");
    if (!path_env) return {};
    std::stringstream ss(path_env);
    std::string dir;
    while (std::getline(ss, dir, ':')) {
      if (dir.empty()) dir = ".";
      const std::string candidate = dir + "/" + name;
      if (::access(candidate.c_str(), X_OK) == 0) return candidate;
    }
    return {};
  }
};

std::unique_ptr<CommandRunner> CommandRunner::create_default() {
  return std::make_unique<PosixCommandRunner>();
}

CommandResult SystemProcessRunner::run(const std::vector<std::string>& argv) {
  PosixCommandRunner runner;
  const auto r = runner.execute(argv);
  CommandResult out;
  out.exit_code = r.exit_code;
  out.launched = r.launched;
  if (!r.launched && !r.stderr_output.empty()) out.error = r.stderr_output;
  if (r.launched && r.exit_code == 127 && r.stderr_output.empty()) out.error = "exec failed";
  return out;
}

}  // namespace bfr

#endif