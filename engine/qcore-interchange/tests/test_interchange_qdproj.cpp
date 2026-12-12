// Tests for the native Qassimz .qdproj project format (read + write +
// Adobe .prproj -> .qdproj conversion workflow).
#include <gtest/gtest.h>

#include <cstdint>
#include <fstream>
#include <string>
#include <vector>

#include "qcore/interchange/errors.hpp"
#include "qcore/interchange/formats.hpp"
#include "qcore/interchange/model.hpp"

namespace {

using namespace qcore::interchange;

[[nodiscard]] std::vector<std::uint8_t> read_fixture_bytes(
    const std::string& filename) {
  const std::string path =
      std::string(QASSIMZ_INTERCHANGE_FIXTURES_DIR) + "/" + filename;
  std::ifstream in(path, std::ios::binary);
  EXPECT_TRUE(in.is_open()) << "failed to open fixture: " << path;
  return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(in)),
                                   std::istreambuf_iterator<char>());
}

TEST(InterchangeQdproj, RoundTripsFullProjectWithTimelineColorAndEffects) {
  timeline_project src;
  src.name = "Feature Film Master";
  src.bins.push_back(bin{.id = "bin-1", .name = "Selects", .item_ids = {"m1"}});
  src.media.push_back(media_ref{
      .id = "m1",
      .name = "A001_C001.mov",
      .path = "/media/A001_C001.mov",
      .duration_ticks = frames_to_ticks(240, rational_rate{24, 1}).value(),
  });
  src.lut_paths.push_back("/luts/kodak_2383.cube");
  src.color_presets_json.push_back(
      R"({"schema_version":1,"id":"look_main","name":"Main Look","working_space":"rec709","effects":[{"id":"exposure","enabled":true,"params":{"stops":0.35}}]})");

  sequence seq;
  seq.id = "seq-1";
  seq.name = "Director Cut";
  seq.fps = rational_rate{24000, 1001};
  seq.duration_ticks = frames_to_ticks(120, seq.fps).value();

  track v1;
  v1.kind = track_kind::video;
  v1.index = 0;
  v1.name = "V1";
  clip_item clip;
  clip.id = "c1";
  clip.name = "Opening Scene";
  clip.media_id = "m1";
  clip.start_ticks = frames_to_ticks(0, seq.fps).value();
  clip.end_ticks = frames_to_ticks(120, seq.fps).value();
  clip.in_ticks = frames_to_ticks(24, seq.fps).value();
  clip.out_ticks = frames_to_ticks(144, seq.fps).value();
  clip.color_preset_json =
      R"({"schema_version":1,"id":"clip_grade","effects":[{"id":"contrast","enabled":true,"params":{"amount":15}}]})";
  clip.effects.push_back(effect_ref{
      .id = "fx-1",
      .name = "Lumetri Color",
      .enabled = true,
      .numeric_params = {effect_param_ref{
          .name = "Exposure", .value = 0.5, .parameter_id = std::string{}}},
  });
  v1.clips.push_back(std::move(clip));
  v1.transitions.push_back(transition_ref{
      .name = "Cross Dissolve",
      .start_ticks = frames_to_ticks(108, seq.fps).value(),
      .duration_ticks = frames_to_ticks(12, seq.fps).value(),
  });
  seq.tracks.push_back(std::move(v1));
  seq.markers.push_back(marker{
      .name = "Color Lock",
      .position_ticks = frames_to_ticks(48, seq.fps).value(),
      .duration_ticks = frames_to_ticks(24, seq.fps).value(),
      .comment = "Approved by DP",
  });
  src.sequences.push_back(std::move(seq));

  const auto qdproj_text = write_qdproj(src);
  ASSERT_TRUE(qdproj_text.has_value()) << qdproj_text.error().message;
  // Pretty-printed UTF-8 JSON with native format identifier.
  EXPECT_NE(qdproj_text.value().find("\"format\": \"qassimz.qdproj\""),
            std::string::npos);
  EXPECT_NE(qdproj_text.value().find("\n  \"schema_version\": 1"),
            std::string::npos);

  const auto parsed = read_qdproj(qdproj_text.value());
  ASSERT_TRUE(parsed.has_value()) << parsed.error().message;
  const timeline_project& dst = parsed.value();
  EXPECT_EQ(dst.source_format, "qdproj");
  EXPECT_EQ(dst.name, "Feature Film Master");
  EXPECT_EQ(dst.bins, src.bins);
  EXPECT_EQ(dst.media, src.media);
  EXPECT_EQ(dst.lut_paths, src.lut_paths);
  ASSERT_EQ(dst.color_presets_json.size(), 1U);
  EXPECT_NE(dst.color_presets_json[0].find("look_main"), std::string::npos);
  ASSERT_EQ(dst.sequences.size(), 1U);
  EXPECT_EQ(dst.sequences[0].fps, src.sequences[0].fps);
  ASSERT_EQ(dst.sequences[0].tracks.size(), 1U);
  ASSERT_EQ(dst.sequences[0].tracks[0].clips.size(), 1U);
  const clip_item& dc = dst.sequences[0].tracks[0].clips[0];
  EXPECT_EQ(dc.start_ticks, src.sequences[0].tracks[0].clips[0].start_ticks);
  EXPECT_EQ(dc.end_ticks, src.sequences[0].tracks[0].clips[0].end_ticks);
  EXPECT_EQ(dc.in_ticks, src.sequences[0].tracks[0].clips[0].in_ticks);
  EXPECT_EQ(dc.out_ticks, src.sequences[0].tracks[0].clips[0].out_ticks);
  EXPECT_EQ(dc.effects, src.sequences[0].tracks[0].clips[0].effects);
  EXPECT_NE(dc.color_preset_json.find("clip_grade"), std::string::npos);
  EXPECT_EQ(dst.sequences[0].tracks[0].transitions,
            src.sequences[0].tracks[0].transitions);
  EXPECT_EQ(dst.sequences[0].markers, src.sequences[0].markers);
}

