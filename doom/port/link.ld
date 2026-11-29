/* Doom image lives in PSRAM after the WAD:
 *   0x10000000  WAD (2.73 MB)
 *   0x10280000  image (.text/.data/.bss)
 *   0x10318000  zone   (812 KB)  -- I_ZoneBase returns this
 *   0x103D0000  heap   (128 KB)  -- _sbrk
 *   0x10400000  stack top (64 KB down)
 */
ENTRY(_start)
SECTIONS
{
	. = 0x10280000;
	__image_start = .;

	.text : {
		*(.text._start)
		*(.text*) *(.rodata*) *(.glue_7) *(.glue_7t)
	}
	.data : { *(.data*) }
	.bss : {
		__bss_start = .;
		*(.bss*) *(COMMON)
		__bss_end = .;
	}
	__image_end = .;

	ASSERT(__image_end < 0x10318000, "doom image overflows into the zone")

	/* 0x103E3000..0x103F3000: lumpinfo (~36 KiB) + framebuffer (~19 KiB) + misc */
	__heap_start = 0x103E3000;
	__heap_end   = 0x103F3000;

	/DISCARD/ : { *(.comment) *(.ARM.attributes) *(.note*) }
}
