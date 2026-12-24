// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <cstdint>

namespace band3::nx2 {
namespace guestmem { class Arena; }
// Bind after BindEvents. All guest calls run under the cooperative scheduler.
bool BindContent(guestmem::Arena&);
void UnbindContent();
bool CloseContentHandle(std::uint32_t);
// Publish an XAM_OVERLAPPED result, item count and event for another service.
bool CompleteOverlapped(std::uint8_t* base,std::uint32_t address,std::uint32_t result,
                        std::uint32_t extended,std::uint32_t length);
}
