#pragma once

#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <nlohmann/json.hpp>

#include "extensions/compile_service/compile_service_protocol.h"

// Windows installer only. No automatic discovery of settings in a mudlib.
namespace local_debug {
namespace fs = std::filesystem;
using json = nlohmann::json;

inline fs::path directory() {
  const auto* base = _wgetenv(L"LOCALAPPDATA");
  if (!base || !fs::path(base).is_absolute()) return {};
  return fs::path(base) / "FluffOS" / "local-debug";
}

inline fs::path runtime_path(const fs::path& source) {
  return directory() / (compile_service::make_compile_service_id(source.string()) + ".cfg");
}

// Keep lpccp <original-config> working. Explicit --id always bypasses this mapping.
inline std::string client_id(const std::string& source) {
  auto id = compile_service::make_compile_service_id(source);
  const auto dir = directory();
  if (!dir.empty()) {
    const auto runtime = dir / (id + ".cfg");
    if (fs::is_regular_file(runtime) && fs::is_regular_file(dir / "grant.json") &&
        fs::is_regular_file(dir / "session.lock")) {
      return compile_service::make_compile_service_id(runtime.string());
    }
  }
  return id;
}

inline std::string trim(const std::string& s) {
  auto first = s.find_first_not_of(" \t\r\n");
  if (first == std::string::npos) return {};
  return s.substr(first, s.find_last_not_of(" \t\r\n") - first + 1);
}

inline std::string token() {
  unsigned char bytes[32];
  if (BCryptGenRandom(nullptr, bytes, sizeof(bytes), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
    throw std::runtime_error("Cannot generate local debugger credential");
  std::string result;
  constexpr char hex[] = "0123456789abcdef";
  for (auto b : bytes) {
    result += hex[b >> 4];
    result += hex[b & 15];
  }
  return result;
}

inline void write_private(const fs::path& file, const std::string& text) {
  std::ofstream stream;
  stream.exceptions(std::ios::failbit | std::ios::badbit);
  stream.open(file, std::ios::binary | std::ios::trunc);
  stream << text;
  stream.close();
}

class Launch {
 public:
  Launch() = default;
  Launch(const Launch&) = delete;
  Launch& operator=(const Launch&) = delete;
  ~Launch() {
    if (lock_ != INVALID_HANDLE_VALUE) {
      DeleteFileW((directory() / "grant.json").c_str());
      DeleteFileW(config_.c_str());
      CloseHandle(lock_);
    }
  }

  fs::path prepare(const fs::path& source, const fs::path& install) {
    const auto dir = directory();
    if (dir.empty() || !fs::is_regular_file(dir / "settings.json")) return source;
    const auto settings = json::parse(std::ifstream(dir / "settings.json"));
    const fs::path approved = settings.at("config").get<std::string>();
    if (!approved.is_absolute() || !fs::exists(approved) ||
        !fs::equivalent(source, approved)) return source;
    const fs::path project = settings.at("project").get<std::string>();
    if (!project.is_absolute()) throw std::runtime_error("Expected absolute local project");
    const auto root = fs::canonical(project);
    const auto relative = fs::canonical(dir).lexically_relative(root);
    if (!relative.empty() && *relative.begin() != "..")
      throw std::runtime_error("Keep local credentials outside the mudlib");
    const auto port = settings.at("port").get<int>();
    if (port < 1 || port > 65535) throw std::runtime_error("Invalid local debugging port");
    const auto master = settings.value("master", "");
    if (!master.empty() && (master.front() != '/' || master.find("..") != std::string::npos ||
        master.find_first_not_of("/_-.0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz") != std::string::npos))
      throw std::runtime_error("Invalid local debugging master");
    const auto secret = token();
    std::ifstream input(source);
    std::ostringstream config;
    std::string line;
    int roots = 0, masters = 0;
    while (std::getline(input, line)) {
      auto entry = line.substr(0, line.find('#'));
      auto colon = entry.find(':');
      auto key = trim(entry.substr(0, colon));
      if (key == "mudlib directory" && colon != std::string::npos) {
        auto mudlib = source.parent_path() / trim(entry.substr(colon + 1));
        if (fs::canonical(mudlib) != root) throw std::runtime_error("Unapproved mudlib root");
        ++roots;
        config << "mudlib directory : " << root.generic_string() << "\n";
      } else if (key == "master file" && !master.empty()) {
        ++masters;
        config << "master file : " << master << "\n";
      } else if (key != "debugger address" && key != "debugger port" && key != "debugger password") {
        config << line << "\n";
      }
    }
    if (!input.eof() || roots != 1 || (!master.empty() && masters != 1))
      throw std::runtime_error("Invalid local development configuration");
    config << "debugger address : 127.0.0.1\ndebugger port : " << port
           << "\ndebugger password : " << secret << "\n";
    config_ = runtime_path(source);
    grant_ = {{"project", root.string()}, {"config", config_.string()},
              {"driver", (install / "libexec" / "fluffos" / "driver.exe").string()},
              {"lpccp", (install / "bin" / "lpccp.exe").string()},
              {"directories", settings.at("directories")}, {"allow", settings.at("allow")},
              {"timeoutMs", 30000}, {"debug", {{"port", port}, {"token", secret},
              {"heartbeat", settings.at("heartbeat")}, {"pauseSeconds", 30}}}};
    lock_ = CreateFileW((dir / "session.lock").c_str(), GENERIC_WRITE, 0, nullptr,
                        OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (lock_ == INVALID_HANDLE_VALUE) throw std::runtime_error("Local debug session busy");
    DeleteFileW((dir / "grant.json").c_str());
    write_private(config_, config.str());
    return config_;
  }

  void publish(const PROCESS_INFORMATION& child) {
    if (lock_ == INVALID_HANDLE_VALUE) return;
    FILETIME start, end, kernel, user;
    if (!GetProcessTimes(child.hProcess, &start, &end, &kernel, &user))
      throw std::runtime_error("Cannot read driver creation time");
    grant_["pid"] = child.dwProcessId;
    grant_["started"] = std::to_string((uint64_t(start.dwHighDateTime) << 32) | start.dwLowDateTime);
    const auto dir = directory();
    write_private(dir / "grant.tmp", json{{"instances", {{"dev", grant_}}}}.dump());
    if (!MoveFileExW((dir / "grant.tmp").c_str(), (dir / "grant.json").c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
      DeleteFileW((dir / "grant.tmp").c_str());
      throw std::runtime_error("Cannot publish local session");
    }
  }

 private:
  HANDLE lock_ = INVALID_HANDLE_VALUE;
  fs::path config_;
  json grant_;
};
}  // namespace local_debug
#endif
