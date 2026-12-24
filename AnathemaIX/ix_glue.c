/* AnathemaIX: the shared code's per-family init hooks for the families this kext does not build. ix/ixgbe.c's
 * ixgbe_init_shared_code() names all of them; 82599, X540 and X550 (ix/ixgbe_82599.c, ix/ixgbe_x540.c,
 * ix/ixgbe_x550.c) are compiled, so the 82598 and E610 entries report "not supported" and the probe stops there. */
#include "ixgbe.h"

int32_t ixgbe_init_ops_82598(struct ixgbe_hw *hw) { (void)hw; return IXGBE_ERR_DEVICE_NOT_SUPPORTED; }
int32_t ixgbe_init_ops_E610(struct ixgbe_hw *hw) { (void)hw; return IXGBE_ERR_DEVICE_NOT_SUPPORTED; }
