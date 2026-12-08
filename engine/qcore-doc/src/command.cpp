#include "qcore/doc/command.hpp"

namespace qcore::doc {

bool command::merge_with(const command& /*other*/) {
    return false;
}

int command::merge_id() const noexcept {
    return kNoMergeId;
}

}  // namespace qcore::doc
