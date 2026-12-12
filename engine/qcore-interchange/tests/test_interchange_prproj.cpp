// Tests for the Premiere Pro .prproj reader and writer (ORDER 64 Stage 12).
// Exercises the real CC0 test.prproj fixture plus gzip CRC-32, ISIZE, and
// PremiereData Version refusal tests, a lossless round-trip edit, and a fresh
// write. A written file has NOT been opened in Premiere Pro: these tests prove
// that our reader accepts what our writer emits, which is a weaker claim.
#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <string>
#include <vector>

#include "qcore/interchange/errors.hpp"
#include "qcore/interchange/formats.hpp"
#include "qcore/interchange/model.hpp"
#include "qcore/interchange/xml_dom.hpp"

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

// A real Premiere project with the author's personal strings replaced; see
// tests/fixtures/README.md. Counts asserted below are this reader's output on
// it, measured before they were written down.
constexpr const char* kSanitisedFixture = "prproj_two_sequences.prproj";

[[nodiscard]] std::vector<std::uint8_t> read_sanitised_fixture() {
  return read_fixture_bytes(kSanitisedFixture);
}

[[nodiscard]] std::size_t count_occurrences(std::string_view haystack,
                                            std::string_view needle) {
  std::size_t count = 0;
  for (std::size_t pos = haystack.find(needle); pos != std::string_view::npos;
       pos = haystack.find(needle, pos + needle.size())) {
    ++count;
  }
  return count;
}

// Every element path at which two documents differ: tag, attributes, text or
// child count. Used to prove that an edited save changed the spans it meant to
// change and nothing else.
void collect_differences(const xml_node& a, const xml_node& b,
                         const std::string& path,
                         std::vector<std::string>& out) {
  const std::string here = path + "/" + a.tag;
  if (a.tag != b.tag || a.attributes != b.attributes ||
      a.text != b.text) {
    out.push_back(here);
  }
  if (a.children.size() != b.children.size()) {
    out.push_back(here + "[childcount]");
    return;
  }
  for (std::size_t i = 0; i < a.children.size(); ++i) {
    collect_differences(a.children[i], b.children[i],
                        here + "[" + std::to_string(i) + "]", out);
  }
}

[[nodiscard]] const xml_node* find_by_attribute(const xml_node& node,
                                                std::string_view name,
                                                std::string_view value) {
  if (const std::string* attr = node.attr(name); attr != nullptr && *attr == value) {
    return &node;
  }
  for (const xml_node& child : node.children) {
    if (const xml_node* hit = find_by_attribute(child, name, value);
        hit != nullptr) {
      return hit;
    }
  }
  return nullptr;
}

// The component and parameter a query names. A struct rather than two adjacent
// string_views: both are opaque ids and a call site that swapped them would
// still compile, which is the defect class these tests exist to catch.
struct param_query {
  std::string_view component_id;
  std::string_view parameter_id;
};

// The parameter element a component states for one ParameterID, or nullptr.
[[nodiscard]] const xml_node* component_param(const xml_node& root,
                                              const param_query& query) {
  const xml_node* component =
      find_by_attribute(root, "ObjectID", query.component_id);
  if (component == nullptr) {
    return nullptr;
  }
  const xml_node* component_base = component->find_child("Component");
  if (component_base == nullptr) {
    return nullptr;
  }
  const xml_node* params = component_base->find_child("Params");
  if (params == nullptr) {
    return nullptr;
  }
  for (const xml_node& entry : params->children) {
    const xml_node* param = nullptr;
    if (const std::string* ref = entry.attr("ObjectRef"); ref != nullptr) {
      param = find_by_attribute(root, "ObjectID", *ref);
    }
    if (param == nullptr) {
      continue;
    }
    std::string id = param->child_text("ParameterID");
    if (const std::string* attr = param->attr("ParameterID"); attr != nullptr) {
      id = *attr;
    }
    while (!id.empty() && (id.back() == ' ' || id.back() == '\n' ||
                           id.back() == '\r' || id.back() == '\t')) {
      id.pop_back();
    }
    while (!id.empty() && (id.front() == ' ' || id.front() == '\n' ||
                           id.front() == '\r' || id.front() == '\t')) {
      id.erase(id.begin());
    }
    if (id == query.parameter_id) {
      return param;
    }
  }
  return nullptr;
}

