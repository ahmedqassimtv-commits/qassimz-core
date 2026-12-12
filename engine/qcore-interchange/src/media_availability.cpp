// qcore::interchange::media_availability — reports what a project's media
// items actually are (owner decision 3).
//
// The reader records what the file states and touches no disk. This pass adds
// what the caller can know about the paths, and answers three questions per
// item rather than one: is it a file, is it media the project generates, or
// does the file already say it is offline. A single "file not found" answer
// would report a project's own offline marker back to the user as news, and
// would call black video and titles missing when they never had a file.
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

#include <sys/stat.h>

#include "qcore/interchange/formats.hpp"

namespace qcore::interchange {
namespace {

[[nodiscard]] bool all_digits(std::string_view text) noexcept {
  if (text.empty() || text.size() > 10) {
    return false;
  }
  for (const char c : text) {
    if (c < '0' || c > '9') {
      return false;
    }
  }
  return true;
}

}  // namespace

std::optional<std::array<char, 4>> decode_generated_media_path(
    std::string_view path) noexcept {
  if (!all_digits(path)) {
    return std::nullopt;
  }
  std::uint64_t packed = 0;
  for (const char c : path) {
    packed = packed * 10U + static_cast<std::uint64_t>(c - '0');
    if (packed > 0xFFFFFFFFULL) {
      return std::nullopt;
    }
  }
  // A generated item states its type as four characters packed into 32 bits,
  // most significant byte first: 1112293707 is 0x424C414B, "BLAK". Anything outside printable ASCII is not that.
  std::array<char, 4> decoded{};
  for (int shift = 24, slot = 0; shift >= 0; shift -= 8, ++slot) {
    const auto byte = static_cast<unsigned char>((packed >> shift) & 0xFFU);
    if (byte < 0x20U || byte > 0x7EU) {
      return std::nullopt;
    }
    decoded[static_cast<std::size_t>(slot)] = static_cast<char>(byte);
  }
  return decoded;
}

std::string_view generated_media_label(std::string_view fourcc) noexcept {
  // The codes a real project has been seen to state. An unknown code is still
  // generated media, and the caller reports it with its code rather than
  // guessing a name.
  static constexpr std::array<std::pair<std::string_view, std::string_view>, 2>
      kLabels{{
          {"BLAK", "Black Video"},
          {"GRFV", "Graphic"},
      }};
  for (const auto& [code, label] : kLabels) {
    if (code == fourcc) {
      return label;
    }
  }
  return {};
}

media_resolver local_filesystem_resolver() {
  return [](std::string_view path) {
    if (path.empty()) {
      return false;
    }
    const std::string text(path);
    struct stat info {};
    return ::stat(text.c_str(), &info) == 0;
  };
}

void report_media_availability(timeline_project& project,
                               const media_resolver& resolver) {
  project.report.media.clear();
  project.report.media.reserve(project.media.size());

  for (const media_ref& media : project.media) {
    media_status status;
    status.media_id = media.id;
    status.name = media.name;
    status.path = media.path;
    status.proxy_stated = media.proxy_stated;
    status.render_stated = media.render_stated;

    if (media.offline_stated) {
      // The project already says so. Repeating it as "missing" would tell the
      // user something they know, in words that suggest this reader found it.
      status.state = media_availability::stated_offline;
    } else if (media.path.empty()) {
      status.state = media_availability::no_path;
    } else {
      if (const auto code = decode_generated_media_path(media.path);
          code.has_value()) {
        const std::string fourcc(code->data(), code->size());
        status.state = media_availability::generated;
        status.generated_type = fourcc;
        const std::string_view label = generated_media_label(fourcc);
        status.generated_label = label.empty()
                                     ? ("generated media '" + fourcc + "'")
                                     : std::string(label);
      } else if (resolver && resolver(media.path)) {
        status.state = media_availability::present;
      } else {
        status.state = media_availability::missing;
      }
    }

    if (status.state == media_availability::missing) {
      project.report.record_dropped(import_finding{
          .kind = "media_missing",
          .location = "Media/" + media.id,
          .detail = "'" + media.path +
                    "' was not found where the project says it is; the project "
                    "opens, the clip keeps its place on the timeline, and the "
                    "media needs relinking",
      });
    }

    project.report.media.push_back(std::move(status));
  }
}

}  // namespace qcore::interchange
