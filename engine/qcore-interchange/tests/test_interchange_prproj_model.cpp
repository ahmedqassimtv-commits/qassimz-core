// Tests for the .prproj reader's project-model pass (ORDER 65 §4.4 item 3,
// Stage E).
//
// The fixture numbers below are measured from tests/fixtures/test.prproj, not
// taken from the dossier: ORDER 65 §6 Stage E says the dossier's 1,065 objects
// / 40 classes / 534 tags come from a different template and are not expected
// values for this fixture. Every number here was printed by this reader and
// then asserted.
#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <string>
#include <vector>

#include "qcore/interchange/prproj_model.hpp"

namespace {

using namespace qcore::interchange;

namespace project = qcore::project;

[[nodiscard]] std::vector<std::uint8_t> read_fixture_bytes(
    const std::string& filename) {
  const std::string path =
      std::string(QASSIMZ_INTERCHANGE_FIXTURES_DIR) + "/" + filename;
  std::ifstream in(path, std::ios::binary);
  EXPECT_TRUE(in.is_open()) << "failed to open fixture: " << path;
  return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(in)),
                                   std::istreambuf_iterator<char>());
}

// The fixture's own numbers, printed by this reader.
constexpr std::size_t kFixtureObjects = 704;
constexpr std::size_t kFixtureNumericObjects = 684;
constexpr std::size_t kFixtureGuidObjects = 20;
constexpr std::size_t kFixtureClassIds = 60;
constexpr std::size_t kFixtureTags = 397;  // includes the root tag
constexpr std::size_t kFixtureElements = 7222;  // excludes the root element
constexpr std::size_t kFixtureReferences = 860;
constexpr std::size_t kFixtureBlobs = 3;

TEST(InterchangePrprojModel, FixtureParsesIntoTheModelWithItsOwnCounts) {
  const std::vector<std::uint8_t> bytes = read_fixture_bytes("test.prproj");
  ASSERT_GT(bytes.size(), 1000U);

  const auto res = read_prproj_model(bytes);
  ASSERT_TRUE(res.has_value()) << res.error().message;
  const prproj_model& model = res.value();

  EXPECT_EQ(model.object_count(), kFixtureObjects);
  EXPECT_EQ(model.numeric_objects, kFixtureNumericObjects);
  EXPECT_EQ(model.guid_objects, kFixtureGuidObjects);
  EXPECT_EQ(model.dual_objects, 0U);
  EXPECT_EQ(model.class_count(), kFixtureClassIds);
  EXPECT_EQ(model.tag_count(), kFixtureTags);
  EXPECT_EQ(model.element_count, kFixtureElements);
  EXPECT_EQ(model.reference_count, kFixtureReferences);

  // The flat view this change does not touch still arrives.
  EXPECT_EQ(model.timeline.source_format, "prproj");
  EXPECT_EQ(model.timeline.media.size(), 3U);
  EXPECT_EQ(model.timeline.sequences.size(), 1U);
}

TEST(InterchangePrprojModel, EveryReferenceInTheFixtureResolves) {
  const std::vector<std::uint8_t> bytes = read_fixture_bytes("test.prproj");
  const auto res = read_prproj_model(bytes);
  ASSERT_TRUE(res.has_value()) << res.error().message;
  // 831 ObjectRef plus 29 ObjectURef in this fixture, and not one dangling.
  EXPECT_EQ(res.value().unresolved_references, 0U);
}

TEST(InterchangePrprojModel, EveryBlobKeepsItsStatedHashAndItsBytes) {
  const std::vector<std::uint8_t> bytes = read_fixture_bytes("test.prproj");
  const auto res = read_prproj_model(bytes);
  ASSERT_TRUE(res.has_value()) << res.error().message;
  const prproj_model& model = res.value();

  ASSERT_EQ(model.blob_count(), kFixtureBlobs);
  for (const prproj_blob& blob : model.blobs) {
    EXPECT_FALSE(blob.value.hash.empty())
        << "blob at " << blob.location << " lost its BinaryHash";
    EXPECT_FALSE(blob.value.bytes.empty())
        << "blob at " << blob.location << " decoded to nothing";
    EXPECT_TRUE(blob.has_owner) << "blob at " << blob.location
                                << " is not inside an object";
    EXPECT_FALSE(blob.location.empty());
  }
}