TEST(InterchangePrproj, ReadsRealCc0TestPrprojFixtureAndReportsDrops) {
  const std::vector<std::uint8_t> bytes = read_fixture_bytes("test.prproj");
  ASSERT_GT(bytes.size(), 1000U);

  const auto res = read_prproj(bytes);
  ASSERT_TRUE(res.has_value()) << res.error().message;
  const timeline_project& proj = res.value();

  EXPECT_EQ(proj.source_format, "prproj");
  EXPECT_EQ(proj.source_version, "3");

  // Hand-checked Media items in CC0 test.prproj:
  // "Black Video", "1. TEASER.mp4", "Obertura 1.wav"
  ASSERT_EQ(proj.media.size(), 3U);
  auto has_media = [&](const std::string& title, const std::string& path_sub) {
    return std::any_of(proj.media.begin(), proj.media.end(),
                       [&](const media_ref& m) {
                         return m.name == title &&
                                m.path.find(path_sub) != std::string::npos;
                       });
  };
  EXPECT_TRUE(has_media("Black Video", "1112293707"));
  EXPECT_TRUE(has_media("1. TEASER.mp4", "1. TEASER.mp4"));
  EXPECT_TRUE(has_media("Obertura 1.wav", "Obertura 1.wav"));

  // Hand-checked Sequence: "video maquetas 2" at 29.97 fps (8475667200 ticks/frame)
  ASSERT_EQ(proj.sequences.size(), 1U);
  const sequence& seq = proj.sequences[0];
  EXPECT_EQ(seq.name, "video maquetas 2");
  EXPECT_EQ(seq.fps.num, 30000);
  EXPECT_EQ(seq.fps.den, 1001);

  // Collect all video and audio clip items across tracks and verify exact ticks.
  std::vector<clip_item> video_clips;
  std::vector<clip_item> audio_clips;
  for (const track& trk : seq.tracks) {
    for (const clip_item& c : trk.clips) {
      if (trk.kind == track_kind::video) {
        video_clips.push_back(c);
      } else {
        audio_clips.push_back(c);
      }
    }
  }
  ASSERT_EQ(video_clips.size(), 2U);
  for (const clip_item& vc : video_clips) {
    EXPECT_EQ(vc.start_ticks, 1262874412800LL);
    EXPECT_EQ(vc.end_ticks, 2525748825600LL);
  }
  ASSERT_EQ(audio_clips.size(), 1U);
  EXPECT_EQ(audio_clips[0].start_ticks, 1262874412800LL);
  EXPECT_EQ(audio_clips[0].end_ticks, 22002832051200LL);

  // Unknown Premiere classes and opaque base64 blobs must be reported explicitly.
  EXPECT_GT(proj.report.understood_count, 10U);
  EXPECT_FALSE(proj.report.dropped.empty());
}

TEST(InterchangePrproj, RejectsCorruptedGzipCrcAndSizeBeforeXmlParse) {
  const std::vector<std::uint8_t> valid = read_fixture_bytes("test.prproj");
  ASSERT_GE(valid.size(), 20U);

  // Flip a bit in the 4-byte CRC-32 trailer (bytes [size-8 .. size-5]).
  std::vector<std::uint8_t> bad_crc = valid;
  bad_crc[bad_crc.size() - 8] ^= 0xFFU;
  const auto crc_res = read_prproj(bad_crc);
  ASSERT_FALSE(crc_res.has_value());
  EXPECT_EQ(crc_res.error().code, errors::kCrcMismatch);

  // Flip a bit in the 4-byte ISIZE trailer (bytes [size-4 .. size-1]).
  std::vector<std::uint8_t> bad_size = valid;
  bad_size[bad_size.size() - 4] ^= 0x01U;
  const auto size_res = read_prproj(bad_size);
  ASSERT_FALSE(size_res.has_value());
  EXPECT_EQ(size_res.error().code, errors::kSizeMismatch);

  // Reject non-gzip bytes immediately.
  const std::vector<std::uint8_t> not_gzip(32, 0x41U);
  const auto magic_res = read_prproj(not_gzip);
  ASSERT_FALSE(magic_res.has_value());
  EXPECT_EQ(magic_res.error().code, errors::kMalformedContainer);
}

