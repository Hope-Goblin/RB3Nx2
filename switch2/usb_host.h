// SPDX-License-Identifier: GPL-2.0-only
// The Switch 2 form of usb:hs, one function for each command. It differs from
// the Switch 1's, which libounce's usbhs.c still speaks: that one ends the
// session on this console. The protocol was worked out by ignotusbucius
// (github.com/ignotusbucius/usbtool-ns2). This is the client of USB Pad 1.0,
// which has read a wired controller on the console.
#pragma once
#include <switch.h>

namespace band3::nx2::usb {
inline constexpr u32 kProfileBytes = 0x128;
inline constexpr u32 kPage = 0x1000;
inline constexpr Result kNothingOffered = 0x725;

struct Filter16 { u8 present, pad; u16 value; };
struct Filter8 { u8 present, value; };
struct Filter {
    Filter16 vendor, product, versionMin, versionMax;
    Filter8 deviceClass, deviceSubclass, deviceProtocol;
    Filter8 interfaceClass, interfaceSubclass, interfaceProtocol;
    u8 tail[4];
    u64 reserved;
};
static_assert(sizeof(Filter) == 0x28);

// kaiHEN hands every program a session on its own service proxy. The lookup
// has to go through it: the game this program runs in has no right to usb:hs.
Result Open(Service* root);
Result ToDomain(Service* root);
Result OpenClient(Service* root, const Filter& filter, Service* client);
Result StateEvent(Service* client, Handle* out);
// The interface on offer, or kNothingOffered.
Result Profile(Service* client, u8 (&profile)[kProfileBytes]);
Result Acquire(Service* client, u32 id, Service* interface);
Result OpenEndpoint(Service* interface, u8 address, u32 maxUrbs, Service* endpoint);
Result Bind(Service* endpoint, void* data, u32 dataBytes, u32 reportBytes, Handle reportMemory);
Result EndpointEvent(Service* endpoint, Handle* out);
Result Submit(Service* endpoint, u32 offset, u32 bytes, u32* id);
Result Cancel(Service* endpoint, u32 id);
void Close(Service* object);
} // namespace band3::nx2::usb
