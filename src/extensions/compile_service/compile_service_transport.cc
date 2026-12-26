#include "extensions/compile_service/compile_service_transport.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <sddl.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <unistd.h>
#endif

namespace compile_service {
namespace {

constexpr size_t kMaxLineBytes = 256 * 1024;

std::string system_error_message(const char *operation, int error) {
  return std::string(operation) + " failed (error=" + std::to_string(error) + ")";
}

#ifdef _WIN32
constexpr std::uintptr_t kInvalidHandle = static_cast<std::uintptr_t>(-1);

class PipeSecurityAttributes {
 public:
  PipeSecurityAttributes() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
      return;
    }

    DWORD token_user_size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &token_user_size);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || token_user_size == 0) {
      CloseHandle(token);
      return;
    }
    std::vector<unsigned char> token_user_buffer(token_user_size);
    if (!GetTokenInformation(token, TokenUser, token_user_buffer.data(), token_user_size,
                             &token_user_size)) {
      CloseHandle(token);
      return;
    }
    CloseHandle(token);

    auto *token_user = reinterpret_cast<TOKEN_USER *>(token_user_buffer.data());
    LPSTR user_sid = nullptr;
    if (!ConvertSidToStringSidA(token_user->User.Sid, &user_sid)) {
      return;
    }
    const std::string descriptor =
        "D:P(A;;GA;;;" + std::string(user_sid) + ")(A;;GA;;;SY)(A;;GA;;;BA)";
    LocalFree(user_sid);
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorA(
            descriptor.c_str(), SDDL_REVISION_1, &descriptor_, nullptr)) {
      return;
    }
    attributes_.nLength = sizeof(attributes_);
    attributes_.lpSecurityDescriptor = descriptor_;
    attributes_.bInheritHandle = FALSE;
  }

  ~PipeSecurityAttributes() {
    if (descriptor_ != nullptr) {
      LocalFree(descriptor_);
    }
  }

  bool valid() const { return descriptor_ != nullptr; }
  SECURITY_ATTRIBUTES *get() { return &attributes_; }

 private:
  SECURITY_ATTRIBUTES attributes_{};
  PSECURITY_DESCRIPTOR descriptor_ = nullptr;
};

HANDLE as_handle(std::uintptr_t value) { return reinterpret_cast<HANDLE>(value); }
std::uintptr_t as_native(HANDLE value) { return reinterpret_cast<std::uintptr_t>(value); }
#else
constexpr std::uintptr_t kInvalidHandle = static_cast<std::uintptr_t>(-1);

int as_fd(std::uintptr_t value) { return static_cast<int>(value); }
std::uintptr_t as_native(int value) { return static_cast<std::uintptr_t>(value); }

bool owned_socket_path(const std::string &endpoint) {
  struct stat info {};
  if (lstat(endpoint.c_str(), &info) != 0) {
    return errno == ENOENT;
  }
  return S_ISSOCK(info.st_mode) && info.st_uid == geteuid();
}

void remove_socket(const std::string &endpoint) {
  if (owned_socket_path(endpoint)) {
    unlink(endpoint.c_str());
  }
}

bool set_private_directory(const std::filesystem::path &directory, std::string *error) {
  std::error_code ec;
  std::filesystem::create_directories(directory, ec);
  if (ec) {
    if (error != nullptr) {
      *error = "create runtime directory failed: " + ec.message();
    }
    return false;
  }
  std::filesystem::permissions(directory, std::filesystem::perms::owner_all,
                               std::filesystem::perm_options::replace, ec);
  if (ec) {
    if (error != nullptr) {
      *error = "restrict runtime directory failed: " + ec.message();
    }
    return false;
  }
  return true;
}
#endif

}  // namespace

TransportConnection::TransportConnection(std::uintptr_t native_handle)
    : native_handle_(native_handle) {}

TransportConnection::TransportConnection(TransportConnection &&other) noexcept
    : native_handle_(other.native_handle_) {
  other.native_handle_ = kInvalidHandle;
}

TransportConnection &TransportConnection::operator=(TransportConnection &&other) noexcept {
  if (this != &other) {
    close();
    native_handle_ = other.native_handle_;
    other.native_handle_ = kInvalidHandle;
  }
  return *this;
}

TransportConnection::~TransportConnection() { close(); }

bool TransportConnection::valid() const { return native_handle_ != kInvalidHandle; }

