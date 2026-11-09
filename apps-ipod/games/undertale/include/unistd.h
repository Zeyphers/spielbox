/* The cross toolchain has no unistd.h. The simulator is the only build with
 * a host POSIX layer, so the native build gets an empty header and the
 * simulator reaches the host's through include_next. */
#ifndef SIMULATOR
#ifndef _UT_UNISTD_H
#define _UT_UNISTD_H
#endif
#else
#include_next <unistd.h>
#endif
