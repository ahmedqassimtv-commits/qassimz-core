// Portable tests for worker image.open_document handler and payload
// encoding (ORDER 57, section 6.1). Compiled into
// qassimz-ipc-worker-prod-tests (without QASSIMZ_TESTING).
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "document_payload.hpp"
#include "qcore/image/document.hpp"
#include "qcore/ipc/protocol.hpp"
#include "qcore/ipc/router.hpp"
#include "qcore/json/json.hpp"
#include "qcore/path_text.hpp"
#include "registration.hpp"

namespace {

qcore::ipc::envelope make_open_request(std::vector<std::uint8_t> payload) {
  qcore::ipc::envelope request;
  request.kind = qcore::ipc::message_kind::request;
  request.correlation_id = 101;
  request.type = std::string(qassimz::worker::kOpenDocumentRequestType);
  request.payload = std::move(payload);
  return request;
}

std::vector<std::uint8_t> make_path_payload(const std::string& utf8_path) {
  const std::string encoded =
      qcore::json::value::object(
          {{"path", qcore::json::value::string(utf8_path)}})
          .to_string();
  return std::vector<std::uint8_t>(encoded.begin(), encoded.end());
}

const qcore::json::value& require_field(const qcore::json::value& root,
                                        const char* key) {
  const qcore::json::value* field = root.find(key);
  if (field == nullptr) {
    ADD_FAILURE() << "missing key: " << key;
    static const qcore::json::value kFallback;
    return kFallback;
  }
  return *field;
}

}  // namespace

TEST(WorkerDocumentPayload, RealFixturePsdGroupsEndToEnd) {
  qcore::ipc::router router;
  bool shutdown_requested = false;
  const auto registered =
      qassimz::worker::register_worker_handlers(router, shutdown_requested);
  ASSERT_TRUE(registered.has_value()) << registered.error().to_string();

  const std::filesystem::path fixture_path =
      std::filesystem::absolute(
          std::filesystem::path(QASSIMZ_IMAGE_FIXTURES_DIR) /
          "psd_groups.psd");
  const auto response = router.dispatch(
      make_open_request(make_path_payload(qcore::path_to_utf8(fixture_path))));
  ASSERT_TRUE(response.has_value()) << response.error().to_string();
  EXPECT_NE(response.value().flags & qcore::ipc::kFlagAck, 0U);
  EXPECT_EQ(response.value().flags & qcore::ipc::kFlagError, 0U);

  const std::string reply_text(response.value().payload.begin(),
                               response.value().payload.end());
  const auto parsed = qcore::json::parse(reply_text);
  ASSERT_TRUE(parsed.has_value()) << parsed.error().to_string();
  const qcore::json::value& root = parsed.value();
  ASSERT_TRUE(root.is_object());

  ASSERT_NE(root.find("ok"), nullptr);
  EXPECT_TRUE(require_field(root, "ok").as_boolean());
  EXPECT_EQ(require_field(root, "width").as_number(), 200.0);
  EXPECT_EQ(require_field(root, "height").as_number(), 200.0);
  EXPECT_EQ(require_field(root, "colour_mode").as_string(), "rgb");
  EXPECT_EQ(require_field(root, "bit_depth").as_number(), 8.0);
  EXPECT_EQ(require_field(root, "source_format").as_string(), "psd");
  EXPECT_FALSE(require_field(root, "read_only").as_boolean());
  EXPECT_TRUE(require_field(root, "read_only_warning").as_string().empty());
  EXPECT_EQ(require_field(root, "layer_count").as_number(), 4.0);

  EXPECT_EQ(require_field(root, "layer.0.name").as_string(), "Group 1");
  EXPECT_EQ(require_field(root, "layer.0.kind").as_string(), "group");
  EXPECT_EQ(require_field(root, "layer.0.blend").as_string(), "pass_through");
  EXPECT_EQ(require_field(root, "layer.0.depth").as_number(), 0.0);

  EXPECT_EQ(require_field(root, "layer.1.name").as_string(), "Layer 1");
  EXPECT_EQ(require_field(root, "layer.1.depth").as_number(), 1.0);

  EXPECT_EQ(require_field(root, "layer.2.name").as_string(), "Group 2");
  EXPECT_EQ(require_field(root, "layer.2.blend").as_string(), "multiply");

  EXPECT_EQ(require_field(root, "layer.3.name").as_string(), "Layer 2");
  EXPECT_EQ(require_field(root, "layer.3.depth").as_number(), 1.0);
}

