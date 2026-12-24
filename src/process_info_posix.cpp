#ifndef _WIN32

#include "src/process_info.h"

#include <fstream>
#include <system_error>

#ifdef __APPLE__
#include <crt_externs.h>
#include <mach-o/dyld.h>
#include <cstdint>
#endif

namespace band3 {
#ifdef __SWITCH2__
// 2026-12-21. Horizon has no procfs. Retain the loader's initial args.
namespace { std::vector<std::string> nxArgs; }
void CaptureProcessArgs(int argc, char** argv) {
    nxArgs.clear();
    for(int i=0;argv && i<argc && argv[i];i++)nxArgs.emplace_back(argv[i]);
}
#endif

std::vector<std::string> ProcessArgs() {
    std::vector<std::string> args;
#ifdef __SWITCH2__
    return nxArgs;
#elif defined(__APPLE__)
    const int argc = *_NSGetArgc();
    char** argv = *_NSGetArgv();
    for (int i = 0; i < argc && argv && argv[i]; i++) args.emplace_back(argv[i]);
#else
    std::ifstream cmdline("/proc/self/cmdline", std::ios::binary);
    for (std::string arg; std::getline(cmdline, arg, '\0');) args.push_back(std::move(arg));
#endif
    return args;
}

std::filesystem::path ProcessExecutable() {
    std::error_code ec;
#ifdef __SWITCH2__
    if (nxArgs.empty() || !nxArgs.front().starts_with("sdmc:/")) return {};
    return std::filesystem::path(nxArgs.front()).lexically_normal();
#elif defined(__APPLE__)
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);  // the size it needs
    std::string path(size, '\0');
    if (size == 0 || _NSGetExecutablePath(path.data(), &size) != 0) return {};
    path.resize(path.find('\0') == std::string::npos ? path.size() : path.find('\0'));
    std::filesystem::path resolved = std::filesystem::canonical(path, ec);
    return ec ? std::filesystem::path(path) : resolved;
#else
    std::filesystem::path path = std::filesystem::read_symlink("/proc/self/exe", ec);
    return ec ? std::filesystem::path() : path;
#endif
}

}  // namespace band3

#endif
