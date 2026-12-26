#ifndef EXTENSIONS_COMPILE_SERVICE_COMPILE_SERVICE_TRANSPORT_H_
#define EXTENSIONS_COMPILE_SERVICE_COMPILE_SERVICE_TRANSPORT_H_

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace compile_service {

// The compile-service wire protocol is newline-delimited JSON.  This layer only
// owns the local byte transport so the protocol and request executor stay
// identical on Windows and Unix-like systems.
class TransportConnection {
 public:
  TransportConnection() = default;
  explicit TransportConnection(std::uintptr_t native_handle);
  TransportConnection(const TransportConnection &) = delete;
  TransportConnection &operator=(const TransportConnection &) = delete;
  TransportConnection(TransportConnection &&other) noexcept;
  TransportConnection &operator=(TransportConnection &&other) noexcept;
  ~TransportConnection();

  bool valid() const;
  static std::optional<TransportConnection> connect(std::string_view endpoint,
                                                    std::chrono::milliseconds timeout,
                                                    std::string *error);
  bool read_line(std::string *line, std::string *error);
  bool write_line(std::string_view line, std::string *error);
  void close();

 private:
  static constexpr std::uintptr_t kInvalidHandle = static_cast<std::uintptr_t>(-1);
  std::uintptr_t native_handle_ = kInvalidHandle;
};

class TransportServer {
 public:
  TransportServer() = default;
  TransportServer(const TransportServer &) = delete;
  TransportServer &operator=(const TransportServer &) = delete;
  TransportServer(TransportServer &&other) noexcept;
  TransportServer &operator=(TransportServer &&other) noexcept;
  ~TransportServer();

  static std::optional<TransportServer> bind(std::string endpoint, std::string *error);
  std::optional<TransportConnection> accept(std::string *error);
  void close();
  static void wake(std::string_view endpoint);

 private:
  explicit TransportServer(std::string endpoint);
  bool create_listener(std::string *error);

  static constexpr std::uintptr_t kInvalidHandle = static_cast<std::uintptr_t>(-1);
  std::string endpoint_;
  std::uintptr_t native_handle_ = kInvalidHandle;
};

}  // namespace compile_service

#endif  // EXTENSIONS_COMPILE_SERVICE_COMPILE_SERVICE_TRANSPORT_H_
