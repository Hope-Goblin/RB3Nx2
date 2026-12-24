// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <filesystem>
#include <string>
namespace band3::nx2 {
// The data-free build omits the private, locally generated module.
using GuestBoot = std::string (*)(const std::filesystem::path&);
struct GuestApi {
    GuestBoot boot;
    int (*highestFret)(unsigned);
    double (*tickToTime)(double,double);
    double (*timeToTick)(double,double);
};
inline const GuestApi* module=nullptr;
}
