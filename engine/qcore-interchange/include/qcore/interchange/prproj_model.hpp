// qcore::interchange::prproj_model — a .prproj read into the qcore-project
// model (ORDER 65 §4.4 item 3, Stage E).
//
// The reader in this module produces qcore::project objects instead of the
// flat timeline_project alone.
//
// What the model keeps: every element that states an ObjectID or ObjectUID,
// with its class, its name, the parameters it states (keyed by Premiere's own
// ParameterID, or by the Param slot Index when the file states no id), the
// base64 payloads, and every tag with how often it appears (tag_counts).
//
// What it does not keep, and does say: content it recognises but does not
// type is recorded in the timeline's import_report with its tag and location -
// keyframe lists (prproj_keyframes_not_modelled), clip objects no track item
// reaches (prproj_offtimeline_clip), empty <Sequence> markers, unknown
// classes, and every failure to parse an id, a value or a blob. Content it
// does not recognise at all is counted in tag_counts and carried unchanged in
// preserved_prproj_xml, which is the document the writer splices into; that
// is the guarantee, and the report is the map of what the model can edit.
//
// Dependency: qcore-interchange (L3) includes qcore-project (L3). ORDER 65
// §4.4 item 3 names that same-layer dependency ("the .prproj reader produces
// qcore-project objects"), which is what §2.2 requires of a same-layer edge.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "qcore/interchange/model.hpp"
#include "qcore/project/keyframe.hpp"
#include "qcore/project/object.hpp"
#include "qcore/project/property.hpp"
#include "qcore/result.hpp"

namespace qcore::interchange {

// One binary value the file holds as base64, kept with the hash the file
// states for it. Nothing here recomputes the hash and nothing decodes the
// payload's meaning: a class that claims the blob does that.
struct prproj_blob {
  // The element's tag, e.g. "ModificationState".
  std::string tag;
  // Where in the document the element sits, e.g.
  // "PremiereData/ClipProjectItem/ObjectID=12/ModificationState".
  std::string location;
  // The payload, decoded from base64, and the file's own BinaryHash string.
  project::blob_value value;
  // The row of the object that holds the blob, when the blob sits inside one.
  project::object_table::index owner = 0;
  bool has_owner = false;
};

// A property the file marks time-varying, with the keyframes it states. The
// track is keyed by the object's row and the property id, which is the same
// key qcore-doc's document uses (ORDER 65 item 3, document.hpp). It lives
// here rather than in qcore-project because the model's own vocabulary is one
// value per property; a reader that kept only that value would lose every
// keyframe but the first.
struct prproj_keyframe_track {
  project::object_table::index object = 0;
  project::property_id property{};
  project::keyframe_track track;
};

// What one .prproj read produced in the project model.
//
// The counts are the fixture's own numbers, printed and asserted by
// tests/test_interchange_prproj_model.cpp. ORDER 65 §6 Stage E is explicit
// that the dossier's 1,065 objects / 40 classes / 534 tags come from a
// different template and are not expected values for this fixture.
struct prproj_model {  // NOLINT(bugprone-exception-escape) -- the pinned 22.1.8 reports the implicit default constructor at this class line, through the frame chain unordered_map -> object_table -> prproj_model: constructing the object_table member can allocate (unordered_map -> _Hash -> _Assign_grow -> allocate -> _Throw_bad_array_new_length), and the implicit constructor is treated as noexcept because the MSVC STL marks those constructors noexcept, so a bad_alloc here would terminate; an explicit noexcept(false) declaration on object_table was tried on CI (PR #118) and did not clear either finding, because the check reports the class's implicit constructor whatever the explicit exception specification says (REG-170; the same false positive as REG-165's object and property_set, BASE_AUDIT rows 1 and 5)
  // Every object the file states, addressable by either reference style.
  project::object_table objects;
  // Distinct ClassID strings, in the order the document first states them.
  std::vector<std::string> class_ids;
  // Every tag in the document with how many times it appears, sorted by tag.
  std::vector<std::pair<std::string, std::size_t>> tag_counts;
  // Every base64 payload with the hash the file stated for it.
  std::vector<prproj_blob> blobs;
  // Every keyframe track the file states, one per time-varying property.
  std::vector<prproj_keyframe_track> keyframe_tracks;
  // Elements under <PremiereData> (the root itself is not counted).
  std::size_t element_count = 0;
  // ObjectRef and ObjectURef attributes anywhere in the document.
  std::size_t reference_count = 0;
  // References that name no row in `objects`.
  std::size_t unresolved_references = 0;
  // Objects the file addresses by numeric id, by GUID, and by both.
  std::size_t numeric_objects = 0;
  std::size_t guid_objects = 0;
  std::size_t dual_objects = 0;
  // The flat view the rest of the tree already reads, unchanged.
  timeline_project timeline;

  [[nodiscard]] std::size_t object_count() const noexcept {
    return objects.size();
  }
  [[nodiscard]] std::size_t class_count() const noexcept {
    return class_ids.size();
  }
  [[nodiscard]] std::size_t tag_count() const noexcept {
    return tag_counts.size();
  }
  [[nodiscard]] std::size_t blob_count() const noexcept { return blobs.size(); }
};

// Reads a gzip-compressed .prproj into the model. The flat timeline view is
// filled by the existing read_prproj(), which this calls, so the audited
// reader keeps its exact behaviour in the same change.
[[nodiscard]] qcore::result<prproj_model> read_prproj_model(
    std::span<const std::uint8_t> gzip_bytes);

// Reads already-inflated .prproj XML into the model, with `timeline` left
// empty. This is the entry point the model tests use, so they do not have to
// build a gzip container to exercise the mapping.
[[nodiscard]] qcore::result<prproj_model> read_prproj_model_xml(
    std::string_view xml);

}  // namespace qcore::interchange
