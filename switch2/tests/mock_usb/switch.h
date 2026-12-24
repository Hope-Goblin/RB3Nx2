// The few libounce names usb_guitar.cpp uses, for a pretend console.
#pragma once
#include <cstddef>
#include <cstdint>
typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;
typedef int32_t s32; typedef int64_t s64; typedef u32 Handle; typedef u32 Result;
#define INVALID_HANDLE 0u
#define Perm_Rw 3
#define R_SUCCEEDED(r) ((r)==0)
#define R_FAILED(r) ((r)!=0)
#define R_MODULE(r) ((r)&0x1ff)
#define R_DESCRIPTION(r) (((r)>>9)&0x1fff)
#define MAKERESULT(m,d) (((m)&0x1ff)|((d)&0x1fff)<<9)
#define Module_Libnx 345
#define LibnxError_OutOfMemory 2
struct Service { int open; };
struct TransferMemory { Handle handle; };
struct Thread { int id; };
Result threadCreate(Thread*, void(*)(void*), void*, void*, size_t, int, int);
Result threadStart(Thread*); Result threadClose(Thread*); Result threadWaitForExit(Thread*);
void svcSleepThread(s64); Result svcWaitSynchronizationSingle(Handle, u64);
Result svcResetSignal(Handle); Result svcCloseHandle(Handle);
Result tmemCreateFromMemory(TransferMemory*, void*, size_t, u32); Result tmemClose(TransferMemory*);
void armDCacheFlush(void*, size_t);
// The audio control names audio_route.cpp uses.
Result audctlInitialize(); void audctlExit(); Service* audctlGetServiceSession();
Result mockDispatch(Service*, u32 command, void* out, size_t size);
#define serviceDispatchOut(session, command, out) mockDispatch(session, command, &(out), sizeof(out))
