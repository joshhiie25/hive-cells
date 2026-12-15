/* upstream builds libpcsxcore/gte.c twice; this copy is the flagless one (its Makefile adds -DFLAGLESS). */
#define FLAGLESS
#include "../upstream/libpcsxcore/gte.c"