std::optional<TransportConnection> TransportConnection::connect(
    std::string_view endpoint, std::chrono::milliseconds timeout, std::string *error) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  auto retry = std::chrono::milliseconds(25);
  while (std::chrono::steady_clock::now() < deadline) {
#ifdef _WIN32
    HANDLE pipe = CreateFileA(std::string(endpoint).c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                              OPEN_EXISTING, 0, nullptr);
    if (pipe != INVALID_HANDLE_VALUE) {
      return TransportConnection(as_native(pipe));
    }
    const auto error_code = GetLastError();
    if (error_code == ERROR_PIPE_BUSY) {
      WaitNamedPipeA(std::string(endpoint).c_str(), static_cast<DWORD>(retry.count()));
    }
#else
    const int socket_fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (socket_fd >= 0) {
      sockaddr_un address{};
      address.sun_family = AF_UNIX;
      if (endpoint.size() < sizeof(address.sun_path)) {
        std::strncpy(address.sun_path, endpoint.data(), sizeof(address.sun_path) - 1);
        if (::connect(socket_fd, reinterpret_cast<const sockaddr *>(&address), sizeof(address)) == 0) {
          return TransportConnection(as_native(socket_fd));
        }
      }
      const auto error_code = errno;
      ::close(socket_fd);
      if (error_code != ENOENT && error_code != ECONNREFUSED && error_code != EINTR) {
        if (error != nullptr) {
          *error = system_error_message("connect", error_code);
        }
        return std::nullopt;
      }
    }
#endif
    std::this_thread::sleep_for(retry);
    retry = std::min(retry * 2, std::chrono::milliseconds(250));
  }
  if (error != nullptr) {
    *error = "transport connection timed out";
  }
  return std::nullopt;
}

bool TransportConnection::read_line(std::string *line, std::string *error) {
  if (!valid() || line == nullptr) {
    if (error != nullptr) {
      *error = "invalid transport connection";
    }
    return false;
  }
  line->clear();
  char buffer[4096];
  while (line->size() <= kMaxLineBytes) {
#ifdef _WIN32
    DWORD bytes_read = 0;
    if (!ReadFile(as_handle(native_handle_), buffer, sizeof(buffer), &bytes_read, nullptr)) {
      if (error != nullptr) {
        *error = system_error_message("ReadFile", static_cast<int>(GetLastError()));
      }
      return false;
    }
    if (bytes_read == 0) {
      break;
    }
    line->append(buffer, buffer + bytes_read);
#else
    const auto bytes_read = ::read(as_fd(native_handle_), buffer, sizeof(buffer));
    if (bytes_read < 0) {
      if (errno == EINTR) {
        continue;
      }
      if (error != nullptr) {
        *error = system_error_message("read", errno);
      }
      return false;
    }
    if (bytes_read == 0) {
      break;
    }
    line->append(buffer, buffer + bytes_read);
#endif
    const auto newline = line->find('\n');
    if (newline != std::string::npos) {
      line->resize(newline);
      return true;
    }
  }
  if (error != nullptr) {
    *error = line->size() > kMaxLineBytes ? "transport request exceeds size limit"
                                          : "transport closed before newline";
  }
  return false;
}

bool TransportConnection::write_line(std::string_view line, std::string *error) {
  if (!valid()) {
    if (error != nullptr) {
      *error = "invalid transport connection";
    }
    return false;
  }
  std::string payload(line);
  if (payload.empty() || payload.back() != '\n') {
    payload.push_back('\n');
  }
  size_t offset = 0;
  while (offset < payload.size()) {
#ifdef _WIN32
    DWORD written = 0;
    if (!WriteFile(as_handle(native_handle_), payload.data() + offset,
                   static_cast<DWORD>(payload.size() - offset), &written, nullptr)) {
      if (error != nullptr) {
        *error = system_error_message("WriteFile", static_cast<int>(GetLastError()));
      }
      return false;
    }
#else
    const auto written = ::write(as_fd(native_handle_), payload.data() + offset,
                                 payload.size() - offset);
    if (written < 0) {
      if (errno == EINTR) {
        continue;
      }
      if (error != nullptr) {
        *error = system_error_message("write", errno);
      }
      return false;
    }
#endif
    if (written == 0) {
      if (error != nullptr) {
        *error = "transport wrote zero bytes";
      }
      return false;
    }
    offset += written;
  }
  return true;
}

void TransportConnection::close() {
  if (!valid()) {
    return;
  }
#ifdef _WIN32
  CloseHandle(as_handle(native_handle_));
#else
  ::close(as_fd(native_handle_));
#endif
  native_handle_ = kInvalidHandle;
}

TransportServer::TransportServer(std::string endpoint) : endpoint_(std::move(endpoint)) {}

TransportServer::TransportServer(TransportServer &&other) noexcept
    : endpoint_(std::move(other.endpoint_)), native_handle_(other.native_handle_) {
  other.native_handle_ = kInvalidHandle;
}

TransportServer &TransportServer::operator=(TransportServer &&other) noexcept {
  if (this != &other) {
    close();
    endpoint_ = std::move(other.endpoint_);
    native_handle_ = other.native_handle_;
    other.native_handle_ = kInvalidHandle;
  }
  return *this;
}

TransportServer::~TransportServer() { close(); }

std::optional<TransportServer> TransportServer::bind(std::string endpoint, std::string *error) {
  TransportServer server(std::move(endpoint));
  if (!server.create_listener(error)) {
    return std::nullopt;
  }
  return server;
}

