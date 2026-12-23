/* Memory layout of the nyrf OS kernel.
 *
 * Since the paging step the kernel has two addresses for everything:
 *
 *   load address (LMA)    physical, from 1 MiB up. This is p_paddr in the ELF
 *                         and where our bootloader places each segment.
 *   link address (VMA)    KERNEL_VMA_OFFSET above that, in the top 2 GiB of
 *                         the address space. This is what every pointer and
 *                         every call in the compiled code refers to.
 *
 * The bootloader jumps in with the firmware's identity map still active, so
 * the first instructions cannot live at a high address yet. They go in the
 * small .boot region, whose VMA equals its LMA: entry.asm's _start runs there,
 * builds just enough page tables to map the high half, and jumps up into it.
 * After vmm_init() the .boot region is no longer mapped at all.
 *
 * .bss stays in a PT_LOAD with memsz > filesz, which is exactly the case
 * boot/elf.c zero-fills - and it now has a low twin, .boot.bss, holding the
 * bootstrap page tables, which relies on the same zero fill.
 *
 * A linker script is needed at all because the default one targets a hosted
 * program: it would link against a C runtime, choose a load address to suit
 * an OS loader, and emit a dynamic segment. None of that applies to something
 * the firmware places in physical memory and jumps to.
 */

/* What kind of file to emit, and for which architecture. Explicit because the
 * EFI half of this build produces PE32+ from the same toolchain, and on
 * Windows the default output format is not ELF at all. */
OUTPUT_FORMAT(elf64-x86-64)
OUTPUT_ARCH(i386:x86-64)

/* Sets e_entry in the ELF header - the address boot/elf.c reads back out and
 * calls. _start is in .boot, so this is a low, identity-mapped address. */
ENTRY(_start)

KERNEL_PHYS_BASE  = 0x100000;
/* Must match include/kernel/vmm.h and entry.asm. */
KERNEL_VMA_OFFSET = 0xFFFFFFFF80000000;

SECTIONS
{
    /* '.' is the location counter: the address the next output section will be
     * placed at. Assigning to it here is what moves the whole image up to
     * 1 MiB instead of the default base. */
    . = KERNEL_PHYS_BASE;

    /* The first byte of the image, as a physical address. With
     * __kernel_phys_end below, this brackets the pages kernel/mm/pmm.c must
     * never hand out. */
    __kernel_phys_start = .;

    /* -- low half: runs before our page tables exist ---------------------- */

    /* First, and therefore at exactly KERNEL_PHYS_BASE - see entry.asm. */
    .boot ALIGN(4K) : {
        *(.text.entry)
    }

    /* The bootstrap page tables. Zero-filled by the loader like any .bss and
     * filled in by _start. */
    .boot.bss ALIGN(4K) : {
        *(.boot.bss)
    }

    /* -- high half: everything else ----------------------------------------
     *
     * The jump: from here on the location counter is a virtual address, and
     * AT() states the physical one each section is loaded at. The difference
     * is always KERNEL_VMA_OFFSET, which is what lets entry.asm map the high
     * half with a single table entry. */
    . = ALIGN(4K) + KERNEL_VMA_OFFSET;

    /* Each ALIGN(4K) rounds the location counter up to a page boundary, so
     * that no two sections share a page. That is now load-bearing: vmm.c maps
     * each section with its own permissions - .text read+execute, .rodata
     * read only, .data and .bss read+write and never executable - and a
     * shared page could only have one of them. The __*_start / __*_end
     * symbols are what it reads to find the boundaries.
     *
     * Inside each block, *(...) means "input sections with these names, from
     * every input file". The .text.* wildcard catches the per-function
     * sections a compiler emits with -ffunction-sections. */
    .text ALIGN(4K) : AT(ADDR(.text) - KERNEL_VMA_OFFSET) {
        __text_start = .;
        *(.text .text.*)
        __text_end = .;
    }

    .rodata ALIGN(4K) : AT(ADDR(.rodata) - KERNEL_VMA_OFFSET) {
        __rodata_start = .;
        *(.rodata .rodata.*)
        __rodata_end = .;
    }

    .data ALIGN(4K) : AT(ADDR(.data) - KERNEL_VMA_OFFSET) {
        __data_start = .;
        *(.data .data.*)
    }

    /* The symbols around .bss are defined for code to reference: '.' evaluates
     * to the current address, so __bss_start and __bss_end bracket the region.
     * Nothing uses them yet - boot/elf.c zeroes this memory from the ELF
     * headers instead - but a kernel that ever loads itself, or wants to
     * re-zero after a warm restart, needs exactly these two.
     *
     * COMMON is where the linker puts tentative definitions. Listing it here
     * keeps stray globals inside .bss rather than trailing off the end. */
    .bss ALIGN(4K) : AT(ADDR(.bss) - KERNEL_VMA_OFFSET) {
        __bss_start = .;
        /* The shell's state, together: handed from one shell to another by
         * swapping this range (kernel/shell/shell.c). */
        . = ALIGN(16);
        __nysh_state_start = .;
        *(.bss.nyshstate)
        . = ALIGN(16);
        __nysh_state_end = .;
        *(COMMON)
        *(.bss .bss.*)
        __bss_end = .;
    }

    /* The first free address above the kernel, virtual and physical. */
    . = ALIGN(4K);
    __kernel_end      = .;
    __kernel_phys_end = . - KERNEL_VMA_OFFSET;

    /* Nothing here is needed at runtime, and dropping it keeps the image and
     * the PT_LOAD list small enough to read at a glance in the log.
     *
     * .eh_frame is the unwind data exceptions and backtraces use, and there is
     * neither here. .note and .comment are toolchain metadata. Discarding is
     * safe precisely because nothing in a freestanding kernel reads them - but
     * note that dropping .eh_frame is what makes a debugger unable to unwind
     * past a fault, which is a trade worth remembering if GDB ever stops
     * producing useful backtraces. */
    /DISCARD/ : {
        *(.comment)
        *(.note .note.*)
        *(.eh_frame .eh_frame_hdr)
    }
}
