#include "token_load_test_inputs.hpp"

std::string OpaqueTokenText(const char* seed) {
  return std::string(seed);
}

std::vector<std::uint8_t> OpaqueTokenBytes(
    std::initializer_list<std::uint8_t> bytes) {
  return std::vector<std::uint8_t>(bytes);
}
