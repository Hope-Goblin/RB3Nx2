// SPDX-License-Identifier: GPL-2.0-only
// XEX fields follow ReXGlue 0.10.1 xex2_info.h. Only the clear, basic
// sparse format is supported. XEX words are big-endian, PE fields little-endian.
#include "xex.h"
#include "../rexfs/mount.h"
#include <algorithm>
#include <cstring>
#include <memory>
#include <new>
#include <string_view>
#include <vector>

namespace band3::nx2::image {
namespace {
using Bytes = std::span<const uint8_t>;
using File = rexfs::Stream;
constexpr size_t kHeaderLimit = 65536;
constexpr uint32_t kTitle = 0x45410914, kTimestamp = 0x4e60c7fe;
constexpr uint32_t kExec = 0x20000000, kWritable = 0x80000000;
constexpr uint32_t kDiscard = 0x02000000;
constexpr uint32_t kSectionBytes = 40;
constexpr size_t kPEPrefix = 1024;

bool contains(size_t capacity, size_t offset, size_t size) {
    return offset <= capacity && size <= capacity - offset;
}

uint32_t be(Bytes bytes, size_t pos) {
    return uint32_t(bytes[pos]) << 24 | uint32_t(bytes[pos + 1]) << 16 |
           uint32_t(bytes[pos + 2]) << 8 | uint32_t(bytes[pos + 3]);
}
uint16_t le16(Bytes bytes, size_t pos) {
    return uint16_t(bytes[pos]) | uint16_t(bytes[pos + 1]) << 8;
}
uint32_t le(Bytes bytes, size_t pos) {
    return le16(bytes, pos) | uint32_t(le16(bytes, pos + 2)) << 16;
}
bool read(File& file, size_t at, uint8_t* out, size_t size) {
    size_t got = 0;
    return file.Read(at, out, size, &got) && got == size;
}

struct Block {
    uint32_t data, zeros;
};
struct Plan {
    size_t header_size{};
    std::vector<Block> blocks;
    std::array<uint8_t, kPEPrefix> prefix{};
    // Executable sections must be materialized, not supplied by a hole.
    bool initialized(size_t start, size_t size) const {
        size_t written = 0;
        for (const Block b : blocks) {
            written += b.data;
            if (start + size <= written) return true;
            if (b.zeros && start < written + b.zeros) return false;
            written += b.zeros;
        }
        return false;
    }
};

Error parse(File& file, Plan& plan, Info& info) {
    std::array<uint8_t, 24> first{};
    if (!read(file, 0, first.data(), first.size())) return Error::Read;
    if (be(first,0) != 0x58455832 || be(first,4) != 1) return Error::Header;
    const uint32_t header_size = be(first,8), security = be(first,16), count = be(first,20);
    if (count > 128 || header_size > kHeaderLimit || header_size < 24 + count * 8 ||
        header_size > file.size()) return Error::Header;
    std::vector<uint8_t> h(header_size);
    std::copy(first.begin(), first.end(), h.begin());
    if (!read(file, first.size(), h.data()+first.size(), h.size()-first.size())) return Error::Read;
    const size_t table_end = 24 + count * 8;
    if (security < table_end || !contains(h.size(), security, 0x184)) return Error::Header;
    const size_t security_size = be(h, security);
    if (security_size < 0x184 || !contains(h.size(), security, security_size)) return Error::Header;
    const size_t records = security + security_size;
    auto area = [&](size_t at, size_t n) {
        return at >= records && at%4 == 0 && contains(h.size(), at, n);
    };
    uint32_t fmt=0, tls=0, check=0, identity=0;
    for (uint32_t i=0; i<count; ++i) {
        const auto key=be(h,24+8*i), value=be(h,28+8*i);
        for (uint32_t j=0; j<i; ++j)
            if (key==be(h,24+8*j)) return Error::Header;
        switch (key) {
            case 0x000003ff: fmt=value; break;
            case 0x00010100: info.entry_point=value; break;
            case 0x00010201: info.image_base=value; break;
            case 0x00018002: check=value; break;
            case 0x00020104: tls=value; break;
            case 0x00020200: info.stack_size=value; break;
            case 0x00040006: identity=value; break;
        }
    }
    if (!area(fmt,8) || !area(identity,24) || !area(tls,16) || !area(check,8))
        return Error::Header;
    if (h[fmt+4] || h[fmt+5]) return Error::Encrypted;
    if (h[fmt+6] || h[fmt+7]!=1) return Error::Compression;
    info.title_id=be(h,identity+12);
    info.version=be(h,identity+4);
    info.timestamp=be(h,check+4);
    if (info.title_id!=kTitle || info.version!=0x501 || info.timestamp!=kTimestamp)
        return Error::Title;
    info.image_size=be(h,security+4);
    info.tls_slots=be(h,tls);
    if (info.image_base!=kImageBase || info.image_size!=kImageSize ||
        be(h,security+0x110)!=kImageBase || info.entry_point!=kEntryPoint ||
        info.stack_size!=0x40000 || info.tls_slots!=64 ||
        be(h,tls+4) || be(h,tls+8) || be(h,tls+12)) return Error::Layout;
    const uint32_t pages=be(h,security+0x180);
    if (pages>info.pages.size() || pages*24 > security_size-0x184) return Error::Pages;
    size_t index=0;
    for (uint32_t n=0; n<pages; ++n) {
        const uint32_t descriptor=be(h,security+0x184+24*n);
        const uint32_t kind=descriptor & 15, run=descriptor>>4;
        if (!run || kind<1 || kind>3 || !contains(info.pages.size(),index,run))
            return Error::Pages;
        std::fill_n(info.pages.begin()+index,run,Page(kind));
        index+=run;
    }
    if (index!=info.pages.size()) return Error::Pages;
    const uint32_t fmt_size=be(h,fmt);
    if (fmt_size<16 || fmt_size%8 || !area(fmt,fmt_size)) return Error::Blocks;
    plan.header_size=header_size;
    info.block_count=(fmt_size-8)/8;
    plan.blocks.reserve(info.block_count);
    uint64_t packed=0, expanded=0;
    for (size_t i=0; i<info.block_count; ++i) {
        const Block b{be(h,fmt+8+i*8),be(h,fmt+12+i*8)};
        if (!b.data && !b.zeros) return Error::Blocks;
        packed+=b.data;
        expanded+=uint64_t(b.data)+b.zeros;
        if (expanded>kImageSize) return Error::Blocks;
        plan.blocks.push_back(b);
    }
    if (expanded!=kImageSize || packed!=file.size()-header_size ||
        plan.blocks.front().data<kPEPrefix) return Error::Blocks;
    info.stored_bytes=uint32_t(packed);
    info.zero_bytes=uint32_t(expanded-packed);
    if (!read(file, header_size, plan.prefix.data(), plan.prefix.size())) return Error::Read;
    return Error::None;
}

Error executable(const Plan& plan, Info& info) {
    const Bytes pe(plan.prefix);
    if (le16(pe,0)!=0x5a4d) return Error::Executable;
    const size_t nt=le(pe,60);
    if (nt<64 || !contains(pe.size(),nt,24+224) ||
        le(pe,nt)!=0x4550 || le16(pe,nt+4)!=0x1f2 || !(le16(pe,nt+22)&0x100) ||
        le(pe,nt+8)!=kTimestamp || le16(pe,nt+20)!=224) return Error::Executable;
    const size_t opt=nt+24;
    if (le16(pe,opt)!=0x10b || le16(pe,opt+68)!=14 || le(pe,opt+28)!=kImageBase ||
        le(pe,opt+16)!=kEntryPoint-kImageBase || le(pe,opt+60)!=kPEPrefix ||
        le(pe,opt+72)!=info.stack_size || le(pe,opt+92)<4) return Error::Executable;
    // The PE's SizeOfImage includes discarded sections. The XEX describes
    // the actual allocation and already lays out the content by virtual RVA.
    const uint32_t exception=le(pe,opt+120), exception_size=le(pe,opt+124);
    if (!exception_size || !contains(kImageSize,exception,exception_size) ||
        !plan.initialized(exception,exception_size)) return Error::Executable;
    info.exception_address=kImageBase+exception;
    info.exception_size=exception_size;
    const uint32_t count=le16(pe,nt+6);
    if (!count || count>info.sections.size() ||
        !contains(pe.size(),opt+224,count*kSectionBytes)) return Error::Sections;
    uint32_t previous=kPEPrefix, first=kImageSize, last=0;
    bool entry=false, pdata=false;
    for (uint32_t i=0; i<count; ++i) {
        const size_t at=opt+224+i*kSectionBytes;
        const auto size=le(pe,at+8), rva=le(pe,at+12), flags=le(pe,at+36);
        if (!size || rva<previous) return Error::Sections;
        // Ignore the part of the original file's relocation table that no
        // longer fits the fixed-base XEX. Never expose its offset to callers.
        if (!contains(kImageSize,rva,size)) {
            if (i+1==count && (flags&kDiscard) && !(flags&(kExec|kWritable)) &&
                std::memcmp(pe.data()+at,".reloc\0\0",8)==0) {
                ++info.discarded_sections;
                continue;
            }
            return Error::Sections;
        }
        previous=rva+size;
        if ((flags&kExec) && (flags&kWritable)) return Error::Sections;
        const Page expected=(flags&kExec)?Page::Code:(flags&kWritable)?Page::Data:Page::ReadOnly;
        // .idata is writable during import binding. The XEX classifies its
        // page as read-only for subsequent use. Preserve the final page type.
        const bool imports=rva==0xe60000 && size==0x528 && expected==Page::Data &&
                           std::memcmp(pe.data()+at,".idata\0\0",8)==0;
        for (uint32_t page=rva/kPageSize; page<=(previous-1)/kPageSize; ++page)
            if (info.pages[page]!=expected && !(imports && info.pages[page]==Page::ReadOnly))
                return Error::Pages;
        if (flags&kExec) {
            if (rva%4 || size%4 || !plan.initialized(rva,size)) return Error::Sections;
            first=std::min(first,rva);
            last=std::max(last,previous);
            if (rva<=kEntryPoint-kImageBase && kEntryPoint-kImageBase<previous) entry=true;
        }
        if (expected==Page::ReadOnly && rva<=exception &&
            exception+exception_size<=previous) pdata=true;
        auto& s=info.sections[info.section_count++];
        std::memcpy(s.name.data(),pe.data()+at,8);
        s.address=kImageBase+rva;
        s.size=size;
        s.flags=flags;
    }
    if (!pdata || !entry || kImageBase+first!=kCodeBase || last-first!=kCodeSize)
        return Error::Layout;
    info.code_base=kImageBase+first;
    info.code_size=last-first;
    return Error::None;
}

Result run(const std::filesystem::path& path, std::span<std::byte> destination,
           bool stage) noexcept {
    if (stage && (!destination.data() || destination.size()<kImageSize)) return {Error::Storage};
    try {
        const auto leaf=path.filename().u8string();
        if (leaf.empty() || leaf.find(u8':')!=leaf.npos || leaf.find(u8'\\')!=leaf.npos)
            return {Error::Open};
        const rexfs::Mount root(path.has_parent_path()?path.parent_path():std::filesystem::path("."));
        auto file=root.Open(std::string_view(reinterpret_cast<const char*>(leaf.data()),leaf.size()));
        if (!file) return {Error::Open};
        Plan plan;
        Info info;
        if (auto e=parse(*file,plan,info); e!=Error::None) return {e};
        if (auto e=executable(plan,info); e!=Error::None) return {e};
        if (stage) {
            std::unique_ptr<uint8_t[]> scratch(new uint8_t[kImageSize]);
            size_t src=plan.header_size, dest=0;
            for (const Block b:plan.blocks) {
                if (b.data && !read(*file,src,scratch.get()+dest,b.data)) return {Error::Read};
                src+=b.data;
                dest+=b.data;
                if (b.zeros) std::memset(scratch.get()+dest,0,b.zeros);
                dest+=b.zeros;
            }
            if (dest!=kImageSize || src!=file->size() ||
                std::memcmp(scratch.get(),plan.prefix.data(),plan.prefix.size())!=0)
                return {Error::Read};
            std::memcpy(destination.data(),scratch.get(),kImageSize);
        }
        return {Error::None,info};
    } catch (const std::bad_alloc&) { return {Error::Allocation}; }
      catch (...) { return {Error::Read}; }
}
} // namespace

Result Inspect(const std::filesystem::path& file) noexcept { return run(file,{},false); }
Result Stage(const std::filesystem::path& file,std::span<std::byte> destination) noexcept {
    return run(file,destination,true);
}

const char* Describe(Error error) noexcept {
    switch(error) {
        case Error::None: return "Executable layout verified";
        case Error::Open: return "Cannot open the executable";
        case Error::Read: return "Executable unreadable or changed during staging";
        case Error::Header: return "Invalid XEX2 header";
        case Error::Encrypted: return "Requires an unencrypted Xbox executable";
        case Error::Compression: return "Requires XEX basic compression";
        case Error::Title: return "Expected Rock Band 3 TU5 or Deluxe";
        case Error::Layout: return "Executable layout differs from the generated code";
        case Error::Pages: return "XEX page layout is inconsistent";
        case Error::Blocks: return "Incomplete or invalid XEX blocks";
        case Error::Executable: return "Invalid Xbox PE image";
        case Error::Sections: return "Invalid Xbox section range";
        case Error::Storage: return "Image storage is too small";
        case Error::Allocation: return "Insufficient memory to stage image";
    }
    return "Unknown image error";
}
} // namespace band3::nx2::image
