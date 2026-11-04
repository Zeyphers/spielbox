/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * The address of each symbol in ps1_imports.h, in its order.
 ****************************************************************************/

    .section .rodata.ps1_imports, "a"
    .align 2
    .global ps1_imports
ps1_imports:
#define PS1_IMPORT(name) .word name
#include "games/ps1/ps1_imports.h"
    .size ps1_imports, . - ps1_imports
