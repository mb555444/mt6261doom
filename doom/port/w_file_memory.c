/* w_file class backed by the WAD already resident at 0x10000000 (PSRAM).
 * Replaces w_file_stdc.c, whose stdio paths do not exist on the watch. */
#include <stddef.h>
#include <string.h>

#include "w_file.h"

typedef struct {
	wad_file_t wad;
} mem_wad_t;

static mem_wad_t memwad;
static const byte *wad_base = (const byte *)0x10000000u;

static unsigned rd32(const byte *p)
{
	return (unsigned)p[0] | ((unsigned)p[1] << 8) |
	       ((unsigned)p[2] << 16) | ((unsigned)p[3] << 24);
}

wad_file_class_t stdc_wad_file;

static wad_file_t *MemOpenFile(char *path)
{
	const byte *p = (const byte *)0x10000000u;
	(void)path;

	memwad.wad.file_class = &stdc_wad_file;
	/* mapped = NULL forces W_Read -> memcpy into aligned zone memory.  The
	 * direct `mapped` path was never exercised on the host and ARMv5 rotates
	 * unaligned loads, which corrupted Doom's packed WAD structures (a 91 MB
	 * Z_Malloc was the symptom). */
	memwad.wad.mapped = NULL;
	memwad.wad.length = rd32(p + 8) + rd32(p + 4) * 16;
	return &memwad.wad;
}

static void MemCloseFile(wad_file_t *file) { (void)file; }

static size_t MemRead(wad_file_t *file, unsigned int offset,
		      void *buffer, size_t buffer_len)
{
	(void)file;
	if (offset >= memwad.wad.length)
		return 0;
	if (offset + buffer_len > memwad.wad.length)
		buffer_len = memwad.wad.length - offset;
	memcpy(buffer, wad_base + offset, buffer_len);
	return buffer_len;
}

wad_file_class_t stdc_wad_file = {
	MemOpenFile,
	MemCloseFile,
	MemRead,
};
