/* Force-included into the IOKit side's compiles when the SDK has i386/trap.h.
 *
 * Its trap macro writes `ud1l %0(%%eax), %%eax` with a "p" operand. LLVM clang prints that operand as an immediate
 * (`$...`), which is not an address, and fails with "invalid operand in inline asm"; it is reached through string.h's
 * fortify checks. Take trap.h first (its include guard then keeps the SDK's definition out) and give the same
 * instruction with `%c0`, which prints the bare constant. SPDX-License-Identifier: MIT */
#if defined(__x86_64__) && defined(KERNEL)
#include <i386/trap.h>
#undef ml_recoverable_trap
#define ml_recoverable_trap(code) __asm__ volatile ("ud1l %c0(%%eax), %%eax" : : "i"(code))
#endif
