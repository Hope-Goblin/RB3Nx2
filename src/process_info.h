#pragma once

// The running process's command line and executable, off Windows: Linux reads
// them from /proc/self, macOS (which has no /proc) asks the C runtime and
// dyld. Windows code has GetCommandLineW and GetModuleFileNameW instead.

#ifndef _WIN32

#include <filesystem>
#include <string>
#include <vector>

namespace band3 {
#ifdef __SWITCH2__
// 2026-12-21. libounce supplies argv directly at startup.
void CaptureProcessArgs(int argc, char** argv);
#endif

// argv, the program's name first; empty when it can't be read
std::vector<std::string> ProcessArgs();

// the executable's absolute path, symbolic links resolved; empty when it
// can't be read. On Linux it follows the file if it has moved since it
// started (an update moves it into update/previous/); on macOS it's where it
// started from.
std::filesystem::path ProcessExecutable();

}  // namespace band3

#endif