bool TransportServer::create_listener(std::string *error) {
#ifdef _WIN32
  PipeSecurityAttributes security;
  if (!security.valid()) {
    if (error != nullptr) {
      *error = "could not build named pipe security descriptor";
    }
    return false;
  }
  HANDLE pipe = CreateNamedPipeA(endpoint_.c_str(), PIPE_ACCESS_DUPLEX,
                                 PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
                                 PIPE_UNLIMITED_INSTANCES, 64 * 1024, 64 * 1024, 0,
                                 security.get());
  if (pipe == INVALID_HANDLE_VALUE) {
    if (error != nullptr) {
      *error = system_error_message("CreateNamedPipeA", static_cast<int>(GetLastError()));
    }
    return false;
  }
  native_handle_ = as_native(pipe);
  return true;
#else
  const std::filesystem::path endpoint(endpoint_);
  if (!set_private_directory(endpoint.parent_path(), error)) {
    return false;
  }
  remove_socket(endpoint_);
  if (!owned_socket_path(endpoint_)) {
    if (error != nullptr) {
      *error = "refusing to replace an existing compile service endpoint";
    }
    return false;
  }
  const int socket_fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
  if (socket_fd < 0) {
    if (error != nullptr) {
      *error = system_error_message("socket", errno);
    }
    return false;
  }
  sockaddr_un address{};
  address.sun_family = AF_UNIX;
  if (endpoint_.size() >= sizeof(address.sun_path)) {
    ::close(socket_fd);
    if (error != nullptr) {
      *error = "compile service endpoint path is too long";
    }
    return false;
  }
  std::strncpy(address.sun_path, endpoint_.c_str(), sizeof(address.sun_path) - 1);
  if (::bind(socket_fd, reinterpret_cast<const sockaddr *>(&address), sizeof(address)) != 0
      || ::chmod(endpoint_.c_str(), S_IRUSR | S_IWUSR) != 0
      || ::listen(socket_fd, SOMAXCONN) != 0) {
    const int error_code = errno;
    ::close(socket_fd);
    unlink(endpoint_.c_str());
    if (error != nullptr) {
      *error = system_error_message("bind compile service socket", error_code);
    }
    return false;
  }
  native_handle_ = as_native(socket_fd);
  return true;
#endif
}

std::optional<TransportConnection> TransportServer::accept(std::string *error) {
  if (native_handle_ == kInvalidHandle) {
    if (error != nullptr) {
      *error = "transport server is closed";
    }
    return std::nullopt;
  }
#ifdef _WIN32
  HANDLE current = as_handle(native_handle_);
  const BOOL connected = ConnectNamedPipe(current, nullptr)
      ? TRUE
      : (GetLastError() == ERROR_PIPE_CONNECTED);
  if (!connected) {
    if (error != nullptr) {
      *error = system_error_message("ConnectNamedPipe", static_cast<int>(GetLastError()));
    }
    CloseHandle(current);
    native_handle_ = kInvalidHandle;
    return std::nullopt;
  }
  native_handle_ = kInvalidHandle;
  std::string next_error;
  if (!create_listener(&next_error)) {
    CloseHandle(current);
    if (error != nullptr) {
      *error = next_error;
    }
    return std::nullopt;
  }
  return TransportConnection(as_native(current));
#else
  const int accepted = ::accept(as_fd(native_handle_), nullptr, nullptr);
  if (accepted < 0) {
    if (errno == EINTR || errno == EBADF || errno == EINVAL) {
      return std::nullopt;
    }
    if (error != nullptr) {
      *error = system_error_message("accept", errno);
    }
    return std::nullopt;
  }
  return TransportConnection(as_native(accepted));
#endif
}

void TransportServer::close() {
  if (native_handle_ != kInvalidHandle) {
#ifdef _WIN32
    CloseHandle(as_handle(native_handle_));
#else
    ::close(as_fd(native_handle_));
#endif
    native_handle_ = kInvalidHandle;
  }
#ifndef _WIN32
  if (!endpoint_.empty()) {
    remove_socket(endpoint_);
  }
#endif
}

void TransportServer::wake(std::string_view endpoint) {
#ifdef _WIN32
  HANDLE pipe = CreateFileA(std::string(endpoint).c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                            OPEN_EXISTING, 0, nullptr);
  if (pipe != INVALID_HANDLE_VALUE) {
    CloseHandle(pipe);
  }
#else
  const int socket_fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
  if (socket_fd < 0) {
    return;
  }
  sockaddr_un address{};
  address.sun_family = AF_UNIX;
  if (endpoint.size() < sizeof(address.sun_path)) {
    std::strncpy(address.sun_path, endpoint.data(), sizeof(address.sun_path) - 1);
    ::connect(socket_fd, reinterpret_cast<const sockaddr *>(&address), sizeof(address));
  }
  ::close(socket_fd);
#endif
}

}  // namespace compile_service
