/*
 * platform.h - RP2350 fixed silicon addresses used by the OS.
 *
 * These are hardware constants, identical on both roots and never changed
 * by os_config.json: ARCHSEL, UART0, the guest mailbox, the VRAM trap
 * window and the global SHM base. The fixed-VA library base/end
 * (TLB_LIB_FIXED_BASE / TLB_LIB_FIXED_END) already come from
 * <tlb_smmu/posix.h> and are intentionally not repeated here.
 *
 * Addresses copied verbatim from the literals they replace; runtime
 * behavior is unchanged.
 */

#ifndef RP2350_PLATFORM_H_
#define RP2350_PLATFORM_H_

#include <stdint.h>

/* ARCHSEL (0x40120158): chooses the ISA of each socket at its next reset.
 *   bit 0 = Core 0, bit 1 = Core 1; 0 = Arm, 1 = RISC-V.
 * ARCHSEL_STATUS (0x4012015C): shows what is running now. */
#define RP2350_ARCHSEL        0x40120158u
#define RP2350_ARCHSEL_STATUS 0x4012015Cu

/* UART0 (GPIO0 TX, GPIO1 RX, 115200 8N1). */
#define RP2350_UART0_DR  0x40070000u
#define RP2350_UART0_FR  0x40070018u
#define RP2350_UART_FR_RXFE (1u << 4)

/* Guest mailbox (1 KB) shared between the Core 0 proxy and the Core 1
 * guest supervisor. */
#define RP2350_GUEST_MAILBOX 0x2007F000u

/* Guest supervisor stack top. */
#define RP2350_GUEST_STACK_TOP 0x20080000u

/* VRAM trap window managed by libtlb_smmu: 256 MB at 0x60000000-0x6FFFFFFF. */
#define TLB_VRAM_BASE 0x60000000u
#define TLB_VRAM_END  0x6FFFFFFFu
#define TLB_VRAM_SIZE 0x10000000u

/* Global POSIX SHM (ASID 0), 1 MB at 0x6FF00000-0x6FFFFFFF. */
#define TLB_SHM_BASE 0x6FF00000u

#endif /* RP2350_PLATFORM_H_ */
