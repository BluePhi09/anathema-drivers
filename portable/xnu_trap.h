/* Force-included by portable/clang into every kext compile on Linux.
 *
 * The SDK's i386/trap.h writes its trap as `ud1l %0(%%eax), %%eax` with a "p" operand. Apple's clang prints that
 * operand as a bare displacement (`ud1l 0xbffe(%eax), %eax`); LLVM clang prints it as an immediate (`$...`), which is
 * not an address, and fails with "invalid operand in inline asm". It is reached through string.h's fortify checks
 * (memcpy/strlcpy size checks), so turning fortify off would also build, but would drop those checks.
 * Instead: take trap.h first (its include guard then keeps the SDK's definition out) and give the same instruction
 * with `%c0`, which both compilers print as the bare constant. */
#if defined(__x86_64__) && defined(KERNEL)
#include <i386/trap.h>
#undef ml_recoverable_trap
#define ml_recoverable_trap(code) __asm__ volatile ("ud1l %c0(%%eax), %%eax" : : "i"(code))
#endif
