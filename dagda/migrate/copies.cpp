//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/migrate/copies.h"

namespace dagda::migrate {

bool CopyCountReport::names(std::string_view) const { return false; }

std::string CopyCountReport::summary() const { return {}; }

CopyCountReport count_copies(const std::vector<std::filesystem::path>&, const CopyCountOptions&) { return {}; }

}  // namespace dagda::migrate
