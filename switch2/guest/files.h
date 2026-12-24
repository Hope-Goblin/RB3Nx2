// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "../guestmem/arena.h"
#include <filesystem>
namespace band3::nx2 {
// The disc mount remains read-only. Deluxe's root settings, modifiers and
// values DTA files can each use up to 1 MiB of RAM until UnbindFiles().
bool BindFiles(guestmem::Arena&, const std::filesystem::path& root);
void UnbindFiles();
}
