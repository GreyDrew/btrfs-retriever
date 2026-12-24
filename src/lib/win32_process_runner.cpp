/**
 * @file win32_process_runner.cpp
 * @brief Windows implementation of CommandRunner and SystemProcessRunner.
 */

#include <bfr/process_runner.hpp>

#ifdef _WIN32

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdlib>
#include <string>
#include <vector>

namespace bfr {
namespace {

std::string quote_for_log(const std::string& s) {
  if (s.find_first_of(" \t\"") == std::string::npos) return s;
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

std::wstring utf8_to_wide(const std::string& str) {
  if (str.empty()) return L"";
  const int size_needed = MultiByteToWideChar(CP_UTF8, 0, str.c_str(), -1, nullptr, 0);
  if (size_needed <= 0) return L"";
  std::wstring result(static_cast<std::size_t>(size_needed - 1), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, str.c_str(), -1, &result[0], size_needed);
  return result;
}

std::string wide_to_utf8(const std::wstring& w) {
  if (w.empty()) return {};
  const int size_needed = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
  if (size_needed <= 0) return {};
  std::string result(static_cast<std::size_t>(size_needed - 1), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, &result[0], size_needed, nullptr, nullptr);
  return result;
}

std::wstring build_command_line(const std::vector<std::string>& argv) {
  std::wstring cmd;
  for (std::size_t i = 0; i < argv.size(); ++i) {
    if (i) cmd += L' ';
    cmd += L'"' + utf8_to_wide(argv[i]) + L'"';
  }
  return cmd;
}

std::string read_from_pipe(HANDLE pipe) {
  std::string result;
  char buffer[4096];
  DWORD bytes_read = 0;
  while (ReadFile(pipe, buffer, sizeof(buffer), &bytes_read, nullptr) && bytes_read > 0) {
    result.append(buffer, static_cast<std::size_t>(bytes_read));
  }
  return result;
}

}  // namespace

class Win32CommandRunner final : public CommandRunner {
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

    SECURITY_ATTRIBUTES sa;
    sa.nLength = sizeof(SECURITY_ATTRIBUTES);
    sa.bInheritHandle = TRUE;
    sa.lpSecurityDescriptor = nullptr;

    HANDLE stdout_read = nullptr, stdout_write = nullptr;
    HANDLE stderr_read = nullptr, stderr_write = nullptr;
    if (!CreatePipe(&stdout_read, &stdout_write, &sa, 0) ||
        !CreatePipe(&stderr_read, &stderr_write, &sa, 0)) {
      result.stderr_output = "CreatePipe failed";
      if (stdout_read) CloseHandle(stdout_read);
      if (stdout_write) CloseHandle(stdout_write);
      if (stderr_read) CloseHandle(stderr_read);
      if (stderr_write) CloseHandle(stderr_write);
      return result;
    }
    SetHandleInformation(stdout_read, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(stderr_read, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof(si));
    ZeroMemory(&pi, sizeof(pi));
    si.cb = sizeof(si);
    si.hStdOutput = stdout_write;
    si.hStdError = stderr_write;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.dwFlags |= STARTF_USESTDHANDLES;

    std::wstring cmd_line = build_command_line(argv);
    std::vector<wchar_t> cmd_buffer(cmd_line.begin(), cmd_line.end());
    cmd_buffer.push_back(L'\0');

    const BOOL ok = CreateProcessW(nullptr, cmd_buffer.data(), nullptr, nullptr, TRUE,
                                   CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(stdout_write);
    CloseHandle(stderr_write);

    if (!ok) {
      result.exit_code = -1;
      result.stderr_output = "CreateProcess failed with error " + std::to_string(GetLastError());
      CloseHandle(stdout_read);
      CloseHandle(stderr_read);
      return result;
    }

    result.stdout_output = read_from_pipe(stdout_read);
    result.stderr_output = read_from_pipe(stderr_read);
    CloseHandle(stdout_read);
    CloseHandle(stderr_read);

    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD exit_code = 1;
    if (GetExitCodeProcess(pi.hProcess, &exit_code)) {
      result.exit_code = static_cast<int>(exit_code);
      result.launched = true;
    } else {
      result.exit_code = -1;
      result.stderr_output += "\nGetExitCodeProcess failed";
    }
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return result;
  }

  std::string find_executable(const std::string& name) override {
    if (name.empty()) return {};
    // If it already looks like a path, check it directly.
    if (name.find('\\') != std::string::npos || name.find('/') != std::string::npos) {
      DWORD attrs = GetFileAttributesW(utf8_to_wide(name).c_str());
      return (attrs != INVALID_FILE_ATTRIBUTES) ? name : std::string();
    }
    std::wstring wname = utf8_to_wide(name);
    wchar_t buffer[MAX_PATH];
    DWORD n = SearchPathW(nullptr, wname.c_str(), L".exe", MAX_PATH, buffer, nullptr);
    if (n == 0 || n >= MAX_PATH) return {};
    return wide_to_utf8(std::wstring(buffer));
  }
};

std::unique_ptr<CommandRunner> CommandRunner::create_default() {
  return std::make_unique<Win32CommandRunner>();
}

CommandResult SystemProcessRunner::run(const std::vector<std::string>& argv) {
  Win32CommandRunner runner;
  const auto r = runner.execute(argv);
  CommandResult out;
  out.exit_code = r.exit_code;
  out.launched = r.launched;
  if (!r.launched && !r.stderr_output.empty()) out.error = r.stderr_output;
  return out;
}

}  // namespace bfr

#endif