/* w_pk3.h: PK3/ZIP archive to in-memory WAD translation.
 *
 * ZDoom-targeted mods ship as PK3 archives: a ZIP whose folders map onto
 * lump namespaces and whose root-level .wad members (maps, monster packs)
 * are loaded as if part of the archive.  Rather than teaching the lump
 * manager a third storage type, W_TranslatePK3 inflates the archive into
 * a single synthesized PWAD image that the existing W_AddFile directory
 * parser consumes unchanged (the same way the baked-in prboom.wad is
 * served from a memory buffer). */

#ifndef __W_PK3__
#include <stdint.h>

#define __W_PK3__

#include <streams/file_stream.h>

#include "doomtype.h"

/* ZIP local-file-header magic check */
dbool W_IsPK3(const unsigned char *data, int64_t length);

/* Translate a ZIP archive into a synthesized PWAD image.  Its members are
 * read off the file one at a time, each to its place in the image.
 * Returns a malloc'd buffer (caller owns) and its size in *out_length,
 * or NULL on a malformed archive. */
unsigned char *W_TranslatePK3(RFILE *file, int64_t zip_length,
                              int64_t *out_length, const char *archive_name);

/* Global lump number for an exact archive path (e.g. "decorate/monster/
 * imp.txt"), disambiguating same-basename lumps that collide in the 8-char
 * lump namespace.  Returns -1 if no archive member with that path is loaded. */
int W_PK3LumpForPath(const char *path);
void W_PK3Forget(void);

#endif