TEST(InterchangePrprojModel, EveryDroppedFindingCarriesTagAndLocation) {
  const std::vector<std::uint8_t> bytes = read_fixture_bytes("test.prproj");
  const auto res = read_prproj_model(bytes);
  ASSERT_TRUE(res.has_value()) << res.error().message;
  for (const import_finding& finding : res.value().timeline.report.dropped) {
    EXPECT_FALSE(finding.kind.empty());
    EXPECT_FALSE(finding.location.empty());
  }
}

TEST(InterchangePrprojModel, TwoReferenceStylesToTheSameObjectResolveAlike) {
  // The fixture addresses every object by one style only (0 dual objects), so
  // this asserts the mapping itself on a document that states both ids on one
  // element: the two styles must land on one row.
  const std::string xml =
      "<PremiereData Version=\"3\">"
      "<Dual ObjectID=\"7\" ObjectUID=\"261f86e6-e0b0-48e5-a500-7313d68e2e4a\" "
      "ClassID=\"1c307a89-9318-47d7-a583-bf2553736543\"><Name>Both</Name></Dual>"
      "<Holder><Numeric ObjectRef=\"7\"/><Guid "
      "ObjectURef=\"261f86e6-e0b0-48e5-a500-7313d68e2e4a\"/></Holder>"
      "</PremiereData>";
  const auto res = read_prproj_model_xml(xml);
  ASSERT_TRUE(res.has_value()) << res.error().message;
  const prproj_model& model = res.value();

  ASSERT_EQ(model.object_count(), 1U);
  EXPECT_EQ(model.dual_objects, 1U);
  EXPECT_EQ(model.reference_count, 2U);
  EXPECT_EQ(model.unresolved_references, 0U);

  const auto by_number = model.objects.resolve(
      project::object_ref::numeric_ref(7U));
  const auto by_guid = model.objects.resolve(project::object_ref::guid_ref(
      project::class_id::parse("261f86e6-e0b0-48e5-a500-7313d68e2e4a")
          .value()));
  ASSERT_TRUE(by_number.has_value());
  ASSERT_TRUE(by_guid.has_value());
  EXPECT_EQ(by_number.value(), by_guid.value());
}

TEST(InterchangePrprojModel, ParametersWithAnIdBecomeProperties) {
  // The CC0 fixture states no ParameterID at all, so the property mapping is
  // exercised on a document that does state one. Without this test the mapping
  // would ship untested.
  const std::string xml =
      "<PremiereData Version=\"3\">"
      "<VideoComponentParam ObjectID=\"5\" "
      "ClassID=\"a714635e-a628-4b27-9d59-77eba47dbc1a\">"
      "<Name>Opacity</Name>"
      "<Param ParameterID=\"13\" ParameterControlType=\"2\">"
      "<Name>Opacity</Name><LowerBound>0</LowerBound>"
      "<UpperBound>100</UpperBound><UnitsString>%</UnitsString>"
      "<CurrentValue>75.5</CurrentValue>"
      "</Param>"
      "</VideoComponentParam>"
      "</PremiereData>";
  const auto res = read_prproj_model_xml(xml);
  ASSERT_TRUE(res.has_value()) << res.error().message;
  const prproj_model& model = res.value();
  ASSERT_EQ(model.object_count(), 1U);

  const project::object& object = model.objects.at(0);
  EXPECT_EQ(object.number, 5U);
  EXPECT_EQ(object.name, "Opacity");
  const project::property_set::entry* entry =
      object.properties.find(project::property_id{13U});
  ASSERT_NE(entry, nullptr);
  EXPECT_EQ(entry->definition.control, 2U);
  EXPECT_EQ(entry->definition.units, "%");
  EXPECT_TRUE(entry->definition.bounds.has_lower);
  EXPECT_TRUE(entry->definition.bounds.has_upper);
  EXPECT_EQ(entry->value.kind(), project::value_kind::real);
  EXPECT_DOUBLE_EQ(entry->value.as_real(), 75.5);
}