TEST(InterchangePrproj, EditsRealTestPrprojLosslesslyAndPreservesOpaqueBlobs) {
  const std::vector<std::uint8_t> original_bytes =
      read_fixture_bytes("test.prproj");
  const auto opened = read_prproj(original_bytes);
  ASSERT_TRUE(opened.has_value()) << opened.error().message;

  timeline_project edited = opened.value();
  ASSERT_FALSE(edited.preserved_prproj_xml.empty());
  const std::size_t original_dropped_count = edited.report.dropped.size();
  ASSERT_GT(original_dropped_count, 0U);

  // Edit sequence name, first media title, and first video clip timing.
  ASSERT_EQ(edited.sequences.size(), 1U);
  edited.sequences[0].name = "video maquetas 2 - Qassimz Cut";
  edited.media[1].name = "1. TEASER_GRADED.mp4";
  bool patched_video_clip = false;
  for (track& trk : edited.sequences[0].tracks) {
    if (trk.kind == track_kind::video && !trk.clips.empty()) {
      trk.clips[0].start_ticks = 254016000000LL;   // 1.0 s
      trk.clips[0].end_ticks = 1524096000000LL;    // 6.0 s
      patched_video_clip = true;
      break;
    }
  }
  ASSERT_TRUE(patched_video_clip);

  // Save back to gzipped .prproj and re-open through the verified reader.
  const auto saved = write_prproj(edited);
  ASSERT_TRUE(saved.has_value()) << saved.error().message;
  ASSERT_GT(saved.value().size(), 1000U);

  const auto reopened = read_prproj(saved.value());
  ASSERT_TRUE(reopened.has_value()) << reopened.error().message;
  const timeline_project& dst = reopened.value();

  ASSERT_EQ(dst.sequences.size(), 1U);
  EXPECT_EQ(dst.sequences[0].name, "video maquetas 2 - Qassimz Cut");
  ASSERT_EQ(dst.media.size(), 3U);
  EXPECT_EQ(dst.media[1].name, "1. TEASER_GRADED.mp4");

  bool verified_clip = false;
  for (const track& trk : dst.sequences[0].tracks) {
    if (trk.kind == track_kind::video && !trk.clips.empty()) {
      EXPECT_EQ(trk.clips[0].start_ticks, 254016000000LL);
      EXPECT_EQ(trk.clips[0].end_ticks, 1524096000000LL);
      verified_clip = true;
      break;
    }
  }
  EXPECT_TRUE(verified_clip);

  // All opaque Premiere classes and base64 blobs survived round-trip intact.
  EXPECT_EQ(dst.report.dropped.size(), original_dropped_count);
}

