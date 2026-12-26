// The last steps into S3 and the first out of it, with paging off. Copyright Anathema.
//
// The kernel sits on memory that belongs to the firmware (crates/anathema-xboot/src/s3.rs says which, and keeps what it
// held). The firmware needs that memory to resume, and writes to it. So right before S3 the kernel's bytes there are
// saved and the firmware's put back, and after it the kernel's return before any of the kernel runs. Neither kernel nor
// kext code can do that, they may be what is being swapped: it is done from a block of memory the loader reserved,
// on the loader's identity page tables and then without paging, and on the way back from the page the kernel itself
// keeps for its real mode code.
#include "anacpi.h"
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
extern "C" {
#include "acpi.h"
#include "accommon.h"
void bcopy_phys(addr64_t from, addr64_t to, vm_size_t bytes);
void ml_phys_write_word_64(addr64_t paddr, unsigned int data);
unsigned int ml_phys_read_word_64(addr64_t paddr);
vm_offset_t acpi_install_wake_handler(void);
extern const uint8_t ana_s3_block[], ana_s3_block_end[], ana_s3_low[], ana_s3_low_end[];
}

// XNU's acpi_install_wake_handler puts its real mode code at 0x2000, with its entry pointer at 0x2800 (PROT_MODE_START
// in osfmk/i386/acpi.h); the rest of that page is free.
#define KERNEL_PA 0x2000
#define LOW_PA 0x2900
#define BLOCK_CODE 0x7000       // in the loader's block: behind the page tables, its GDT unused here

