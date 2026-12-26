// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <cstdint>

namespace band3::nx2::teardown {
inline constexpr std::uint32_t kSystem=176,kQueue=16032,kHead=16;
// Big-endian guest word. bytes(address) returns its host bytes or null.
template<class Bytes>
std::uint32_t Word(const Bytes& bytes,std::uint32_t at){
    const std::uint8_t* p=bytes(at);
    return p?std::uint32_t(p[0])<<24|std::uint32_t(p[1])<<16|std::uint32_t(p[2])<<8|p[3]:0;
}
// Whether the engine's filter queue has an entry. It is a linked list with a
// spent node at its head. The first word of a node is the next node.
// A structure that cannot be read counts as pending, so the title decides.
template<class Bytes>
bool Pending(const Bytes& bytes,std::uint32_t engine){
    const auto queue=Word(bytes,engine+kQueue);
    const auto head=queue?Word(bytes,queue+kHead):0;
    if(!head || !bytes(head))return true;
    return Word(bytes,head)!=0;
}
}