TEST(InterchangePrproj, WritesFreshPrprojWithLumetriColorAndRoundTrips) {
  timeline_project fresh;
  fresh.name = "Qassimz Export to Premiere";
  fresh.media.push_back(media_ref{
      .id = "media-hero-1",
      .name = "HeroShot.mov",
      .path = "/media/HeroShot.mov",
      .duration_ticks = frames_to_ticks(240, rational_rate{24, 1}).value(),
  });

  sequence seq;
  seq.id = "seq-main";
  seq.name = "Main Timeline";
  seq.fps = rational_rate{24, 1};

  track v1;
  v1.kind = track_kind::video;
  v1.index = 0;
  v1.name = "V1";
  clip_item vc;
  vc.id = "vclip-1";
  vc.name = "Hero Shot Graded";
  vc.media_id = "media-hero-1";
  vc.start_ticks = frames_to_ticks(0, seq.fps).value();
  vc.end_ticks = frames_to_ticks(96, seq.fps).value();
  vc.in_ticks = frames_to_ticks(12, seq.fps).value();
  vc.out_ticks = frames_to_ticks(108, seq.fps).value();
  vc.effects.push_back(effect_ref{
      .id = "lumetri-1",
      .name = "Lumetri Color",
      .enabled = true,
      .numeric_params =
          {
              effect_param_ref{
                  .name = "Exposure", .value = 0.75, .parameter_id = ""},
              effect_param_ref{
                  .name = "Contrast", .value = 22.0, .parameter_id = ""},
              effect_param_ref{
                  .name = "Temperature", .value = 15.0, .parameter_id = ""},
              effect_param_ref{
                  .name = "Saturation", .value = 112.0, .parameter_id = ""},
          },
  });
  v1.clips.push_back(std::move(vc));
  seq.tracks.push_back(std::move(v1));
  fresh.sequences.push_back(std::move(seq));

  const auto bytes = write_prproj(fresh);
  ASSERT_TRUE(bytes.has_value()) << bytes.error().message;

  const auto parsed = read_prproj(bytes.value());
  ASSERT_TRUE(parsed.has_value()) << parsed.error().message;
  const timeline_project& dst = parsed.value();
  ASSERT_EQ(dst.sequences.size(), 1U);
  EXPECT_EQ(dst.sequences[0].name, "Main Timeline");
  EXPECT_EQ(dst.sequences[0].fps.num, 24);
  EXPECT_EQ(dst.sequences[0].fps.den, 1);
  ASSERT_EQ(dst.media.size(), 1U);
  EXPECT_EQ(dst.media[0].name, "HeroShot.mov");

  ASSERT_GE(dst.sequences[0].tracks.size(), 1U);
  ASSERT_EQ(dst.sequences[0].tracks[0].clips.size(), 1U);
  const clip_item& rclip = dst.sequences[0].tracks[0].clips[0];
  EXPECT_EQ(rclip.name, "Hero Shot Graded");
  EXPECT_EQ(rclip.start_ticks, frames_to_ticks(0, rational_rate{24, 1}).value());
  EXPECT_EQ(rclip.end_ticks, frames_to_ticks(96, rational_rate{24, 1}).value());
  EXPECT_EQ(rclip.in_ticks, frames_to_ticks(12, rational_rate{24, 1}).value());
  EXPECT_EQ(rclip.out_ticks, frames_to_ticks(108, rational_rate{24, 1}).value());
  ASSERT_EQ(rclip.effects.size(), 1U);
  EXPECT_EQ(rclip.effects[0].name, "Lumetri Color");
  EXPECT_EQ(rclip.effects[0].numeric_params.size(), 4U);
  // Lumetri Color parameters automatically mapped into a qcore-color preset JSON.
  EXPECT_NE(rclip.color_preset_json.find("\"exposure\""), std::string::npos);
  EXPECT_NE(rclip.color_preset_json.find("\"contrast\""), std::string::npos);
  EXPECT_NE(rclip.color_preset_json.find("\"white_balance\""), std::string::npos);
  EXPECT_NE(rclip.color_preset_json.find("\"colour_intensity\""), std::string::npos);
}


// ---------------------------------------------------------------------------
// Round-trip preservation on a real Premiere project (sanitised fixture).
// The owner's decision 1 says a save with no edits returns the file unchanged;
// these tests hold the writer to that at the byte level, and hold an edited
// save to changing only what it meant to change.
// ---------------------------------------------------------------------------

TEST(InterchangePrproj, SanitisedFixtureOpensWithItsMeasuredCounts) {
  const std::vector<std::uint8_t> bytes = read_sanitised_fixture();
  const auto res = read_prproj(bytes);
  ASSERT_TRUE(res.has_value()) << res.error().message;
  const timeline_project& proj = res.value();

  EXPECT_EQ(proj.source_format, "prproj");
  EXPECT_EQ(proj.source_version, "3");
  EXPECT_EQ(proj.name, "Sequence 01");
  ASSERT_EQ(proj.sequences.size(), 2U);
  EXPECT_EQ(proj.media.size(), 28U);

  std::size_t video_tracks = 0;
  std::size_t audio_tracks = 0;
  std::size_t video_clips = 0;
  std::size_t audio_clips = 0;
  std::size_t effects = 0;
  for (const sequence& seq : proj.sequences) {
    for (const track& trk : seq.tracks) {
      if (trk.kind == track_kind::video) {
        video_tracks += 1;
        video_clips += trk.clips.size();
      } else {
        audio_tracks += 1;
        audio_clips += trk.clips.size();
      }
      for (const clip_item& clip : trk.clips) {
        effects += clip.effects.size();
      }
    }
  }
  EXPECT_EQ(video_tracks, 5U);
  EXPECT_EQ(audio_tracks, 5U);
  EXPECT_EQ(video_clips, 37U);
  EXPECT_EQ(audio_clips, 27U);
  EXPECT_EQ(effects, 31U);
  // Arabic media paths survive as UTF-8: 24 of the 27 distinct paths in this
  // project carry an Arabic directory name.
  std::size_t arabic_paths = 0;
  for (const media_ref& m : proj.media) {
    if (m.path.find("\xd9\x85\xd8\xb4\xd8\xb1\xd9\x88\xd8\xb9") !=
        std::string::npos) {
      arabic_paths += 1;
    }
  }
  EXPECT_EQ(arabic_paths, 24U);
}

