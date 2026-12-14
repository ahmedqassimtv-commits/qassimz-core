#include <gtest/gtest.h>

#include <string>
#include <string_view>

#include "../src/detail/ui_asset.hpp"

namespace {
using qcore::host::detail::normalize_ui_asset_path;
using qcore::host::detail::ui_asset_is_opaque;
using qcore::host::detail::ui_asset_mime_type;

TEST(UiAssetPath, AcceptsOnlyPlainRelativeFilesUnderTheRoot) {
  EXPECT_EQ(normalize_ui_asset_path("/index.html"), std::string("index.html"));
  EXPECT_EQ(normalize_ui_asset_path("app.css"), std::string("app.css"));
  EXPECT_EQ(normalize_ui_asset_path("/nested/panel.js"), std::string("nested/panel.js"));
  EXPECT_EQ(normalize_ui_asset_path("/with%20space.js"), std::string("with space.js"));
}

TEST(UiAssetPath, RefusesEveryEscapeShape) {
  EXPECT_FALSE(normalize_ui_asset_path("").has_value());
  EXPECT_FALSE(normalize_ui_asset_path("/").has_value());
  EXPECT_FALSE(normalize_ui_asset_path("/..").has_value());
  EXPECT_FALSE(normalize_ui_asset_path("/../secrets.txt").has_value());
  EXPECT_FALSE(normalize_ui_asset_path("/ui/../index.html").has_value());
  EXPECT_FALSE(normalize_ui_asset_path("/%2e%2e/secrets.txt").has_value());
  EXPECT_FALSE(normalize_ui_asset_path("/..%2fsecrets.txt").has_value());
  EXPECT_FALSE(normalize_ui_asset_path("/%2e%2e%2fsecrets.txt").has_value());
  EXPECT_FALSE(normalize_ui_asset_path("/a%00b").has_value());
  EXPECT_FALSE(normalize_ui_asset_path("/a%zzb").has_value());
  EXPECT_FALSE(normalize_ui_asset_path("/a\\b").has_value());
  EXPECT_FALSE(normalize_ui_asset_path("/C:/Windows/win.ini").has_value());
  EXPECT_FALSE(normalize_ui_asset_path("//server/share/x").has_value());
  EXPECT_FALSE(normalize_ui_asset_path("/./x").has_value());
  EXPECT_FALSE(normalize_ui_asset_path("/a//b").has_value());
  EXPECT_FALSE(normalize_ui_asset_path("/a\nb").has_value());
}

TEST(UiAssetType, FixedTableAndOpaqueFallback) {
  EXPECT_EQ(ui_asset_mime_type("index.html"), "text/html");
  EXPECT_EQ(ui_asset_mime_type("APP.CSS"), "text/css");
  EXPECT_EQ(ui_asset_mime_type("app.js"), "text/javascript");
  EXPECT_EQ(ui_asset_mime_type("icon.png"), "image/png");
  EXPECT_EQ(ui_asset_mime_type("logo.svg"), "image/svg+xml");
  EXPECT_EQ(ui_asset_mime_type("face.woff2"), "font/woff2");
  EXPECT_EQ(ui_asset_mime_type("notes.bin"), "application/octet-stream");
  EXPECT_EQ(ui_asset_mime_type("noextension"), "application/octet-stream");
  EXPECT_TRUE(ui_asset_is_opaque("notes.bin"));
  EXPECT_FALSE(ui_asset_is_opaque("index.html"));
}
}  // namespace
