/* w_disc.h: a game played from its CD image, or from an archive.
 *
 * An .iso or .img, the .cue or .ccd sheet of one, or a .zip, .7z or .rar of
 * the game's directory or of such an image, stands for the IWAD that is
 * somewhere in it.  It is read (or inflated) once into memory,
 * which is then the wad itself: nothing is written anywhere, and nothing
 * else on the disc is looked at. */

#ifndef __W_DISC__
#define __W_DISC__

#include <stdint.h>

#include "doomtype.h"

/* The game in `path`, as a name W_AddFile and the IWAD check know, that
 * ends in the IWAD's own: "doom2.iso#DOOM2.WAD".  NULL when it is no such
 * file, or has no game in it.  "final.iso#tnt.wad" asks for one by name;
 * `names`, when given, is all that will do.  Good until W_CloseDiscs. */
const char *W_OpenDisc(const char *path, const char *const *names, int count);

/* The largest wad in an archive, for one that has no game in it. */
const char *W_OpenPackedMod(const char *path);

/* What such a name stands for, or NULL. */
const unsigned char *W_DiscWad(const char *name, int *length);

/* Whether the file is a disc image or a sheet, game or not. */
dbool W_IsDisc(const char *path);

void W_CloseDisc(const char *name);
void W_CloseDiscs(void);

#endif
