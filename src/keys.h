#ifndef CURUK_KEYS_H
#define CURUK_KEYS_H

#include <string.h>

/* The grid works by key position, named by what a US keyboard prints there, so
   it has the same shape on every layout. The rows sit at fixed scan codes and
   fixed XKB names on every OS. */
static const char us_rows[4][11] = { "1234567890", "qwertyuiop", "asdfghjkl;", "zxcvbnm,./" };

/* Row and column of a US character; false when it is not on these rows. */
static inline bool
us_position(int c, int *row, int *col)
{
    for (int r = 0; r < 4; r++) {
        const char *at = c ? strchr(us_rows[r], c) : NULL;
        if (at) {
            *row = r;
            *col = (int)(at - us_rows[r]);
            return true;
        }
    }
    return false;
}

#endif