// Offsets in the block's page that C fills in: 16 PM1 ports and values, 44 whether S3 never came (written here), 48 the regions, 304 the GDT, 344 its pointer.
__asm__(
"   .data\n"
"   .p2align 4\n"
"   .globl _ana_s3_block, _ana_s3_block_end, _ana_s3_low, _ana_s3_low_end\n"
"_ana_s3_block:\n"
"Lb: .code64\n"                                 // rbx: this page's physical address, where it also runs
"   jmp Lentry\n"
"   .p2align 3\n"
"   .long Lwake - Lb, 0\n"                      // 8: for the low page
"   .space 32 + 16 * 16\n"                      // 16: PM1 a/b control port and value, a/b status port, regions, 0
"   .quad 0, 0x00cf9a000000ffff, 0x00cf92000000ffff, 0x00009a000000ffff, 0x000092000000ffff\n"  // 304: flat 32, 16 bit
"   .word 39\n"                                 // 344
"   .quad 0\n"
"Lentry:\n"
"   lgdt 344(%rbx)\n"
"   leaq 0x1000(%rbx), %rsp\n"
"   pushq $0x08\n"
"   leaq (L32 - Lb)(%rbx), %rax\n"
"   pushq %rax\n"
"   lretq\n"
"   .code32\n"
"L32:\n"
"   movl $0x10, %eax\n"
"   movw %ax, %ds\n movw %ax, %es\n movw %ax, %ss\n movw %ax, %fs\n movw %ax, %gs\n"
"   leal 0x1000(%ebx), %esp\n"
"   movl %cr0, %eax\n andl $0x7fffffff, %eax\n movl %eax, %cr0\n"                        // paging off
"   movl $0xc0000080, %ecx\n rdmsr\n andl $0xfffffeff, %eax\n wrmsr\n"                    // long mode off
"   xorl %eax, %eax\n movl %eax, %cr4\n"
"   cld\n"
"   leal 48(%ebx), %ebp\n movl 40(%ebx), %edx\n"
"1: testl %edx, %edx\n jz 2f\n"
"   movl 0(%ebp), %esi\n movl 12(%ebp), %edi\n movl 4(%ebp), %ecx\n shrl $2, %ecx\n rep movsl\n"  // save the kernel's
"   movl 8(%ebp), %esi\n movl 0(%ebp), %edi\n movl 4(%ebp), %ecx\n shrl $2, %ecx\n rep movsl\n"   // the firmware's back
"   addl $16, %ebp\n decl %edx\n jmp 1b\n"
"2: wbinvd\n"
"   movl 16(%ebx), %edx\n movl 20(%ebx), %eax\n outw %ax, %dx\n"
"   movl $5000000, %esi\n"                       // reads of a port take most of a microsecond: some seconds
"   movl 24(%ebx), %edx\n testl %edx, %edx\n jz 3f\n movl 28(%ebx), %eax\n outw %ax, %dx\n"
"3: pause\n"                                    // still here: WAK_STS says a wake event was there first, or this PC
                                               // does not do what its _S3 says: awake again, not dark for ever
"   movl 32(%ebx), %edx\n inw %dx, %ax\n movl %eax, %ecx\n"
"   movl 36(%ebx), %edx\n testl %edx, %edx\n jz 4f\n inw %dx, %ax\n orl %eax, %ecx\n"
"4: testl $0x8000, %ecx\n jnz Lwake\n decl %esi\n jnz 3b\n"
"   movl $1, 44(%ebx)\n"                         // anacpiNeverSlept
"Lwake:\n"
"   cld\n"
"   leal 48(%ebx), %ebp\n movl 40(%ebx), %edx\n"
"5: testl %edx, %edx\n jz 6f\n"
"   movl 12(%ebp), %esi\n movl 0(%ebp), %edi\n movl 4(%ebp), %ecx\n shrl $2, %ecx\n rep movsl\n"
"   addl $16, %ebp\n decl %edx\n jmp 5b\n"
"6: wbinvd\n"
"   pushl $0x18\n movl 0x2910, %eax\n pushl %eax\n lretl\n"
"_ana_s3_block_end:\n"

"   .p2align 4\n"
"_ana_s3_low:\n"
"Ll: .code16\n"                                 // the firmware jumps here: CS 0x290, IP 0
"   jmp Lreal\n"
"   .p2align 2\n"
"   .long 0\n"                                  // 4: the block's page
"   .word 39\n"                                 // 8: the GDT, in the block
"   .long 0\n"
"   .word 0\n"
"   .long 0x2900 + Lback - Ll\n"                // 16
"Lreal:\n"
"   cli\n cld\n"
"   lgdtl %cs:8\n"
"   movl %cr0, %eax\n orl $1, %eax\n movl %eax, %cr0\n"
"   ljmpl $0x08, $0x2900 + Lprot - Ll\n"
"   .code32\n"
"Lprot:\n"
"   movl $0x10, %eax\n"
"   movw %ax, %ds\n movw %ax, %es\n movw %ax, %ss\n movw %ax, %fs\n movw %ax, %gs\n"
"   movl 0x2904, %ebx\n"
"   leal 0x1000(%ebx), %esp\n"
"   movl 8(%ebx), %eax\n addl %ebx, %eax\n jmp *%eax\n"
"   .code16\n"
"Lback:\n"                                      // real mode again, as the firmware would have entered the kernel
"   movw $0x20, %ax\n"
"   movw %ax, %ds\n movw %ax, %es\n movw %ax, %ss\n movw %ax, %fs\n movw %ax, %gs\n"
"   movl %cr0, %eax\n andl $0xfffffffe, %eax\n movl %eax, %cr0\n"
"   ljmpw $0x200, $0\n"
"_ana_s3_low_end:\n"
"   .code64\n"
"   .text\n"
);

struct Region { uint64_t pa, len, firmware, kernel; };      // s3.rs
enum { kMaxRegions = 16 };
static Region gRegions[kMaxRegions];
static unsigned gRegionCount;
static uint64_t gBlock;

void anacpiFindS3Block(void) {
    IORegistryEntry *e = IORegistryEntry::fromPath("/anathema-s3", gIODTPlane);
    if (!e) return;
    OSData *block = OSDynamicCast(OSData, e->getProperty("block")), *regions = OSDynamicCast(OSData, e->getProperty("regions"));
    if (block && block->getLength() == 8 && regions && regions->getLength() <= sizeof(gRegions)) {
        memcpy(&gBlock, block->getBytesNoCopy(), 8);
        memcpy(gRegions, regions->getBytesNoCopy(), regions->getLength());
        while (gRegionCount < kMaxRegions && gRegions[gRegionCount].len) gRegionCount++;
        if (gBlock >= 0xffffffffULL) gBlock = 0;
    }
    e->release();
    if (gBlock) IOLog("AnathemaACPI: S3 block at 0x%llx, %u firmware regions under the kernel\n", (unsigned long long)gBlock, gRegionCount);
}

