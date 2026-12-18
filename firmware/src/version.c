/*
 * version.c - build date (see version.h)
 */
#include <string.h>
#include "version.h"

void version_build_date(char *out)
{
    static const char months[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    static const char date[]   = __DATE__; /* "Mmm dd yyyy", day padded with a space */
    unsigned          m        = 0;

    while (m < 11u && memcmp(&months[m * 3u], date, 3) != 0)
        m++;
    m++;
    memcpy(out, &date[7], 4);
    out[4]  = '-';
    out[5]  = (char)('0' + m / 10u);
    out[6]  = (char)('0' + m % 10u);
    out[7]  = '-';
    out[8]  = date[4] == ' ' ? '0' : date[4];
    out[9]  = date[5];
    out[10] = '\0';
}
