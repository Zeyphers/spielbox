/* Forced in after config.h for the emulators: the core's IRAM is shared
 * with everything else, so their IRAM code and data stay in DRAM. */
#ifndef RBPORT_NO_IRAM_H
#define RBPORT_NO_IRAM_H

#undef USE_IRAM
#undef ICODE_ATTR
#undef ICONST_ATTR
#undef IDATA_ATTR
#undef IBSS_ATTR
#define ICODE_ATTR
#define ICONST_ATTR
#define IDATA_ATTR
#define IBSS_ATTR

#endif