TEST(WorkerDocumentPayload, ReadOnlySvgCarriesWarning) {
  qcore::ipc::router router;
  bool shutdown_requested = false;
  const auto registered =
      qassimz::worker::register_worker_handlers(router, shutdown_requested);
  ASSERT_TRUE(registered.has_value()) << registered.error().to_string();

  const std::filesystem::path svg_path =
      std::filesystem::temp_directory_path() /
      "qassimz_order57_readonly_test.svg";
  {
    const std::string svg =
        "<svg width=\"16\" height=\"16\">"
        "<defs>"
        "<linearGradient id=\"g1\">"
        "<stop offset=\"0%\" stop-color=\"#ff0000\" />"
        "<stop offset=\"100%\" stop-color=\"#0000ff\" />"
        "</linearGradient>"
        "<clipPath id=\"c1\"><rect x=\"0\" y=\"0\" width=\"8\" height=\"16\" "
        "/></clipPath>"
        "</defs>"
        "<rect x=\"0\" y=\"0\" width=\"16\" height=\"16\" fill=\"url(#g1)\" />"
        "<g transform=\"translate(2,2)\">"
        "<rect x=\"0\" y=\"0\" width=\"10\" height=\"4\" fill=\"#00ff00\" "
        "clip-path=\"url(#c1)\" />"
        "</g>"
        "<path d=\"M 10 10 L 15 10 L 15 15 L 10 15 Z\" fill=\"#ffffff\" />"
        "</svg>";
    std::ofstream out(svg_path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.good());
    out.write(svg.data(), static_cast<std::streamsize>(svg.size()));
    ASSERT_TRUE(out.good());
  }

  const auto response = router.dispatch(
      make_open_request(make_path_payload(qcore::path_to_utf8(svg_path))));
  std::error_code ec;
  std::filesystem::remove(svg_path, ec);

  ASSERT_TRUE(response.has_value()) << response.error().to_string();
  EXPECT_NE(response.value().flags & qcore::ipc::kFlagAck, 0U);
  EXPECT_EQ(response.value().flags & qcore::ipc::kFlagError, 0U);

  const std::string reply_text(response.value().payload.begin(),
                               response.value().payload.end());
  const auto parsed = qcore::json::parse(reply_text);
  ASSERT_TRUE(parsed.has_value()) << parsed.error().to_string();
  const qcore::json::value& root = parsed.value();
  ASSERT_TRUE(root.is_object());

  EXPECT_TRUE(require_field(root, "ok").as_boolean());
  EXPECT_TRUE(require_field(root, "read_only").as_boolean());
  EXPECT_FALSE(require_field(root, "read_only_warning").as_string().empty());
}

