//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/heads/put_numbers.h"

namespace dagda::heads {

void PutNumbers::resume(const NodeId&, uint64_t) {}
uint64_t PutNumbers::given(const NodeId&) const { return 0; }
void PutNumbers::open(const PutNumber&) {}
void PutNumbers::close(const PutNumber&) noexcept {}
void PutNumbers::leave(const NodeId&) {}
HeadClock PutNumbers::closed(const std::optional<PutNumber>&) const { return {}; }

}  // namespace dagda::heads