TEST(InterchangePrproj, NoEditSaveReturnsTheIdenticalFile) {
  const std::vector<std::uint8_t> bytes = read_sanitised_fixture();
  const auto opened = read_prproj(bytes);
  ASSERT_TRUE(opened.has_value()) << opened.error().message;

  const auto saved = write_prproj(opened.value());
  ASSERT_TRUE(saved.has_value()) << saved.error().message;
  // Byte identity of the whole file, gzip container included: opening a
  // project and saving it without edits gives Premiere the file it wrote.
  EXPECT_EQ(saved.value(), bytes);
}

TEST(InterchangePrproj, UneditedSaveAddsNoParameterValues) {
  // Regression for the name-keyed patch: one Opacity component carries two
  // parameters both displayed as "Blend Mode" - ParameterID 2 states
  // CurrentValue 18 and ParameterID 3 states none. Matching by name wrote 18
  // into ParameterID 3 on a save that changed nothing.
  const std::vector<std::uint8_t> bytes = read_sanitised_fixture();
  const auto opened = read_prproj(bytes);
  ASSERT_TRUE(opened.has_value()) << opened.error().message;

  const auto saved = write_prproj(opened.value());
  ASSERT_TRUE(saved.has_value()) << saved.error().message;

  const auto before = parse_xml(opened.value().preserved_prproj_xml);
  const auto reread = read_prproj(saved.value());
  ASSERT_TRUE(reread.has_value()) << reread.error().message;

  EXPECT_EQ(count_occurrences(opened.value().preserved_prproj_xml,
                              "<CurrentValue>"),
            count_occurrences(reread.value().preserved_prproj_xml,
                              "<CurrentValue>"));

  const auto reparsed = parse_xml(reread.value().preserved_prproj_xml);
  ASSERT_TRUE(reparsed.has_value()) << reparsed.error().message;
  ASSERT_TRUE(before.has_value());
  // The second Blend Mode parameter still states no value at all.
  std::size_t id3_params = 0;
  std::size_t id3_with_value = 0;
  for (const xml_node& element : reparsed.value().children) {
    if (element.tag != "VideoComponentParam") {
      continue;
    }
    if (element.child_text("ParameterID") != "3") {
      continue;
    }
    id3_params += 1;
    if (element.find_child("CurrentValue") != nullptr) {
      id3_with_value += 1;
    }
  }
  EXPECT_GT(id3_params, 0U);
  EXPECT_EQ(id3_with_value, 0U);
}

