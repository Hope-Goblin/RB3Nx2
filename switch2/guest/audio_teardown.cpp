// SPDX-License-Identifier: GPL-2.0-only
// A voice's filters are destroyed through a queue that every thread shares.
// CX2Voice::DestroyVoice holds the audio graph lock, queues its filters and
// drains the queue. The game then deletes the voice's effect at once.
// SetOutputVoices also drains the queue, but takes the first filter before
// it takes the lock. When the two overlap it keeps that filter while the
// voice's owner finds the queue empty and deletes the effect. The filter's
// destructor then calls into freed memory. Take the lock first.
#include "audio_teardown.h"
#include "../guestmem/exports.h"
#include <rex/ppc/context.h>

REX_EXTERN(__imp__XAUDIO2__CX2Engine__DestroyPendingFilters);
REX_EXTERN(rex_sub_82BE2DE0); // CLeapSystem, enter the graph lock
REX_EXTERN(rex_sub_82BE2DF8); // CLeapSystem, leave the graph lock

REX_EXTERN(XAUDIO2__CX2Engine__DestroyPendingFilters){
    using namespace band3::nx2;
    const auto engine=ctx.r3.u32;
    const auto word=[base](std::uint32_t at){return guestmem::ServiceBytes(base,at,4);};
    // The lock is held for whole audio passes, so leave it alone when there
    // is nothing to destroy. That is by far the most common case.
    if(!teardown::Pending(word,engine))return;
    const auto system=teardown::Word(word,engine+teardown::kSystem);
    if(!system){__imp__XAUDIO2__CX2Engine__DestroyPendingFilters(ctx,base);return;}
    ctx.r3.u64=system;
    rex_sub_82BE2DE0(ctx,base);
    ctx.r3.u64=engine;
    __imp__XAUDIO2__CX2Engine__DestroyPendingFilters(ctx,base);
    ctx.r3.u64=system;
    rex_sub_82BE2DF8(ctx,base);
}
