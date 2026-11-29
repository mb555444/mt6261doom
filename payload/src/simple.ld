OUTPUT_FORMAT("elf32-littlearm")
OUTPUT_ARCH(arm)

/* REVERTED 2026-11-29: the BROM's send_da cannot place the monitor in PSRAM, so
 * it lives in SRAM again.  It must stay below 0x70009800 (Doom's SRAM code) --
 * build with -DMINIMAL (as build_hot.sh does), otherwise the image grows past
 * that and Doom's code clobbers it. */
IMAGE_START = 0x70008000; IMAGE_SIZE = 0x2800;

ENTRY(_start)
SECTIONS {
	. = IMAGE_START; __image_start = .;
	.text : {
		*(.text._start) *(.text .text.*)
		*(.rodata .rodata.* .gnu.linkonce.r.*)
		*(.data .data.* .gnu.linkonce.d.*)
		. = ALIGN(4);
	}
	.bss : {
		*(.bss .bss.* .gnu.linkonce.b.*)
	}
	__image_end = .;

	ASSERT(__image_end - IMAGE_START <= IMAGE_SIZE, "image overflow")

	.junk : { *(.shstrtab) }

	/DISCARD/ : { *(*) }
}
