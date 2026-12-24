// SPDX-License-Identifier: GPL-2.0-only
#ifdef __SWITCH2__
#include "usb_host.h"

namespace band3::nx2::usb {
namespace {
constexpr Result kNotAnObject = MAKERESULT(Module_Libnx, LibnxError_BadInput);

// The handle in the reply, copied or moved. Call right after the dispatch.
Result ReplyHandle(Result rc, Handle* out) {
    *out = INVALID_HANDLE;
    if (R_FAILED(rc)) return rc;
    const HipcResponse reply = hipcParseResponse(armGetTls());
    if (reply.num_copy_handles + reply.num_move_handles != 1) return kNotAnObject;
    *out = reply.num_copy_handles ? reply.copy_handles[0] : reply.move_handles[0];
    return 0;
}
Result Object(Result rc, Service* s) {
    return R_FAILED(rc) ? rc : serviceIsDomainSubservice(s) ? 0 : kNotAnObject;
}
} // namespace

Result Open(Service* root) { return smGetService(root, "usb:hs"); }
Result ToDomain(Service* root) {
    const Result rc = serviceConvertToDomain(root);
    return R_FAILED(rc) ? rc : serviceIsDomain(root) ? 0 : kNotAnObject;
}
Result OpenClient(Service* root, const Filter& filter, Service* client) {
    if (!serviceIsDomain(root)) return kNotAnObject;
    return Object(serviceDispatchIn(root, 0, filter,
        .in_num_handles = 1,
        .in_handles = {CUR_PROCESS_HANDLE},
        .out_num_objects = 1,
        .out_objects = client), client);
}
Result StateEvent(Service* client, Handle* out) {
    if (!serviceIsDomainSubservice(client)) return kNotAnObject;
    return ReplyHandle(serviceDispatch(client, 0), out);
}
Result Profile(Service* client, u8 (&profile)[kProfileBytes]) {
    if (!serviceIsDomainSubservice(client)) return kNotAnObject;
    return serviceDispatch(client, 1,
        .buffer_attrs = {SfBufferAttr_Out | SfBufferAttr_HipcPointer | SfBufferAttr_FixedSize},
        .buffers = {{profile, kProfileBytes}});
}
Result Acquire(Service* client, u32 id, Service* interface) {
    if (!serviceIsDomainSubservice(client)) return kNotAnObject;
    return Object(serviceDispatchIn(client, 2, id, .out_num_objects = 1, .out_objects = interface), interface);
}
Result OpenEndpoint(Service* interface, u8 address, u32 maxUrbs, Service* endpoint) {
    if (!serviceIsDomainSubservice(interface)) return kNotAnObject;
    const struct { u8 address, pad[3]; u32 maxUrbs; } in = {address, {0, 0, 0}, maxUrbs};
    return Object(serviceDispatchIn(interface, 4, in, .out_num_objects = 1, .out_objects = endpoint), endpoint);
}
Result Bind(Service* endpoint, void* data, u32 dataBytes, u32 reportBytes, Handle reportMemory) {
    if (!serviceIsDomainSubservice(endpoint)) return kNotAnObject;
    const struct { u32 dataBytes, reportBytes; u64 data; } in = {dataBytes, reportBytes, reinterpret_cast<u64>(data)};
    return serviceDispatchIn(endpoint, 0, in, .in_num_handles = 1, .in_handles = {reportMemory});
}
Result EndpointEvent(Service* endpoint, Handle* out) {
    if (!serviceIsDomainSubservice(endpoint)) return kNotAnObject;
    return ReplyHandle(serviceDispatch(endpoint, 1), out);
}
Result Submit(Service* endpoint, u32 offset, u32 bytes, u32* id) {
    if (!serviceIsDomainSubservice(endpoint)) return kNotAnObject;
    const struct { u32 offset, zero; } in = {offset, 0};
    return serviceDispatchInOut(endpoint, 2, in, *id,
        .buffer_attrs = {SfBufferAttr_In | SfBufferAttr_HipcPointer},
        .buffers = {{&bytes, sizeof(bytes)}});
}
Result Cancel(Service* endpoint, u32 id) {
    if (!serviceIsDomainSubservice(endpoint)) return kNotAnObject;
    return serviceDispatchIn(endpoint, 3, id);
}
void Close(Service* object) {
    if (serviceIsActive(object)) serviceClose(object);
}
} // namespace band3::nx2::usb
#endif
