// Local fixture tests: describe every real .aex in QASSIMZ_AEX_FIXTURES_DIR.
//
// These tests never run in CI. ORDER 66 section 8.3 keeps every Adobe binary
// out of the repository and out of any artifact, so the fixtures live in a
// gitignored directory on the owner's machine, this target is not part of any
// CI preset, and CMake registers these tests only when at least one fixture is
// present (engine/qcore-plugin/CMakeLists.txt). The source is compiled in
// every preset so it cannot rot.
#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <string>
#include <vector>

#include "qcore/plugin/aex/module.hpp"

#ifndef QASSIMZ_AEX_FIXTURES_DIR
#error "QASSIMZ_AEX_FIXTURES_DIR must name the local fixture directory"
#endif

namespace {

namespace fs = std::filesystem;

using qcore::plugin::aex::describe_file;
using qcore::plugin::aex::module_description;

std::vector<fs::path> local_fixtures() {
  std::vector<fs::path> paths;
  const fs::path directory{QASSIMZ_AEX_FIXTURES_DIR};
  if (!fs::is_directory(directory)) {
    return paths;
  }
  for (const fs::directory_entry& entry : fs::directory_iterator(directory)) {
    if (!entry.is_regular_file()) {
      continue;
    }
    if (entry.path().extension() == ".aex") {
      paths.push_back(entry.path());
    }
  }
  std::sort(paths.begin(), paths.end());
  return paths;
}

void print_description(const module_description& module) {
  std::cout << "fixture: " << module.path << "\n"
            << "  size: " << module.size_bytes << "\n"
            << "  machine: 0x" << std::hex << module.machine << std::dec
            << (module.is_64_bit ? " (PE32+)" : " (PE32)") << "\n"
            << "  family: " << qcore::plugin::aex::to_string(module.family) << "\n"
            << "  reason: " << module.family_reason << "\n";
  for (const auto& entry : module.exports) {
    std::cout << "  export: " << entry.name << " (ordinal " << entry.ordinal
              << ", rva 0x" << std::hex << entry.rva << std::dec << ")\n";
  }
  std::cout << "  metadata entry: "
            << (module.metadata_entry.has_value() ? module.metadata_entry->name
                                                  : std::string("<none>"))
            << "\n";
  std::cout << "  pipl: " << (module.pipl.has_value() ? "present" : "absent")
            << "\n";
  for (const auto& resource : module.resources) {
    std::cout << "  resource: "
              << (resource.type_kind == qcore::plugin::aex::resource_name_kind::named
                      ? resource.type_name
                      : std::to_string(resource.type_id))
              << " size " << resource.size << "\n";
  }
  for (const auto& [key, value] : module.version_strings) {
    std::cout << "  version: " << key << " = " << value << "\n";
  }
  std::cout << "  effect name: " << module.effect_name << "\n"
            << "  effect category: " << module.effect_category << "\n"
            << "  declared parameters: " << module.parameters.size() << "\n"
            << "  label table entries: " << module.parameter_labels.size()
            << "\n";
  for (const auto& label : module.parameter_labels) {
    std::cout << "  label[" << label.table_index << "]: " << label.text << "\n";
  }
  std::cout << "  note: " << module.parameters_note << "\n";
}

TEST(AexFixture, DescribesEveryLocalPlugin) {
  const std::vector<fs::path> fixtures = local_fixtures();
  ASSERT_FALSE(fixtures.empty())
      << "no .aex fixture in " << QASSIMZ_AEX_FIXTURES_DIR
      << "; the local target is meant to run only where a fixture exists";
  for (const fs::path& path : fixtures) {
    const auto described = describe_file(path.string());
    ASSERT_TRUE(described.has_value())
        << path << ": " << described.error().to_string();
    const module_description& module = described.value();
    print_description(module);
    EXPECT_GT(module.size_bytes, 0U) << path;
    EXPECT_FALSE(module.exports.empty()) << path;
    // Every real Adobe effect module exports its metadata entry.
    EXPECT_TRUE(module.metadata_entry.has_value()) << path;
  }
}

TEST(AexFixture, EveryPluginCarriesTheSameProductVersionFamily) {
  const std::vector<fs::path> fixtures = local_fixtures();
  ASSERT_FALSE(fixtures.empty());
  for (const fs::path& path : fixtures) {
    const auto described = describe_file(path.string());
    ASSERT_TRUE(described.has_value());
    const auto& strings = described.value().version_strings;
    const auto company = strings.find("CompanyName");
    ASSERT_NE(company, strings.end()) << path;
    EXPECT_EQ(company->second, "Adobe") << path;
    EXPECT_NE(strings.find("ProductVersion"), strings.end()) << path;
  }
}

}  // namespace
