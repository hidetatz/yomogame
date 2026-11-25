/*
** map184.c: Sunsoft-1 mapper interface
** (Atlantis no Nazo, Kanshakudama Nage Kantarou no Toukaidou Gojuusan Tsugi, ...)
**
** PRG is a fixed 32K; mirroring comes from the header.
** $6000-$7FFF: [.HHH .LLL] H = 4K CHR bank at $1000, L = 4K CHR bank at $0000
*/

#include "noftypes.h"
#include "nes_mmc.h"

static void map184_write(uint32 address, uint8 value)
{
   UNUSED(address);
   mmc_bankvrom(4, 0x0000, value & 7);
   mmc_bankvrom(4, 0x1000, (value >> 4) & 7);
}

static void map184_init(void)
{
   mmc_bankrom(32, 0x8000, 0);
   mmc_bankvrom(4, 0x0000, 0);
   mmc_bankvrom(4, 0x1000, 0);
}

static map_memwrite map184_memwrite[] =
    {
        {0x6000, 0x7FFF, map184_write},
        {-1, -1, NULL}};

mapintf_t map184_intf =
    {
        184,              /* mapper number */
        "Sunsoft-1",      /* mapper name */
        map184_init,      /* init routine */
        NULL,             /* vblank callback */
        NULL,             /* hblank callback */
        NULL,             /* get state (snss) */
        NULL,             /* set state (snss) */
        NULL,             /* memory read structure */
        map184_memwrite,  /* memory write structure */
        NULL              /* external sound device */
};
