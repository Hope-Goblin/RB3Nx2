/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2013 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#pragma once

#if defined(BAND3_NX2_SDK)
// The standalone NX2 audio target binds a bounded host-owned sample span.
// It has no runtime Memory service. Keep the upstream constructor and vtable.
#include <stdint.h>
namespace rex::memory { class Memory; }
#else
#include <rex/kernel.h>
#include <rex/memory.h>
#endif

namespace rex::audio {

class AudioDriver {
 public:
  explicit AudioDriver(memory::Memory* memory);
  virtual ~AudioDriver();

  virtual void SubmitFrame(uint32_t samples_ptr) = 0;

 protected:
#if !defined(BAND3_NX2_SDK)
  inline uint8_t* TranslatePhysical(uint32_t guest_address) const {
    return memory_->TranslatePhysical(guest_address);
  }
#endif

  memory::Memory* memory_ = nullptr;
};

}  // namespace rex::audio
