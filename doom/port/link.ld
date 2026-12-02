/* Doom image lives in PSRAM after the WAD:
 *   0x10000000  WAD (up to 0x10290000 = 2.56 MB: E1M1 + D_E1M1 only;
 *               sfx are not in the WAD because the port cannot play them yet)
 *   0x10290000  image (.text/.data/.bss)
 *   0x10320000  zone   (780 KB, to 0x103E3000) -- I_ZoneBase returns this
 *   0x103D0000  heap/reserved    -- _sbrk uses __heap_start/__heap_end below
 *   0x10400000  stack top (64 KB down)
 */
ENTRY(_start)
SECTIONS
{
	. = 0x10290000;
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

	ASSERT(__image_end < 0x10320000, "doom image overflows into the zone")

	/* 0x103E3000..0x103F3000: lumpinfo (~36 KiB) + framebuffer (~19 KiB) + misc */
	__heap_start = 0x103E3000;
	__heap_end   = 0x103F3000;

	/DISCARD/ : { *(.comment) *(.ARM.attributes) *(.note*) }
}
