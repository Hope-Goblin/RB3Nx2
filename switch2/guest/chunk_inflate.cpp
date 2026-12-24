// SPDX-License-Identifier: GPL-2.0-only
// TU5's chunk worker supplies complete raw DEFLATE blocks. Decode a
// prefix of each ordinary data run using the guest's own Huffman tables.
// Keep the block terminator and the final token in the translated loop.
#include "../guestmem/exports.h"
#include <rex/ppc/context.h>
#include <bit>
#include <cstring>

namespace {
using B=uint8_t;
using U=uint32_t;
using band3::nx2::guestmem::ServiceBytes;
U word(const B* p){
    U n;
    std::memcpy(&n,p,4);
    return std::byteswap(n);
}
bool overlap(const B* a,U n,const B* b,U m){
    return a<b+m && b<a+n;
}
struct Table {
    const B* entries{};
    U mask{},size{};
    bool bind(B* base,U address,U root,const B* output,U cap){
        if((address&3) || !root || root>511 || (root&(root+1)))return false;
        mask=root;
        // A fixed table may end on a page boundary. Keep its root usable.
        size=1024;
        entries=ServiceBytes(base,address,size*4);
        if(!entries){
            size=mask+1;
            entries=ServiceBytes(base,address,size*4);
        }
        return entries && !overlap(entries,size*4,output,cap);
    }
};
struct Cursor {
    const B* p;
    U hold,bits;
    void byte(){
        hold|=U(*p++)<<bits;
        bits+=8;
    }
    U take(U n){
        const U value=hold&((1u<<n)-1);
        hold>>=n;bits-=n;
        return value;
    }
    // The original loop fetches TWO bytes for a code with fewer than
    // 15 buffered bits. Match that read-ahead at every token boundary.
    bool code(const Table& table,U& op,U& value){
        if(bits<15){byte();byte();}
        U index=hold&table.mask;
        for(unsigned level=0;level<2;++level){
            if(index>=table.size)return false;
            const B* entry=table.entries+4*index;
            op=entry[0];
            const U width=entry[1];
            value=U(entry[2])<<8|entry[3];
            if(!width || width>15 || width>bits)return false;
            take(width);
            if(!op || (op&0x10))return true;
            if(op>15 || op>bits)return false; // including block end and errors
            index=value+(hold&((1u<<op)-1));
        }
        return false;
    }
    bool extra(U n,U& value,const B* end){
        while(bits<n){
            if(p>=end)return false;
            byte();
        }
        value+=take(n);
        return true;
    }
};
void copyRun(B* out,U dist,U count){
    // A match can refer to bytes emitted earlier in the same match.
    if(dist==1){std::memset(out,out[-1],count);return;}
    if(dist>=count){std::memcpy(out,out-dist,count);return;}
    std::memcpy(out,out-dist,dist);
    U done=dist;
    while(done<count){
        U piece=done<count-done?done:count-done;
        std::memcpy(out+done,out,piece);
        done+=piece;
    }
}
}

// Enter once immediately BEFORE loc_82B57890. Subsequent iterations,
// all other zlib users and all window-backed matches stay with TU5.
extern "C" bool nx2_chunk_inflate_prefix(PPCContext& c,B* base) noexcept {
    const U sp=c.r1.u32;
    if(!base || sp<144 || sp>UINT32_MAX-480 || c.r3.u32!=sp+400 ||
       c.r11.u64>7 || c.r10.u64>>c.r11.u32 || c.r20.u32 ||
       c.r30.u64>=c.r23.u64 || c.r23.u64>UINT32_MAX-6 ||
       c.r24.u64>c.r8.u64 || c.r8.u64>=c.r18.u64 || c.r18.u64>UINT32_MAX-258)
        return false;
    // Saved return addresses: inflate_fast -> inflate -> DecompressMem
    // -> ChunkStream::DecompressChunk. The guest allocator owns the
    // stream, destination, decode tables and any asynchronous completion.
    auto* stack=ServiceBytes(base,sp-144,624);
    if(!stack || word(stack+136)!=0x82b5555c || word(stack+456)!=0x827cf984 ||
       word(stack+616)!=0x827ca8a0)return false;
    const U size=c.r23.u32-c.r30.u32+5,cap=c.r18.u32-c.r24.u32+257;
    if(size<32 || cap>0x1000000 || size>0x1000000)return false;
    auto* input=ServiceBytes(base,c.r30.u32+1,size);
    auto* first=ServiceBytes(base,c.r24.u32+1,cap);
    auto* state=ServiceBytes(base,c.r9.u32,84);
    if(!input || !first || !state || overlap(stack,624,input,size) ||
       overlap(stack,624,first,cap) || overlap(state,84,first,cap))return false;
    Table literals{},distances{};
    if(!literals.bind(base,c.r25.u32,c.r21.u32,first,cap) ||
       !distances.bind(base,c.r26.u32,c.r22.u32,first,cap))return false;
    Cursor current{input,c.r10.u32,c.r11.u32};
    B* out=first+(c.r8.u32-c.r24.u32);
    B* const begin=out;
    const auto* end=input+size;
    const auto* limit=first+cap-257;
    // The compressed bytes often reside at the end of the very same
    // allocation. Never change unread bytes or the decoder's look-ahead.
    const bool inPlace=overlap(first,cap,input,size);
    if(inPlace && input<=begin)return false;
    for(;;){
        auto next=current;
        U op,value;
        if(!next.code(literals,op,value))break;
        U amount=1,dist=0;
        if(op){
            if(op>21 || !next.extra(op&15,value,end) || value<3 || value>258)break;
            amount=value;
            if(end-next.p<2 || !next.code(distances,op,dist) || op<16 || op>29 ||
               !next.extra(op&15,dist,end) || !dist || dist>32768 || dist>U(out-first))
                break;
        }else if(value>255)break;
        // Leave a full iteration with >=6 bytes input and >=258 bytes
        // output. It writes the final PPC scratch registers and stack slot.
        if(end-next.p<6 || out+amount>=limit)break;
        if(inPlace && out<end && out+amount>next.p-(next.bits>>3))break;
        if(dist)copyRun(out,dist,amount);
        else *out=B(value);
        out+=amount;
        current=next;
    }
    if(out==begin)return false;
    c.r30.u64+=U(current.p-input);
    c.r8.u64+=U(out-begin);
    c.r10.u64=current.hold;
    c.r11.u64=current.bits;
    return true;
}