TEST(InterchangePrproj, EditedSaveChangesOnlyTheSpansItMeantToChange) {
  const std::vector<std::uint8_t> bytes = read_sanitised_fixture();
  const auto opened = read_prproj(bytes);
  ASSERT_TRUE(opened.has_value()) << opened.error().message;
  timeline_project edited = opened.value();

  ASSERT_EQ(edited.sequences.size(), 2U);
  edited.sequences[0].name = "Sequence 01 (edited)";
  ASSERT_EQ(edited.media.size(), 28U);
  edited.media[1].name = "edited-title.mp4";
  bool clip_edited = false;
  bool param_edited = false;
  for (track& trk : edited.sequences[0].tracks) {
    if (trk.kind != track_kind::video || trk.clips.empty()) {
      continue;
    }
    trk.clips[0].start_ticks = 254016000000LL;
    clip_edited = true;
    break;
  }
  ASSERT_TRUE(clip_edited);
  for (sequence& seq : edited.sequences) {
    for (track& trk : seq.tracks) {
      for (clip_item& clip : trk.clips) {
        for (effect_ref& eff : clip.effects) {
          for (effect_param_ref& param : eff.numeric_params) {
            // ParameterID 2 is the Blend Mode that states a value and no
            // keyframes, so a value written here is a value the file owns.
            if (!param_edited && param.parameter_id == "2") {
              param.value = 20.0;
              param_edited = true;
            }
          }
        }
      }
    }
  }
  ASSERT_TRUE(param_edited);

  const auto saved = write_prproj(edited);
  ASSERT_TRUE(saved.has_value()) << saved.error().message;
  const auto reread = read_prproj(saved.value());
  ASSERT_TRUE(reread.has_value()) << reread.error().message;

  EXPECT_EQ(reread.value().sequences[0].name, "Sequence 01 (edited)");
  EXPECT_EQ(reread.value().media[1].name, "edited-title.mp4");
  bool clip_verified = false;
  for (const track& trk : reread.value().sequences[0].tracks) {
    if (trk.kind == track_kind::video && !trk.clips.empty()) {
      EXPECT_EQ(trk.clips[0].start_ticks, 254016000000LL);
      clip_verified = true;
      break;
    }
  }
  EXPECT_TRUE(clip_verified);

  // Byte level: the document differs only where a value was replaced. A
  // structural walk names every differing path, and there are exactly four.
  const auto before = parse_xml(opened.value().preserved_prproj_xml);
  const auto after = parse_xml(reread.value().preserved_prproj_xml);
  ASSERT_TRUE(before.has_value());
  ASSERT_TRUE(after.has_value());
  std::vector<std::string> differences;
  collect_differences(before.value(), after.value(), "", differences);
  ASSERT_EQ(differences.size(), 4U) << [&] {
    std::string joined;
    for (const std::string& d : differences) {
      joined += d + " ";
    }
    return joined;
  }();
  // The edited bytes are the only bytes that moved: the size delta equals the
  // sum of the four replacements and nothing else.
  const long long delta =
      static_cast<long long>(reread.value().preserved_prproj_xml.size()) -
      static_cast<long long>(opened.value().preserved_prproj_xml.size());
  const long long expected_delta =
      static_cast<long long>(std::string("Sequence 01 (edited)").size()) -
      static_cast<long long>(std::string("Sequence 01").size()) +
      static_cast<long long>(std::string("edited-title.mp4").size()) -
      static_cast<long long>(std::string("sample-music.mp3").size()) +
      static_cast<long long>(std::string("254016000000").size()) -
      static_cast<long long>(std::string("0").size()) +
      static_cast<long long>(std::string("20").size()) -
      static_cast<long long>(std::string("18").size());
  EXPECT_EQ(delta, expected_delta);
}

TEST(InterchangePrproj, KeyframedParameterIsRefusedAndTheFileStaysIdentical) {
  const std::vector<std::uint8_t> bytes = read_sanitised_fixture();
  const auto opened = read_prproj(bytes);
  ASSERT_TRUE(opened.has_value()) << opened.error().message;
  const auto root = parse_xml(opened.value().preserved_prproj_xml);
  ASSERT_TRUE(root.has_value());

  timeline_project edited = opened.value();
  bool edited_one = false;
  for (sequence& seq : edited.sequences) {
    for (track& trk : seq.tracks) {
      for (clip_item& clip : trk.clips) {
        for (effect_ref& eff : clip.effects) {
          for (effect_param_ref& param : eff.numeric_params) {
            if (edited_one) {
              continue;
            }
            const xml_node* element =
                component_param(root.value(),
                                {.component_id = eff.id,
                                 .parameter_id = param.parameter_id});
            if (element == nullptr) {
              continue;
            }
            const xml_node* keyframes = element->find_child("Keyframes");
            if (keyframes == nullptr || keyframes->text.empty()) {
              continue;
            }
            // A parameter whose element states a keyframe list this model does
            // not own: writing a value beside it would contradict the file.
            param.value = param.value + 1.0;
            edited_one = true;
          }
        }
      }
    }
  }
  ASSERT_TRUE(edited_one) << "fixture states no keyframed parameter";

  import_report report;
  const auto saved = write_prproj(edited, report);
  ASSERT_TRUE(saved.has_value()) << saved.error().message;
  EXPECT_EQ(saved.value(), bytes);
  bool refused = false;
  for (const import_finding& finding : report.dropped) {
    if (finding.kind == "prproj_keyframes_not_modelled") {
      refused = true;
    }
  }
  EXPECT_TRUE(refused);
}

