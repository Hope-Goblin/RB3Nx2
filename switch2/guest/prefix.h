// SPDX-License-Identifier: GPL-2.0-only
// GCC requires the alias attribute after the linkage specifier. Otherwise
// hookable public names are lost while the original implementations survive.
#if defined(__GNUC__) && !defined(__clang__)
#define DEFINE_REX_FUNC(name) \
  extern "C" __attribute__((alias("__imp__" #name),weak,noinline)) REX_FUNC(name); \
  REX_EXTERN(__imp__##name)
#endif
#include "band3_pch.h"
#include "guestmem/fold.h"