TEST(InterchangeQdproj, ConvertsRealPrprojToQdprojPreservingTimeline) {
  const auto prproj_bytes = read_fixture_bytes("test.prproj");
  const auto opened = read_prproj(prproj_bytes);
  ASSERT_TRUE(opened.has_value()) << opened.error().message;

  const auto qdproj_text = write_qdproj(opened.value());
  ASSERT_TRUE(qdproj_text.has_value()) << qdproj_text.error().message;

  const auto reloaded = read_qdproj(qdproj_text.value());
  ASSERT_TRUE(reloaded.has_value()) << reloaded.error().message;
  EXPECT_EQ(reloaded.value().media.size(), 3U);
  ASSERT_EQ(reloaded.value().sequences.size(), 1U);
  EXPECT_EQ(reloaded.value().sequences[0].name, "video maquetas 2");
  EXPECT_EQ(reloaded.value().sequences[0].fps.num, 30000);
  EXPECT_EQ(reloaded.value().sequences[0].fps.den, 1001);
}

TEST(InterchangeQdproj, RejectsWrongFormatAndNewerSchemaVersion) {
  const auto wrong_fmt = read_qdproj(R"({"format":"other.proj","schema_version":1})");
  ASSERT_FALSE(wrong_fmt.has_value());
  EXPECT_EQ(wrong_fmt.error().code, errors::kMissingField);

  const auto future_ver = read_qdproj(R"({"format":"qassimz.qdproj","schema_version":99})");
  ASSERT_FALSE(future_ver.has_value());
  EXPECT_EQ(future_ver.error().code, errors::kUnsupportedVersion);

  // Unknown future top-level fields are reported explicitly in report.dropped.
  const auto with_extra = read_qdproj(
      R"({"format":"qassimz.qdproj","schema_version":1,"name":"Extra","future_panel_layout":{"x":1}})");
  ASSERT_TRUE(with_extra.has_value()) << with_extra.error().message;
  ASSERT_EQ(with_extra.value().report.dropped.size(), 1U);
  EXPECT_EQ(with_extra.value().report.dropped[0].kind, "qdproj_unknown_field");
}

}  // namespace
