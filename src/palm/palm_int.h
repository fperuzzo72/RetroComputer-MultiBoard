// Force-included into the Palm's core only (tools/palm_core.py).
//
// The core assumes int32_t is int, as on x86 and ARM. On Xtensa newlib it is
// long, which breaks overload resolution all over (Byteswap(int&), the
// savestate helpers' Do32 on UAE's `int intmask`). The core is therefore
// compiled with __INT32_TYPE__ redefined to int: same size and calling
// convention on Xtensa, so its C calls into ESP-IDF are unaffected. C++
// names do change, which is why palm_core.cpp is built in the same
// environment and everything else sees plain C (palm_core.h).
// From palm-emulator's papers3/compat/xtensa_int.h.
#pragma once
#ifdef __XTENSA__
#include <lwip/def.h>  // htons/htonl/ntohs/ntohl, which the core takes from <arpa/inet.h> on Unix
#endif