TEST(InterchangePrprojModel, StartKeyframeBecomesATrackAndTheSentinelDoesNot) {
  const std::string animated =
      "<PremiereData Version=\"3\">"
      "<AudioComponentParam ObjectID=\"9\" "
      "ClassID=\"a714635e-a628-4b27-9d59-77eba47dbc1a\">"
      "<Param ParameterID=\"21\" ParameterControlType=\"2\">"
      "<StartKeyframe>254016000000,0.25,0,0,0,0,0,0</StartKeyframe>"
      "</Param></AudioComponentParam></PremiereData>";
  const auto animated_res = read_prproj_model_xml(animated);
  ASSERT_TRUE(animated_res.has_value()) << animated_res.error().message;
  const prproj_model& model = animated_res.value();
  ASSERT_EQ(model.keyframe_tracks.size(), 1U);
  const prproj_keyframe_track& track = model.keyframe_tracks[0];
  EXPECT_EQ(track.property.value, 21U);
  ASSERT_EQ(track.track.size(), 1U);
  // 254,016,000,000 ticks is one second at the tree's tick base.
  EXPECT_EQ(track.track.keys()[0].ticks, 254016000000LL);
  EXPECT_DOUBLE_EQ(track.track.keys()[0].value.as_real(), 0.25);

  // -91,445,760,000,000,000 ticks is -100 hours: the file's way of saying the
  // property is not animated. It is not a keyframe and must not become a track.
  const std::string sentinel =
      "<PremiereData Version=\"3\">"
      "<AudioComponentParam ObjectID=\"10\" "
      "ClassID=\"a714635e-a628-4b27-9d59-77eba47dbc1a\">"
      "<Param ParameterID=\"22\" ParameterControlType=\"2\">"
      "<StartKeyframe>-91445760000000000,0.5,0,0,0,0,0,0</StartKeyframe>"
      "</Param></AudioComponentParam></PremiereData>";
  const auto sentinel_res = read_prproj_model_xml(sentinel);
  ASSERT_TRUE(sentinel_res.has_value()) << sentinel_res.error().message;
  EXPECT_TRUE(sentinel_res.value().keyframe_tracks.empty());
}


TEST(InterchangePrprojModel, FixturePropertiesAreRealAndMeasured) {
  // The property pass proven on the fixture itself, not only on hand-written
  // XML. The numbers are this reader's output on tests/fixtures/test.prproj,
  // measured after the pass learned to read the file's own parameter forms:
  // a component lists its parameters under <Params> as
  // <Param Index="n" ObjectRef="m"/>, and the referenced AudioComponentParam
  // element carries the fields. The fixture states 14 such parameters:
  // Balance four times (CurrentValue 0.5, StartKeyframe at the not-animated
  // sentinel), Volume five times (UnitsString dB, UpperBound
  // 5.6234130859375, no current value) and Mute five times.
  //
  // Tracks are zero, and that is the fixture's own statement, not a reader
  // gap: every StartKeyframe in the file sits at the sentinel position
  // -91445760000000000 ticks, every IsTimeVarying is false and every
  // KeyframeSetSize is 0, so the file contains no animated parameter. The
  // non-sentinel path that creates a track is proven by
  // StartKeyframeBecomesATrackAndTheSentinelDoesNot above.
  const std::vector<std::uint8_t> bytes = read_fixture_bytes("test.prproj");
  const auto res = read_prproj_model(bytes);
  ASSERT_TRUE(res.has_value()) << res.error().message;
  const prproj_model& model = res.value();

  EXPECT_EQ(model.object_count(), kFixtureObjects);

  std::size_t property_count = 0;
  std::size_t time_varying_count = 0;
  std::size_t balance_count = 0;
  std::size_t volume_count = 0;
  for (const project::object& object : model.objects.objects()) {
    property_count += object.properties.size();
    for (const auto& [id, entry] : object.properties.entries()) {
      (void)id;
      if (entry.definition.time_varying) {
        time_varying_count += 1;
      }
      // Balance: control type 2, stated value 0.5.
      if (entry.definition.control == 2U &&
          entry.value.kind() == project::value_kind::real &&
          entry.value.as_real() == 0.5) {
        balance_count += 1;
      }
      // Volume: decibel units and the file's own upper bound, value unstated.
      if (entry.definition.units == "dB") {
        volume_count += 1;
        EXPECT_TRUE(entry.definition.bounds.has_upper);
        EXPECT_DOUBLE_EQ(entry.definition.bounds.upper, 5.6234130859375);
        EXPECT_EQ(entry.value.kind(), project::value_kind::none);
      }
    }
  }
  EXPECT_GT(property_count, 0U);
  EXPECT_EQ(property_count, 14U);
  EXPECT_EQ(balance_count, 4U);
  EXPECT_EQ(volume_count, 5U);
  EXPECT_EQ(time_varying_count, 0U);
  EXPECT_TRUE(model.keyframe_tracks.empty());
}

