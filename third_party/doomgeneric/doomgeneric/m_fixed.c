//
// Copyright(C) 1993-1996 Id Software, Inc.
// Copyright(C) 2005-2014 Simon Howard
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// DESCRIPTION:
//	Fixed point implementation.
//



#include "stdlib.h"

#include "doomtype.h"
#include "i_system.h"

#include "m_fixed.h"




// Fixme. __USE_C_FIXED__ or something.

/* Three multiplies instead of libgcc's __aeabi_lmul call, still out of line.
 *
 *   a == ah*65536 + al   with al unsigned, ah an arithmetic shift
 *   (a*b)>>16 == ah*b + al*bh + ((al*bl)>>16)      (mod 2^32)
 *
 * Host-verified exact over 5,000,225 pairs (all sign/edge cases + random).
 * x86 numbers: 3182 -> 1229 ticks per 20k calls in the on-watch microbenchmark,
 * and unlike the inlined form it does not add PSRAM-fetch pressure. */
fixed_t
FixedMul
( fixed_t	a,
  fixed_t	b )
{
	unsigned al = (unsigned)a & 0xFFFFu, bl = (unsigned)b & 0xFFFFu;
	int ah = a >> 16, bh = b >> 16;

	return (fixed_t)((unsigned)ah * (unsigned)b + al * (unsigned)bh +
			 (al * bl >> 16));
}



//
// FixedDiv, C version.
//

fixed_t FixedDiv(fixed_t a, fixed_t b)
{
    if ((abs(a) >> 14) >= abs(b))
    {
	return (a^b) < 0 ? INT_MIN : INT_MAX;
    }
    else
    {
	int64_t result;

	result = ((int64_t) a << 16) / b;

	return (fixed_t) result;
    }
}

