/* The host's PalmTableAlloc: patches/cloudpilot/heap-tables.patch asks the
 * frontend for the core's two big tables, and here plain malloc will do. */
#include <stdlib.h>
void *PalmTableAlloc(unsigned long bytes, const char *what) { (void)what; return malloc(bytes); }
