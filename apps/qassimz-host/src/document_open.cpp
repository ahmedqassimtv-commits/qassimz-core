// apps/qassimz-host — portable payload validation and error reply helper
// for host.open_document (ORDER 57, section 4.2).
#include "document_open.hpp"

#include <string>

namespace qassimz::host_app {

bool validate_open_document_request(const qcore::json::value& payload) {
  if (!payload.is_object()) {
    return false;
  }
  const qcore::json::value::object_type& obj = payload.as_object();
  if (obj.size() != 1 || obj[0].first != "path") {
    return false;
  }
  if (!obj[0].second.is_string()) {
    return false;
  }
  const std::string& path = obj[0].second.as_string();
  return !path.empty() && path.size() <= kMaxOpenDocumentPathBytes;
}

qcore::json::value make_worker_failed_reply(int error_code) {
  return qcore::json::value::object(
      {{"ok", qcore::json::value::boolean(false)},
       {"code", qcore::json::value::string("worker_failed")},
       {"message", qcore::json::value::string(std::to_string(error_code))}});
}

}  // namespace qassimz::host_app
