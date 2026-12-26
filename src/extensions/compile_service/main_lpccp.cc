#include "base/std.h"

#include <chrono>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

#include "extensions/compile_service/compile_service_client.h"
#include "extensions/compile_service/compile_service_protocol.h"
#include "extensions/compile_service/compile_service_transport.h"

#ifdef _WIN32
#include "extensions/compile_service/local_debug.h"
#endif

namespace {
void print_usage() {
  std::cerr << compile_service::format_compile_service_usage();
}

std::string compile_kind_from_target(std::string_view target) {
  if (!target.empty() && (target.back() == '/' || target.back() == '\\')) {
    return "directory";
  }
  auto dot = target.find_last_of('.');
  if (dot != std::string_view::npos && target.substr(dot) == ".h") {
    return "header";
  }
  return "file";
}

int print_client_failure(const compile_service::ParsedCompileServiceClientArgs &args,
                         const std::string &endpoint,
                         std::string_view reason,
                         std::string message) {
  auto response = compile_service::build_client_failure_response(
      compile_kind_from_target(args.target), args.target, endpoint, "connect", reason,
      std::move(message), 0);
  std::cout << nlohmann::json(response).dump(2) << '\n';
  return 2;
}
}  // namespace

int main(int argc, char **argv) {
  compile_service::ParsedCompileServiceClientArgs args;
  std::vector<std::string_view> argv_view;
  argv_view.reserve(argc > 0 ? static_cast<size_t>(argc - 1) : 0);
  for (int i = 1; i < argc; i++) {
    argv_view.emplace_back(argv[i]);
  }

  if (!compile_service::parse_compile_service_client_args(argv_view, &args)) {
    print_usage();
    return 1;
  }

  const std::string id = args.use_explicit_id ? args.config_or_id :
#ifdef _WIN32
      local_debug::client_id(args.config_or_id);
#else
      compile_service::make_compile_service_id(args.config_or_id);
#endif
  const auto endpoint = compile_service::make_compile_service_endpoint(id);
  auto request = compile_service::CompileServiceRequest{};
  request.op = args.op;
  request.target = args.target;
  request.mode = args.mode;

  std::string error;
  auto connection = compile_service::TransportConnection::connect(
      endpoint, std::chrono::seconds(5), &error);
  if (!connection.has_value()) {
    return print_client_failure(args, endpoint, "pipe_connect_failed",
                                "Error: cannot connect to compile service endpoint " + endpoint +
                                    (error.empty() ? std::string{} : ": " + error) + "\n");
  }

  if (!connection->write_line(nlohmann::json(request).dump(), &error)) {
    return print_client_failure(args, endpoint, "pipe_connect_failed",
                                "Error: failed to write compile service request to endpoint " + endpoint +
                                    ": " + error + "\n");
  }

  std::string response_text;
  if (!connection->read_line(&response_text, &error) || response_text.empty()) {
    return print_client_failure(args, endpoint, "pipe_connect_failed",
                                "Error: compile service closed endpoint " + endpoint + ": " + error + "\n");
  }

  auto response_json = nlohmann::json::parse(response_text);
  std::cout << response_json.dump(2) << '\n';
  return response_json.value("ok", false) ? 0 : 1;
}
