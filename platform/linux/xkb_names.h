#ifndef CURUK_XKB_NAMES_H
#define CURUK_XKB_NAMES_H

#include "keys.h"

/* XKB names a key by position: AE01..AE10 is the digit row, then AD, AC, AB. */
static inline int
xkb_name_to_us(const char *name)
{
    static const char rows[] = "EDCB";
    const char *row = name && name[0] == 'A' && name[1] ? strchr(rows, name[1]) : NULL;
    if (!row || name[2] < '0' || name[2] > '1' || name[3] < '0' || name[3] > '9')
        return 0;
    int col = (name[2] - '0') * 10 + name[3] - '0';
    return col >= 1 && col <= 10 ? us_rows[row - rows][col - 1] : 0;
}

#endif
