/*
 * version.h - product name and firmware version (settings menu, product information page)
 */
#ifndef VERSION_H
#define VERSION_H

#define PRODUCT_NAME     "Color Badge MIMI"
#define FW_VERSION       "0.8.0"
#define HW_VERSION       "V2"   /* board revision, see HARDWARE_V2.md */

/* Build date as "YYYY-MM-DD" (out: 11 bytes). version.c is rebuilt whenever any other
 * object of the firmware changes (build.ninja), so this is the date of the last real build. */
void version_build_date(char *out);

#endif /* VERSION_H */