// AML and the FADT name firmware memory by its address. Where the kernel is now, the bytes meant are in the copy, which
// the firmware gets back for its resume.
uint64_t anacpiFirmwareMemory(uint64_t pa, uint64_t len) {
    for (unsigned i = 0; gBlock && i < gRegionCount; i++) {
        const Region &r = gRegions[i];
        if (pa >= r.pa && pa + len <= r.pa + r.len) return r.firmware + (pa - r.pa);
    }
    return pa;
}

static void writePhysical(uint64_t pa, const void *from, size_t len) {
    for (size_t i = 0; i < len; i += 4) {
        uint32_t w = 0;
        memcpy(&w, (const uint8_t *)from + i, len - i < 4 ? len - i : 4);
        ml_phys_write_word_64(pa + i, w);
    }
}

bool anacpiHasS3Block(void) { return gBlock; }

// The address for the FACS, or 0. The kernel writes its own code first, which ours goes on to.
uint64_t anacpiWakeVector(void) {
    if (!gBlock || acpi_install_wake_handler() != KERNEL_PA) return 0;
    uint64_t page = gBlock + BLOCK_CODE;
    uint32_t gdt = (uint32_t)page + 304, patch[2] = { 39 | gdt << 16, gdt >> 16 };
    writePhysical(LOW_PA, ana_s3_low, ana_s3_low_end - ana_s3_low);
    ml_phys_write_word_64(LOW_PA + 4, (uint32_t)page);
    writePhysical(LOW_PA + 8, patch, 8);
    writePhysical(page, ana_s3_block, ana_s3_block_end - ana_s3_block);
    writePhysical(page + 344, patch, 8);
    for (unsigned i = 0; i < gRegionCount; i++) {
        uint32_t r[4] = { (uint32_t)gRegions[i].pa, (uint32_t)gRegions[i].len, (uint32_t)gRegions[i].firmware, (uint32_t)gRegions[i].kernel };
        writePhysical(page + 48 + i * 16, r, sizeof(r));
    }
    ml_phys_write_word_64(page + 40, gRegionCount);
    return LOW_PA;
}

// after a sleep: the machine did not go to S3 when asked, and nothing had woken it either; it only gave up waiting
bool anacpiNeverSlept(void) { return gBlock && ml_phys_read_word_64(gBlock + BLOCK_CODE + 44) == 1; }

// the write that starts S3 (ACPICA's hook, with the values for PM1 control); it does not come back
void anacpiEnterLow(uint32_t pm1a, uint32_t pm1b) {
    if (!gBlock) return;
    uint64_t page = gBlock + BLOCK_CODE;
    uint32_t io[6] = { (uint32_t)AcpiGbl_FADT.XPm1aControlBlock.Address, pm1a,
                       (uint32_t)AcpiGbl_FADT.XPm1bControlBlock.Address, pm1b,
                       (uint32_t)AcpiGbl_XPm1aStatus.Address, (uint32_t)AcpiGbl_XPm1bStatus.Address };
    writePhysical(page + 16, io, sizeof(io));
    uint64_t cr3, cr4;
    __asm__ volatile("mov %%cr3, %0; mov %%cr4, %1" : "=r"(cr3), "=r"(cr4));
    bcopy_phys((cr3 & ~0xfffULL) + 2048, gBlock + 2048, 2048);     // the kernel's half next to the identity map
    cr4 &= ~(1ULL << 17 | 1ULL << 23);                             // PCIDE and CET: paging cannot be turned off with them
    __asm__ volatile("cli; mov %0, %%cr4; mov %1, %%cr3; jmp *%2" :: "r"(cr4), "r"(gBlock), "r"(page), "b"(page) : "memory");
    __builtin_unreachable();
}
