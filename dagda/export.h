//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

/// @file
/// @brief The mark on what libdagda exports.
///
/// The library builds with hidden visibility, so only what carries DAGDA_EXPORT is
/// part of its ABI: the classes and free functions of the installed headers, and what
/// the installed test fixtures need. `tools/ci.sh exports` fails on any other symbol,
/// and `tools/ci.sh abi` holds a patch release to the last release of its minor.
/// Hand-written, as Dannan's `dannan/export.h`, so the installed tree has no generated header.

/// Exports a class or a free function from libdagda.
#define DAGDA_EXPORT __attribute__((visibility("default")))
