// SPDX-License-Identifier: MIT
// Epinephrine (Akatsuki Project) - memory layout of the 32 bpp standard surfaces (shared primary, shadow, staging, GDI).
//
// Used by the kernel driver, which allocates them, and by epiumd, which hands them to d3d10warp.dll. WARP ignores the
// pitch in the private data of a surface it opens and works out its own: whole 2x2 pixel quads, so width and height are
// rounded up to 2 (measured on 10.0.22621.4249 ARM64). GDI writes with the pitch the kernel driver returns. Any other
// pitch shears every surface whose width does not hide the difference, and without the last row of an odd height WARP
// reads past the end of the allocation.
#pragma once

static __forceinline unsigned int EpiSurfacePitch32(unsigned int Width) { return ((Width + 1u) & ~1u) * 4u; }
static __forceinline unsigned int EpiSurfaceRows(unsigned int Height) { return (Height + 1u) & ~1u; }

// Last page of a surface whose allocation has the flag EPI_ALLOC_TRAILER. It tells processes that share the surface
// about each other's writes; dxgkrnl zeroes it with the rest of a new allocation. Only epiumd_vk.dll keeps it up to date.
// GDI and WARP do not know about it, so a surface they can draw into may change without a trace here.
#define EPI_ALLOC_TRAILER         0x80
#define EPI_SURFACE_TRAILER_BYTES 0x1000u
typedef struct _EPI_SURFACE_TRAILER
{
    volatile long               Writer;    // odd while a process copies pixels into the surface with the CPU
    volatile long               Unstamped; // not 0: somebody who does not update Stamp may write the surface
    volatile unsigned long long Stamp;     // changes whenever the GPU has written the surface
} EPI_SURFACE_TRAILER;

// Bytes of a 32 bpp surface: the pixels, and for a surface with a trailer whole pages plus the trailer page
static __forceinline unsigned int EpiSurfaceBytes32(unsigned int Width, unsigned int Height, int Trailer)
{
    const unsigned int pixels = EpiSurfacePitch32(Width) * EpiSurfaceRows(Height);
    return Trailer ? ((pixels + 0xFFFu) & ~0xFFFu) + EPI_SURFACE_TRAILER_BYTES : pixels;
}