TEST(WorkerDocumentPayload, MissingFileReturnsFileNotFound) {
  qcore::ipc::router router;
  bool shutdown_requested = false;
  const auto registered =
      qassimz::worker::register_worker_handlers(router, shutdown_requested);
  ASSERT_TRUE(registered.has_value()) << registered.error().to_string();

  const std::filesystem::path missing_path =
      std::filesystem::temp_directory_path() /
      "qassimz_order57_definitely_missing_file.psd";
  std::error_code ec;
  std::filesystem::remove(missing_path, ec);

  const auto response = router.dispatch(
      make_open_request(make_path_payload(qcore::path_to_utf8(missing_path))));
  ASSERT_TRUE(response.has_value()) << response.error().to_string();
  EXPECT_NE(response.value().flags & qcore::ipc::kFlagAck, 0U);
  EXPECT_EQ(response.value().flags & qcore::ipc::kFlagError, 0U);

  const std::string reply_text(response.value().payload.begin(),
                               response.value().payload.end());
  const auto parsed = qcore::json::parse(reply_text);
  ASSERT_TRUE(parsed.has_value()) << parsed.error().to_string();
  const qcore::json::value& root = parsed.value();
  ASSERT_TRUE(root.is_object());

  EXPECT_FALSE(require_field(root, "ok").as_boolean());
  EXPECT_EQ(require_field(root, "code").as_string(), "file_not_found");
}

TEST(WorkerDocumentPayload, BadPayloadReturnsBadPayloadError) {
  qcore::ipc::router router;
  bool shutdown_requested = false;
  const auto registered =
      qassimz::worker::register_worker_handlers(router, shutdown_requested);
  ASSERT_TRUE(registered.has_value()) << registered.error().to_string();

  const std::string wrong_key = "{\"pathx\":\"/tmp/a.psd\"}";
  const auto wrong_key_response = router.dispatch(make_open_request(
      std::vector<std::uint8_t>(wrong_key.begin(), wrong_key.end())));
  ASSERT_TRUE(wrong_key_response.has_value());
  EXPECT_NE(wrong_key_response.value().flags & qcore::ipc::kFlagError, 0U);
  const std::string wrong_key_code(wrong_key_response.value().payload.begin(),
                                   wrong_key_response.value().payload.end());
  EXPECT_EQ(wrong_key_code, "bad_payload");
  EXPECT_EQ(wrong_key_code.find("layer_count"), std::string::npos);

  const auto empty_response = router.dispatch(make_open_request({}));
  ASSERT_TRUE(empty_response.has_value());
  EXPECT_NE(empty_response.value().flags & qcore::ipc::kFlagError, 0U);
  const std::string empty_code(empty_response.value().payload.begin(),
                               empty_response.value().payload.end());
  EXPECT_EQ(empty_code, "bad_payload");
  EXPECT_EQ(empty_code.find("layer_count"), std::string::npos);
}

TEST(WorkerDocumentPayload, SizeBoundReturnsTooManyLayers) {
  qcore::image::image_document doc;
  doc.width = 64;
  doc.height = 64;
  doc.mode = qcore::image::color_mode::rgb;
  doc.depth = qcore::image::bit_depth::bits8;
  doc.source_format = qcore::image::format_id::psd;
  doc.layers.reserve(4000);
  for (std::size_t i = 0; i < 4000; ++i) {
    qcore::image::layer entry;
    entry.id = i + 1;
    entry.kind = qcore::image::layer_kind::raster;
    entry.name = "Layer " + std::to_string(i);
    entry.visible = true;
    entry.opacity = 255;
    entry.blend = qcore::image::blend_mode::normal;
    doc.layers.push_back(std::move(entry));
  }

  const std::vector<std::uint8_t> encoded =
      qassimz::worker::encode_document_reply(doc);
  EXPECT_LE(encoded.size(), qassimz::worker::kMaxReplyBytes);

  const std::string reply_text(encoded.begin(), encoded.end());
  const auto parsed = qcore::json::parse(reply_text);
  ASSERT_TRUE(parsed.has_value()) << parsed.error().to_string();
  const qcore::json::value& root = parsed.value();
  ASSERT_TRUE(root.is_object());

  EXPECT_FALSE(require_field(root, "ok").as_boolean());
  EXPECT_EQ(require_field(root, "code").as_string(), "too_many_layers");
  EXPECT_EQ(root.find("layer_count"), nullptr);
  EXPECT_EQ(root.find("layer.0.name"), nullptr);
}
