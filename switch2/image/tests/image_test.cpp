// SPDX-License-Identifier: GPL-2.0-only
// Synthetic, sparse XEX2 table fixtures. Optional user data is opened read-only.
#include "../xex.h"
#include <algorithm>
#include <cassert>
#include <cstring>
#include <fstream>
#include <iostream>
#include <vector>
namespace fs=std::filesystem;
using namespace band3::nx2::image;
using Bytes=std::vector<uint8_t>;

namespace {
constexpr size_t offset=0x400, sec=0x60, fmt=0x248, tls=0x278, id=0x288, stamp=0x2a0;
constexpr size_t nt=offset+0x80, opt=nt+24, sections=opt+224;
void be(Bytes& data, size_t pos, uint32_t n) {
    for(unsigned i=0;i<4;++i) data.at(pos+i)=uint8_t(n>>(24-8*i));
}
void le(Bytes& data, size_t pos, uint32_t n) {
    for(unsigned i=0;i<4;++i) data.at(pos+i)=uint8_t(n>>(8*i));
}
Bytes fixture() {
    Bytes b(offset+0x414);
    be(b,0,0x58455832); be(b,4,1); be(b,8,offset); be(b,16,sec); be(b,20,8);
    size_t record=24;
    auto field=[&](uint32_t tag,uint32_t val){be(b,record,tag);be(b,record+4,val);record+=8;};
    field(0x3ff,fmt);field(0x10100,kEntryPoint);field(0x10201,kImageBase);
    field(0x18002,stamp);field(0x20104,tls);field(0x20200,0x40000);
    field(0x40006,id);field(0x30000,0);
    be(b,id+4,0x501);be(b,id+12,0x45410914);be(b,stamp+4,0x4e60c7fe);be(b,tls,64);
    be(b,sec,0x1e4);be(b,sec+4,kImageSize);be(b,sec+0x110,kImageBase);be(b,sec+0x180,4);
    size_t at=sec+0x184;
    for (uint32_t d:{39*16+3,159*16+1,32*16+2,9*16+3}) {be(b,at,d);at+=24;}
    be(b,fmt,40);be(b,fmt+4,1);
    at=fmt+8;
    for (uint32_t length:{0x408,0x270000-0x408,4,0x83cd20-0x270004,
                          4,0xc5d00c-0x83cd24,4,0xef0000-0xc5d010}) {
        be(b,at,length);at+=4;
    }
    le(b,offset,0x5a4d);le(b,offset+60,0x80);
    le(b,nt,0x4550);le(b,nt+4,0x501f2);le(b,nt+8,0x4e60c7fe);le(b,nt+20,0x10200e0);
    le(b,opt,0x10b);le(b,opt+16,kEntryPoint-kImageBase);le(b,opt+28,kImageBase);
    le(b,opt+60,0x400);le(b,opt+68,14);le(b,opt+72,0x40000);le(b,opt+92,16);
    le(b,opt+120,0x400);le(b,opt+124,8);
    at=sections;
    auto section=[&](const char* name,uint32_t addr,uint32_t size,uint32_t flags){
        std::memcpy(b.data()+at,name,std::strlen(name));
        le(b,at+8,size);le(b,at+12,addr);le(b,at+36,flags);at+=40;
    };
    section(".pdata",0x400,8,0x40000040);
    section(".start",0x270000,4,0x60000020);
    section(".entry",0x83cd20,4,0x60000020);
    section(".last",0xc5d00c,4,0x60000020);
    section(".reloc",0xe70200,0x104098,0x42000040);
    for(unsigned n=0;n<20;++n)b[offset+0x400+n]=uint8_t(n+1);
    return b;
}

void synthetic(const fs::path& path){
    assert(!fs::exists(path));
    auto write=[&](const Bytes& data){
        std::ofstream output(path,std::ios::binary);
        output.write(reinterpret_cast<const char*>(data.data()),data.size());
        assert(output.good());
    };
    auto data=fixture();
    std::vector<std::byte> storage(kImageSize+32,std::byte{0xaf});
    auto dst=std::span(storage).subspan(16);
    assert(Inspect(path).error==Error::Open);
    write(data);
    assert(Stage(path,dst.first(kImageSize-1)).error==Error::Storage);
    auto r=Stage(path,dst);
    if(!r)std::cerr<<Describe(r.error)<<'\n';
    assert(r && r.info.block_count==4 && r.info.section_count==4 && r.info.discarded_sections==1);
    assert(storage.front()==std::byte{0xaf} && storage[15]==std::byte{0xaf} &&
           dst[kImageSize]==std::byte{0xaf} && dst[kImageSize-1]==std::byte{0});
    assert(dst[0x407]==std::byte{8} && dst[0x408]==std::byte{0});
    assert(dst[0x270000]==std::byte{9} && dst[0x83cd20]==std::byte{13} && dst[0xc5d00c]==std::byte{17});
    const auto previous=storage;
    auto reject=[&](const Bytes& bad,Error expected){
        write(bad);
        assert(Inspect(path).error==expected);
        assert(Stage(path,dst).error==expected);
        assert(storage==previous);
    };
    auto alter=[&](size_t at,uint32_t value,Error expected,bool little=false){
        auto bad=data;
        (little?le:be)(bad,at,value);
        reject(bad,expected);
    };
    alter(0,0,Error::Header);
    alter(8,0xffffffff,Error::Header);
    alter(16,0xfffffffc,Error::Header);
    alter(20,600,Error::Header);
    alter(28,0xffffffff,Error::Header);
    alter(32,0x3ff,Error::Header);
    alter(fmt+4,0x10001,Error::Encrypted);
    alter(fmt+4,2,Error::Compression);
    alter(fmt,0xfff8,Error::Blocks);
    alter(fmt+8,0xffffffff,Error::Blocks);
    alter(fmt+12,0,Error::Blocks);
    alter(id+12,0,Error::Title);
    alter(stamp+4,0,Error::Title);
    alter(36,0,Error::Layout);
    alter(sec+4,0xffff0000,Error::Layout);
    alter(sec+0x184,0xfffffffe,Error::Pages);
    alter(sec+0x184+24,159*16+2,Error::Pages);
    alter(offset+60,0xffffffff,Error::Executable,true);
    alter(nt+4,0xffff01f2,Error::Sections,true);
    alter(opt+28,0x81000000,Error::Executable,true);
    alter(opt+120,0xffffffff,Error::Executable,true);
    alter(sections+40+8,0xffffffff,Error::Sections,true);
    alter(sections+40+12,0x404,Error::Sections,true);
    alter(sections+40+36,0xe0000020,Error::Sections,true);
    alter(sections+4*40+36,0x40000040,Error::Sections,true);
    data.pop_back();
    reject(data,Error::Blocks);
    data.resize(10);
    reject(data,Error::Read);
    fs::remove(path);
    std::cout<<"PASS synthetic staging, bounds, invalid headers, sections, holes and atomic failure\n";
}
void local(const fs::path& path){
    const auto metadata=Inspect(path);
    if(!metadata)std::cerr<<Describe(metadata.error)<<'\n';
    assert(metadata);
    std::vector<std::byte> memory(kImageSize);
    const auto result=Stage(path,memory);
    assert(result);
    const auto& i=result.info;
    assert(i.entry_point==kEntryPoint && i.image_base==kImageBase && i.code_size==kCodeSize);
    assert(i.stored_bytes==0xd50000 && i.zero_bytes==0x1a0000 && i.block_count==3);
    assert(i.section_count==11 && i.discarded_sections==1);
    assert(i.exception_address==0x821f1600 && i.exception_size==0x70c28);
    assert(i.stack_size==0x40000 && i.tls_slots==64);
    std::ifstream source(path,std::ios::binary);
    source.seekg(0x3000);
    std::array<char,16384> buffer{};
    size_t at=0;
    auto match=[&](size_t bytes,size_t hole){
        while(bytes){
            const auto n=std::min(bytes,buffer.size());
            source.read(buffer.data(),n);
            assert(source.good() && std::memcmp(buffer.data(),memory.data()+at,n)==0);
            bytes-=n;at+=n;
        }
        for(size_t j=0;j<hole;++j)assert(memory[at++]==std::byte{0});
    };
    match(0x268000,0x8000);
    match(0xa50000,0x198000);
    match(0x98000,0);
    assert(at==memory.size() && source.peek()==std::ifstream::traits_type::eof());
    std::cout<<"PASS local image "<<at<<" bytes verified including all zero regions, "
             <<i.section_count<<" sections, entry 0x"<<std::hex<<i.entry_point<<std::dec<<"\n";
}
} // namespace
int main(int argc,char** argv) {
    if(argc<2)return 2;
    synthetic(fs::path(argv[1])/"fixture.xex");
    if(argc==3)local(argv[2]);
}
