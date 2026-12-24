// SPDX-License-Identifier: GPL-2.0-only
// Only enumerate pointers in this build's four startup tables in the
// locally staged image. Never follow one of these pointers on the host.
#include "image/xex.h"
#include <bit>
#include <cstdio>
#include <cstring>
#include <vector>
using namespace band3::nx2::image;
int main(int argc,char** argv) {
    if (argc!=2) return 2;
    std::vector<std::byte> stage(kImageSize);
    auto result=Stage(std::filesystem::absolute(argv[1]).lexically_normal(),stage);
    if (!result) {
        std::fprintf(stderr,"Stage failed. %s\n",Describe(result.error));
        return 1;
    }
    struct Table { uint32_t begin,end; };
    constexpr Table tables[]={
        {0x82c64400,0x82c6440c},
        {0x8212b488,0x8212b48c},
        {0x82c648f8,0x82c64908},
        {0x82c64410,0x82c648f4}
    };
    for (auto range:tables) {
        for (auto addr=range.begin; addr<range.end; addr+=4) {
            uint32_t entry;
            std::memcpy(&entry,stage.data()+(addr-kImageBase),sizeof(entry));
            entry=std::byteswap(entry);
            if (!entry) continue;
            if (entry<kCodeBase || entry-kCodeBase>=kCodeSize || entry%4) return 1;
            std::printf("%08x\n",entry);
        }
    }
}
