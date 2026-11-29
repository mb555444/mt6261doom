#include <stdio.h>

#include "m_argv.h"

#include "doomgeneric.h"

pixel_t* DG_ScreenBuffer = NULL;

void M_FindResponseFile(void);
void D_DoomMain (void);


void doomgeneric_Create(int argc, char **argv)
{
	// save arguments
    myargc = argc;
    myargv = argv;

	M_FindResponseFile();

#ifdef DOOM_MTK
	/* The watch port converts I_VideoBuffer straight to the panel; an
	 * intermediate framebuffer would only burn 19,200 bytes of the 64 KiB heap
	 * (which Doom's lumpinfo also needs) and add a PSRAM round trip per frame. */
	DG_ScreenBuffer = NULL;
#elif defined(CMAP256)
	DG_ScreenBuffer = malloc(DOOMGENERIC_RESX * DOOMGENERIC_RESY * sizeof(pixel_t));
#else
	DG_ScreenBuffer = malloc(DOOMGENERIC_RESX * DOOMGENERIC_RESY * 4);
#endif

	DG_Init();

	D_DoomMain ();
}