TEST(InterchangePrproj, DeletingAnObjectRemovesOnlyItsSpan) {
  const std::vector<std::uint8_t> bytes = read_sanitised_fixture();
  const auto opened = read_prproj(bytes);
  ASSERT_TRUE(opened.has_value()) << opened.error().message;
  timeline_project edited = opened.value();
  ASSERT_GE(edited.media.size(), 3U);

  const std::string removed_id = edited.media[2].id;
  edited.removed_object_ids.push_back(removed_id);
  const auto saved = write_prproj(edited);
  ASSERT_TRUE(saved.has_value()) << saved.error().message;

  const auto reread = read_prproj(saved.value());
  ASSERT_TRUE(reread.has_value()) << reread.error().message;
  EXPECT_EQ(reread.value().media.size(), opened.value().media.size() - 1U);
  EXPECT_EQ(reread.value().preserved_prproj_xml.find(
                "ObjectUID=\"" + removed_id + "\""),
            std::string::npos);

  // The rest of the document is the original with exactly that element's span
  // removed, and nothing else.
  const std::string& source = opened.value().preserved_prproj_xml;
  const std::string& result = reread.value().preserved_prproj_xml;
  const std::size_t begin = source.find("ObjectUID=\"" + removed_id + "\"");
  ASSERT_NE(begin, std::string::npos);
  const std::size_t element_begin = source.rfind('<', begin);
  const std::size_t element_end = source.find("</Media>", begin);
  ASSERT_NE(element_begin, std::string::npos);
  ASSERT_NE(element_end, std::string::npos);
  std::string expected = source;
  expected.erase(element_begin, element_end + std::string("</Media>").size() -
                                    element_begin);
  EXPECT_EQ(result, expected);
}

TEST(InterchangePrproj, NewerPremiereVersionIsParsedAndRecordedNotRefused) {
  const std::vector<std::uint8_t> bytes = read_sanitised_fixture();
  const auto opened = read_prproj(bytes);
  ASSERT_TRUE(opened.has_value()) << opened.error().message;

  // A file from a newer Premiere: same graph, Version="4". The reader must
  // parse what it knows and record the rest rather than refuse the file.
  timeline_project newer = opened.value();
  const std::size_t pos = newer.preserved_prproj_xml.find(
      "<PremiereData Version=\"3\">");
  ASSERT_NE(pos, std::string::npos);
  newer.preserved_prproj_xml.replace(pos, 26, "<PremiereData Version=\"4\">");
  newer.preserved_prproj_gzip.clear();

  const auto saved = write_prproj(newer);
  ASSERT_TRUE(saved.has_value()) << saved.error().message;
  const auto reread = read_prproj(saved.value());
  ASSERT_TRUE(reread.has_value()) << reread.error().message;
  EXPECT_EQ(reread.value().source_version, "4");
  EXPECT_EQ(reread.value().media.size(), 28U);

  bool recorded = false;
  for (const import_finding& finding : reread.value().report.dropped) {
    if (finding.kind == "prproj_newer_version") {
      recorded = true;
    }
  }
  EXPECT_TRUE(recorded);

}


// ---------------------------------------------------------------------------
// Media availability (owner decision 3): a project opens, and the report says
// what its media actually is - missing file, media the project generates, or
// an item the project already states offline.
// ---------------------------------------------------------------------------

