#include "document_router.hpp"

#include <cmath>
#include <fstream>
#include <string_view>

#include "protocol_url.hpp"
#include "qcore/error.hpp"
#include "qcore/json/json.hpp"

namespace qassimz::host_app {
namespace {

constexpr const char* kLogSource = "qassimz.host.router";

[[nodiscard]] qcore::result<route_decision> route_err(int code,
                                                      std::string message) {
  return qcore::result<route_decision>::err(
      qcore::make_error(code, std::move(message), kLogSource));
}

[[nodiscard]] std::string known_target_for_doc_type(
    std::string_view doc_type) {
  if (doc_type == "qassimz.hub.workspace" ||
      doc_type == "com.qassimz.document") {
    return "QASSIMZ.Host";
  }
  return {};
}

}  // namespace

qcore::result<route_decision> stage1_document_router::route_document(
    const std::filesystem::path& manifest_path) const {
  if (manifest_path.empty()) {
    return route_err(qcore::errors::kInvalidArgument,
                     "document manifest path is empty");
  }
  std::error_code ec;
  if (!std::filesystem::exists(manifest_path, ec) || ec) {
    return route_err(qcore::errors::kNotFound,
                     "document manifest is missing");
  }
  if (!std::filesystem::is_regular_file(manifest_path, ec) || ec) {
    return route_err(qcore::errors::kIoError,
                     "document manifest is not a readable regular file");
  }
  const std::uintmax_t size = std::filesystem::file_size(manifest_path, ec);
  if (ec) {
    return route_err(qcore::errors::kIoError,
                     "document manifest size could not be read");
  }
  if (size == 0 || size > kMaxStage1ManifestBytes) {
    return route_err(qcore::errors::kInvalidArgument,
                     "document manifest size is out of bounds");
  }

  std::ifstream input(manifest_path, std::ios::binary);
  if (!input.good()) {
    return route_err(qcore::errors::kIoError,
                     "document manifest could not be opened for reading");
  }
  std::string bytes(static_cast<std::size_t>(size), '\0');
  input.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  if (!input) {
    return route_err(qcore::errors::kIoError,
                     "document manifest could not be read completely");
  }

  const qcore::result<qcore::json::value> parsed = qcore::json::parse(bytes);
  if (!parsed.has_value()) {
    return route_err(qcore::errors::kInvalidArgument,
                     "document manifest is unreadable JSON: " +
                         parsed.error().message);
  }
  const qcore::json::value& root = parsed.value();
  if (!root.is_object()) {
    return route_err(qcore::errors::kInvalidArgument,
                     "document manifest root must be a JSON object");
  }

  const qcore::json::value* version_val = root.find("qdt_version");
  if (version_val == nullptr || !version_val->is_number()) {
    return route_err(qcore::errors::kInvalidArgument,
                     "document manifest is missing numeric 'qdt_version'");
  }
  const double raw_version = version_val->as_number();
  if (std::floor(raw_version) != raw_version || raw_version != 1.0) {
    return route_err(qcore::errors::kUnsupported,
                     "unsupported qdt_version in document manifest");
  }

  const qcore::json::value* doc_type_val = root.find("doc_type");
  if (doc_type_val == nullptr || !doc_type_val->is_string()) {
    return route_err(qcore::errors::kInvalidArgument,
                     "document manifest is missing string 'doc_type'");
  }
  const std::string& doc_type = doc_type_val->as_string();
  if (!is_valid_protocol_doc_type(doc_type)) {
    return route_err(qcore::errors::kInvalidArgument,
                     "document manifest 'doc_type' is not a valid reverse-DNS "
                     "identifier");
  }
  const std::string target = known_target_for_doc_type(doc_type);
  if (target.empty()) {
    return route_err(qcore::errors::kUnsupported,
                     "unknown document type '" + doc_type +
                         "' has no registered application");
  }

  route_decision decision;
  decision.qdt_version = 1;
  decision.doc_type = doc_type;
  decision.target_app = target;
  return qcore::result<route_decision>::ok(std::move(decision));
}

}  // namespace qassimz::host_app
