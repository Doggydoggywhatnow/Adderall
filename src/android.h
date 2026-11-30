/* The few Android-only pieces: where the data lives, unpacking the files that
 * travel inside the APK, and keeping a font the person picked. */
#ifndef ADDERALL_ANDROID_H
#define ADDERALL_ANDROID_H

#include <stdbool.h>
#include <stddef.h>

/* The app's own private data folder (nothing else on the phone can see it). */
bool android_data_dir(char *out, size_t cap);

/* The bundled font, map and time zone data are packed inside the APK, where
 * ordinary file calls can't read them. Unpack them (once per build) into a
 * private folder and return its path, ending in "/": the files are then at
 * "<root>data/...", just as they sit next to the program on a computer. */
bool android_resource_root(char *out, size_t cap);

/* Copy a font the system file picker returned (a content:// address, valid
 * only for a short while) into `dir`/fonts, and give back the new path. */
bool android_import_font(const char *uri, const char *dir, char *out, size_t cap);

/* How tall the on-screen keyboard is right now, in window pixels (0: none, or not known). The Java side measures
 * it and reports it here; the drawing area is then kept above it. */
int android_keyboard_height(void);

#endif