TEST(InterchangePrproj, MediaAvailabilitySeparatesMissingFromGenerated) {
  const std::vector<std::uint8_t> bytes = read_sanitised_fixture();
  const auto opened = read_prproj(bytes);
  ASSERT_TRUE(opened.has_value()) << opened.error().message;
  timeline_project project = opened.value();
  ASSERT_EQ(project.media.size(), 28U);

  // A machine that has none of this project's drives.
  report_media_availability(project, [](std::string_view) { return false; });
  ASSERT_EQ(project.report.media.size(), 28U);

  std::size_t missing = 0;
  std::size_t generated = 0;
  std::size_t present = 0;
  std::size_t no_path = 0;
  std::size_t offline = 0;
  std::size_t missing_findings = 0;
  for (const media_status& status : project.report.media) {
    switch (status.state) {
      case media_availability::missing:
        missing += 1;
        break;
      case media_availability::generated:
        generated += 1;
        break;
      case media_availability::present:
        present += 1;
        break;
      case media_availability::no_path:
        no_path += 1;
        break;
      case media_availability::stated_offline:
        offline += 1;
        break;
      case media_availability::unchecked:
        break;
    }
  }
  // Two of the 28 are generated media whose "path" is a packed FourCC, not a
  // file. Reporting 28 missing would be a lie about two clips that are fine.
  EXPECT_EQ(missing, 26U);
  EXPECT_EQ(generated, 2U);
  EXPECT_EQ(present, 0U);
  EXPECT_EQ(no_path, 0U);
  EXPECT_EQ(offline, 0U);
  for (const import_finding& finding : project.report.dropped) {
    if (finding.kind == "media_missing") {
      missing_findings += 1;
    }
  }
  EXPECT_EQ(missing_findings, 26U);

  // The generated items are named rather than left as opaque numbers.
  bool black_video = false;
  bool graphic = false;
  for (const media_status& status : project.report.media) {
    if (status.state != media_availability::generated) {
      continue;
    }
    EXPECT_FALSE(status.generated_type.empty());
    if (status.generated_label == "Black Video") {
      black_video = true;
      EXPECT_EQ(status.generated_type, "BLAK");
    }
    if (status.generated_label == "Graphic") {
      graphic = true;
      EXPECT_EQ(status.generated_type, "GRFV");
    }
  }
  EXPECT_TRUE(black_video);
  EXPECT_TRUE(graphic);

  // The same project on a machine that has every file: nothing missing.
  timeline_project resolved = opened.value();
  report_media_availability(resolved, [](std::string_view) { return true; });
  std::size_t still_missing = 0;
  for (const media_status& status : resolved.report.media) {
    if (status.state == media_availability::missing) {
      still_missing += 1;
    }
  }
  EXPECT_EQ(still_missing, 0U);
  // Generated media is generated whether or not a file happens to exist at
  // that "path", so the count does not move.
  std::size_t still_generated = 0;
  for (const media_status& status : resolved.report.media) {
    if (status.state == media_availability::generated) {
      still_generated += 1;
    }
  }
  EXPECT_EQ(still_generated, 2U);
}

TEST(InterchangePrproj, StatedOfflineAndMissingPathAreTheirOwnAnswers) {
  timeline_project project;
  project.media.push_back(media_ref{
      .id = "offline-1",
      .name = "Already offline",
      .path = "/media/offline.mov",
      .duration_ticks = 0,
      .offline_stated = true,
  });
  project.media.push_back(media_ref{
      .id = "nopath-1",
      .name = "No path",
      .path = "",
      .duration_ticks = 0,
  });
  project.media.push_back(media_ref{
      .id = "proxy-1",
      .name = "Has a proxy",
      .path = "/media/proxy.mov",
      .duration_ticks = 0,
      .proxy_stated = true,
  });

  report_media_availability(project, [](std::string_view) { return false; });
  ASSERT_EQ(project.report.media.size(), 3U);
  EXPECT_EQ(project.report.media[0].state, media_availability::stated_offline);
  EXPECT_EQ(project.report.media[1].state, media_availability::no_path);
  EXPECT_EQ(project.report.media[2].state, media_availability::missing);
  EXPECT_TRUE(project.report.media[2].proxy_stated);
  // An item the project already states offline is not reported as news.
  std::size_t findings = 0;
  for (const import_finding& finding : project.report.dropped) {
    if (finding.kind == "media_missing") {
      findings += 1;
    }
  }
  EXPECT_EQ(findings, 1U);
}

TEST(InterchangePrproj, GeneratedMediaPathDecodesToItsFourCC) {
  // The decoder returns the four characters by value and allocates nothing, so
  // it is genuinely noexcept; the string is built here, in the caller.
  const auto decode = [](std::string_view path) {
    const auto code = decode_generated_media_path(path);
    return code.has_value() ? std::string(code->data(), code->size())
                            : std::string{};
  };
  EXPECT_EQ(decode("1112293707"), "BLAK");
  EXPECT_EQ(decode("1196574294"), "GRFV");
  EXPECT_EQ(generated_media_label("BLAK"), "Black Video");
  EXPECT_EQ(generated_media_label("GRFV"), "Graphic");
  // A path that is a path is not generated media, and an unknown code still
  // decodes rather than being special-cased away.
  EXPECT_TRUE(decode("F:\\media\\clip.mov").empty());
  EXPECT_TRUE(decode("").empty());
  EXPECT_TRUE(decode("12345").empty());
  // An unknown code still decodes; it just has no friendly name, so it reports
  // as generated media with its code rather than falling into "missing".
  EXPECT_EQ(decode("1413567567"), "TATO");
  EXPECT_TRUE(generated_media_label(decode("1413567567")).empty());
}

}  // namespace