TEST(InterchangePrprojModel, ParameterIdAsChildElementBecomesAProperty) {
  // The child-element form of ParameterID, which real files state: the id
  // is a <ParameterID> element inside the parameter element, not an
  // attribute on it.
  const std::string xml =
      "<PremiereData Version=\"3\">"
      "<VideoComponentParam ObjectID=\"6\" "
      "ClassID=\"a714635e-a628-4b27-9d59-77eba47dbc1a\">"
      "<Param><ParameterID>17</ParameterID>"
      "<ParameterControlType>2</ParameterControlType>"
      "<CurrentValue>42.5</CurrentValue>"
      "<StartKeyframe>508032000000,42.5,0,0,0,0,0,0</StartKeyframe>"
      "</Param></VideoComponentParam></PremiereData>";
  const auto res = read_prproj_model_xml(xml);
  ASSERT_TRUE(res.has_value()) << res.error().message;
  const prproj_model& model = res.value();
  ASSERT_EQ(model.object_count(), 1U);
  const project::property_set::entry* entry =
      model.objects.at(0).properties.find(project::property_id{17U});
  ASSERT_NE(entry, nullptr);
  EXPECT_DOUBLE_EQ(entry->value.as_real(), 42.5);
  // A non-sentinel StartKeyframe makes the property time-varying even
  // though the file states no IsTimeVarying at all.
  EXPECT_TRUE(entry->definition.time_varying);
  ASSERT_EQ(model.keyframe_tracks.size(), 1U);
  EXPECT_EQ(model.keyframe_tracks[0].track.keys()[0].ticks, 508032000000LL);
}

TEST(InterchangePrprojModel, ReadsAreStableAcrossTwoPasses) {
  const std::vector<std::uint8_t> bytes = read_fixture_bytes("test.prproj");
  const auto first = read_prproj_model(bytes);
  const auto second = read_prproj_model(bytes);
  ASSERT_TRUE(first.has_value());
  ASSERT_TRUE(second.has_value());
  ASSERT_EQ(first.value().object_count(), second.value().object_count());
  for (std::size_t i = 0; i < first.value().object_count(); ++i) {
    EXPECT_EQ(first.value().objects.at(i), second.value().objects.at(i))
        << "object " << i << " differs between two reads of the same bytes";
  }
  EXPECT_EQ(first.value().tag_counts, second.value().tag_counts);
  EXPECT_EQ(first.value().class_ids, second.value().class_ids);
}


TEST(InterchangePrprojModel, SanitisedRealProjectBuildsTheModel) {
  // The same reader on the real Premiere project in tests/fixtures (sanitised;
  // see tests/fixtures/README.md). The counts are this reader's output.
  const std::vector<std::uint8_t> bytes =
      read_fixture_bytes("prproj_two_sequences.prproj");
  const auto res = read_prproj_model(bytes);
  ASSERT_TRUE(res.has_value()) << res.error().message;
  const prproj_model& model = res.value();

  EXPECT_EQ(model.object_count(), 1223U);
  EXPECT_EQ(model.numeric_objects, 1122U);
  EXPECT_EQ(model.guid_objects, 101U);
  EXPECT_EQ(model.dual_objects, 0U);
  EXPECT_EQ(model.class_count(), 69U);
  EXPECT_EQ(model.tag_count(), 451U);
  EXPECT_EQ(model.element_count, 13338U);
  EXPECT_EQ(model.reference_count, 1900U);
  EXPECT_EQ(model.unresolved_references, 0U);
  EXPECT_EQ(model.blob_count(), 43U);

  std::size_t properties = 0;
  for (const project::object& object : model.objects.objects()) {
    properties += object.properties.size();
  }
  EXPECT_EQ(properties, 245U);

  // The model types no keyframe list, and says so: 23 parameters state one and
  // each is a finding, not a silent gap.
  EXPECT_TRUE(model.keyframe_tracks.empty());
  std::size_t keyframe_findings = 0;
  std::size_t unreferenced_clip_findings = 0;
  std::size_t empty_sequence_findings = 0;
  for (const import_finding& finding : model.timeline.report.dropped) {
    if (finding.kind == "prproj_keyframes_not_modelled") {
      keyframe_findings += 1;
    } else if (finding.kind == "prproj_offtimeline_clip") {
      unreferenced_clip_findings += 1;
    } else if (finding.kind == "prproj_empty_sequence_marker") {
      empty_sequence_findings += 1;
    }
  }
  EXPECT_EQ(keyframe_findings, 23U);
  EXPECT_EQ(unreferenced_clip_findings, 1U);
  EXPECT_EQ(empty_sequence_findings, 4U);

  // The flat view still arrives, unchanged.
  EXPECT_EQ(model.timeline.sequences.size(), 2U);
  EXPECT_EQ(model.timeline.media.size(), 28U);
}

}  // namespace
