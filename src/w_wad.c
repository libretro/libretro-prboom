/* Emacs style mode select   -*- C++ -*-
 *-----------------------------------------------------------------------------
 *
 *
 *  PrBoom: a Doom port merged with LxDoom and LSDLDoom
 *  based on BOOM, a modified and improved DOOM engine
 *  Copyright (C) 1999 by
 *  id Software, Chi Hoang, Lee Killough, Jim Flynn, Rand Phares, Ty Halderman
 *  Copyright (C) 1999-2001 by
 *  Jess Haas, Nicolas Kalkhof, Colin Phipps, Florian Schulze
 *  Copyright 2005, 2006 by
 *  Florian Schulze, Colin Phipps, Neil Stevens, Andrey Budko
 *
 *  This program is free software; you can redistribute it and/or
 *  modify it under the terms of the GNU General Public License
 *  as published by the Free Software Foundation; either version 2
 *  of the License, or (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA
 *  02111-1307, USA.
 *
 * DESCRIPTION:
 *      Handles WAD file header, directory, lump I/O.
 *
 *-----------------------------------------------------------------------------
 */

#include "config.h"
#ifdef _MSC_VER
#include <stddef.h>
#include <io.h>
#endif
#include <fcntl.h>

#ifdef HAVE_MMAP
#include <sys/mman.h>
#include <unistd.h>
#endif

#include "doomstat.h"
#include "d_net.h"
#include "doomtype.h"
#include "i_system.h"

#include "w_wad.h"
#include "w_pk3.h"
#include "w_disc.h"
#include "u_png.h"
#include "lprintf.h"

#ifdef HAVE_MMAP
/* Core option "prboom-mmap_wads" (default off); see libretro.c. */
extern int prboom_mmap_wads;
#endif

#include <sys/stat.h>

#include <streams/file_stream.h>

/* Don't include file_stream_transforms.h but instead
just forward declare the prototype */
int64_t rfread(void* buffer,
   size_t elem_size, size_t elem_count, RFILE* stream);
int64_t rfseek(RFILE* stream, int64_t offset, int origin);

//
// GLOBALS
//

// Location of each lump on disk.
lumpinfo_t *lumpinfo;
int        numlumps;         // killough

void ExtractFileBase (const char *path, char *dest)
{
  int length;
  const char *src = path + strlen(path) - 1;

  // back up until a \ or the start
  while (src != path && src[-1] != ':' // killough 3/22/98: allow c:filename
         && *(src-1) != '\\'
         && *(src-1) != '/')
    src--;

  // copy up to eight characters
  memset(dest,0,8);
  length = 0;

  while ((*src) && (*src != '.') && (++length<9))
  {
    *dest++ = toupper((unsigned char)*src);
    (void)*src++;
  }
  /* cph - length check removed, just truncate at 8 chars.
   * If there are 8 or more chars, we'll copy 8, and no zero termination
   */
}

//
// 1/18/98 killough: adds a default extension to a path
// Note: Backslashes are treated specially, for MS-DOS.
//

char *AddDefaultExtension(char *path, const char *ext)
{
  char *p = path;
  while (*p++);
  while (p-->path && *p!='/' && *p!='\\')
    if (*p=='.')
      return path;
  if (*ext!='.')
    strcat(path,".");
  return strcat(path,ext);
}

//
// LUMP BASED ROUTINES.
//

static void W_CloseFile(wadfile_info_t *wadfile)
{
   if (!wadfile->handle)
      return;
   filestream_close(wadfile->handle);
   wadfile->handle = NULL;
#ifndef MEMORY_LOW
#ifdef HAVE_MMAP
   if (wadfile->mmapped)
      munmap(wadfile->data, (size_t)wadfile->length);
   else
#endif
      free(wadfile->data);
   wadfile->data = NULL;
#ifdef HAVE_MMAP
   wadfile->mmapped = 0;
#endif
#endif
}

//
// W_AddFile
// All files are optional, but at least one file must be
//  found (PWAD, if all required lumps are present).
// Files with a .wad extension are wadlink files
//  with multiple lumps.
// Other files are single lumps with the base filename
//  for the lump name.
//
// Reload hack removed by Lee Killough
// CPhipps - source is an enum
//
// proff - changed using pointer to wadfile_info_t
static void W_AddFile(wadfile_info_t *wadfile)
// killough 1/31/98: static, const
{
   size_t wadfile_name_len;
   wadinfo_t   header;
   lumpinfo_t* lump_p;
   int64_t     wadlen;
   unsigned    i;
   int         length;
   int         startlump;
   filelump_t  *fileinfo = NULL;
   filelump_t *fileinfo2free=NULL; //killough
   filelump_t singleinfo;
   dbool is_archive = FALSE;
   dbool is_wad     = FALSE;

   /* Baked-in WAD: the bytes are a const array compiled into the core, not
    * a file.  Treat it exactly like the precached-into-memory path -- parse
    * the header and directory straight out of the embedded buffer -- but
    * with no filestream_open and no handle.  This runs identically in
    * MEMORY_LOW and normal builds (W_ReadLump also special-cases
    * embedded_data), so the engine never touches the filesystem for it. */
   if (wadfile->embedded_data)
   {
      lprintf(LO_INFO, " adding %s (embedded)\n",
              wadfile->name ? wadfile->name : "prboom.wad");
      startlump = numlumps;

      memcpy(&header, wadfile->embedded_data, sizeof(header));
      if (strncmp(header.identification, "IWAD", 4) &&
          strncmp(header.identification, "PWAD", 4))
         I_Error("W_AddFile: embedded wad has no IWAD or PWAD id");
      header.numlumps     = LONG(header.numlumps);
      header.infotableofs = LONG(header.infotableofs);
      length = header.numlumps * sizeof(filelump_t);
      fileinfo2free = fileinfo = malloc(length);
      memcpy(fileinfo, &wadfile->embedded_data[header.infotableofs], length);
      numlumps += header.numlumps;

      lumpinfo = realloc(lumpinfo, numlumps * sizeof(lumpinfo_t));
      lump_p = &lumpinfo[startlump];
      for (i = startlump; (int)i < numlumps; i++, lump_p++, fileinfo++)
      {
         lump_p->wadfile = wadfile;
         lump_p->position = LONG(fileinfo->filepos);
         lump_p->size = LONG(fileinfo->size);
         lump_p->li_namespace = ns_global;
         strncpy(lump_p->name, fileinfo->name, 8);
         lump_p->source = wadfile->src;
      }
      free(fileinfo2free);
      return;
   }

   // open the file and add to directory
   wadfile->handle = filestream_open(wadfile->name,
         RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);

   wadfile_name_len = strlen(wadfile->name);

   if (!wadfile->handle)
   {
      if (  wadfile_name_len <= 4 ||      // add error check -- killough
            (strcasecmp(wadfile->name + wadfile_name_len - 4, ".lmp" ) &&
             strcasecmp(wadfile->name + wadfile_name_len - 4, ".gwa" ) )
         )
         I_Error("W_AddFile: couldn't open %s",wadfile->name);
      return;
   }

#ifndef MEMORY_LOW
   // precache into memory instead of reading from disk
   wadfile->length = filestream_get_size(wadfile->handle);

   /* Everything downstream - mmap, malloc, the lump directory's 32-bit
    * size field - is bounded by what a wad can legally describe, and the
    * format's offsets are 32-bit by specification.  A file past that is
    * malformed rather than merely large, and refusing it here is better
    * than narrowing it into a size_t further down, where a negative
    * value becomes enormous. */
   if (wadfile->length > (int64_t)0x7fffffff)
   {
      I_Error("W_AddFile: %s is %lld bytes; the wad format cannot describe "
              "a file past 2GB", wadfile->name, (long long)wadfile->length);
      W_CloseFile(wadfile);
      return;
   }
   wadfile->data   = NULL;
#ifdef HAVE_MMAP
   wadfile->mmapped = 0;
#endif
   {
      unsigned char magic[4];
      if (   wadfile->length >= (int64_t)sizeof(magic)
          && rfread(magic, sizeof(magic), 1, wadfile->handle) == 1)
         is_archive = W_IsPK3(magic, sizeof(magic));
      rfseek(wadfile->handle, 0, SEEK_SET);
   }

   /* PK3/ZIP archive: translate it into a synthesized PWAD image and let
    * the normal directory parse below consume that image.  Detected by
    * magic, not extension, so renamed archives work too.  Its members are
    * read off the file one by one, so only the image is ever in memory. */
   if (is_archive)
   {
      int64_t newlen = 0;
      wadfile->data  = W_TranslatePK3(wadfile->handle, wadfile->length,
                                      &newlen, wadfile->name);
      if (!wadfile->data)
      {
         I_Error("W_AddFile: couldn't translate PK3 archive %s",
                 wadfile->name);
         W_CloseFile(wadfile);
         return;
      }
      wadfile->length = newlen;
   }
#ifdef HAVE_MMAP
   /* When the core option is enabled, memory-map the WAD so only the lumps
    * actually touched are paged in, instead of reading the whole file up
    * front.  Needs a real filesystem path (need_fullpath cores have one);
    * any failure -- archives inside a VFS, unmappable paths, an mmap()
    * error -- falls through to the malloc()+read path below.  The mapping is
    * PROT_READ: WAD bytes are only ever read, most of them where they lie
    * (W_LumpMemory), and never written in place. */
   else if (prboom_mmap_wads && wadfile->length > 0)
   {
      const char *rp = filestream_get_path(wadfile->handle);
      if (rp)
      {
         int fd = open(rp, O_RDONLY);
         if (fd >= 0)
         {
            void *m = mmap(NULL, (size_t)wadfile->length,
                           PROT_READ, MAP_PRIVATE, fd, 0);
            close(fd);
            if (m != MAP_FAILED)
            {
               wadfile->data    = (unsigned char *)m;
               wadfile->mmapped = 1;
            }
         }
      }
   }
#endif
   if (!wadfile->data && wadfile->length > 0)
   {
      wadfile->data = malloc(wadfile->length);
      if (   !wadfile->data
          || rfread(wadfile->data, wadfile->length, 1, wadfile->handle) != 1)
      {
         I_Error("W_AddFile: couldn't read wad data");
         W_CloseFile(wadfile);
         return;
      }
   }
#else
   /* The synthesized-image translation needs the whole archive in memory. */
   {
      char magic[4];
      if (rfread(magic, 4, 1, wadfile->handle) == 1 &&
          magic[0] == 'P' && magic[1] == 'K' &&
          magic[2] == 0x03 && magic[3] == 0x04)
         I_Error("W_AddFile: PK3/ZIP archives are not supported in "
                 "low-memory builds (%s)", wadfile->name);
      rfseek(wadfile->handle, 0, SEEK_SET);
   }
#endif

   /* A WAD directory is recognised by the file's own magic, as the archive
    * check above is, so an IWAD or PWAD parses under any name -- an
    * extensionless SAF document path included.  The .wad / .gwa suffixes
    * still select the directory parse on their own, which keeps a
    * malformed wad reported as such rather than swallowed as one lump. */
   {
      char magic[4];
      dbool have_magic = FALSE;
#ifdef MEMORY_LOW
      have_magic = (rfread(magic, sizeof(magic), 1, wadfile->handle) == 1);
      rfseek(wadfile->handle, 0, SEEK_SET);
#else
      if (wadfile->length >= (int64_t)sizeof(magic))
      {
         memcpy(magic, wadfile->data, sizeof(magic));
         have_magic = TRUE;
      }
#endif
      if (have_magic && (!strncmp(magic, "IWAD", 4) ||
                         !strncmp(magic, "PWAD", 4)))
         is_wad = TRUE;
   }

   if (wadfile_name_len > 4 &&
       (!strcasecmp(wadfile->name + wadfile_name_len - 4, ".wad") ||
        !strcasecmp(wadfile->name + wadfile_name_len - 4, ".gwa")))
      is_wad = TRUE;

#ifdef MEMORY_LOW
   wadlen = filestream_get_size(wadfile->handle);
#else
   wadlen = wadfile->length;
#endif

   //jff 8/3/98 use logical output routine
   lprintf (LO_INFO," adding %s\n",wadfile->name);
   startlump = numlumps;

   if (!is_archive && !is_wad)
   {
      // single lump file
      fileinfo = &singleinfo;
      singleinfo.filepos = 0;
#ifdef MEMORY_LOW
      singleinfo.size = LONG(filestream_get_size(wadfile->handle));
#else
      singleinfo.size = (int)wadfile->length;   /* bounded above */
#endif
      ExtractFileBase(wadfile->name, singleinfo.name);
      numlumps++;
   }
   else
   {
      /* WAD file.  Everything below indexes the file by what its own
       * header claims, so the claims are checked against the file's real
       * size first.  I_Error only reports here, so each check returns:
       * left to run on, a directory offset past the end reads off the
       * end of the mapping (a fault, not a caught error), and a negative
       * lump count sizes the malloc below by a negative number.
       *
       * An archive's is that of the image made of it, and not the file's.
       */
      if (wadlen < (int64_t)sizeof(header))
      {
         I_Error("W_AddFile: %s is %lld bytes, too short to hold a wad "
                 "header", wadfile->name, (long long)wadlen);
         return;
      }
#ifdef MEMORY_LOW
      rfseek(wadfile->handle, 0, SEEK_SET);
      if (rfread(&header, sizeof(header), 1, wadfile->handle) <= 0)
      {
         I_Error("W_AddFile: read failed");
         return;
      }
#else
      memcpy(&header, wadfile->data, sizeof(header));
#endif
      if (strncmp(header.identification,"IWAD",4) &&
            strncmp(header.identification,"PWAD",4))
      {
         I_Error("W_AddFile: Wad file %s doesn't have IWAD or PWAD id", wadfile->name);
         return;
      }
      header.numlumps = LONG(header.numlumps);
      header.infotableofs = LONG(header.infotableofs);

      if (   header.numlumps     < 0
          || header.infotableofs < (int)sizeof(header)
          || (int64_t)header.infotableofs
             + (int64_t)header.numlumps * (int64_t)sizeof(filelump_t)
             > wadlen)
      {
         I_Error("W_AddFile: %s claims %d lumps at offset %d, which its "
                 "%lld bytes cannot hold", wadfile->name, header.numlumps,
                 header.infotableofs, (long long)wadlen);
         return;
      }

      length = header.numlumps*sizeof(filelump_t);
      fileinfo2free = fileinfo = malloc(length);    // killough
#ifdef MEMORY_LOW
      rfseek(wadfile->handle, header.infotableofs, SEEK_SET);
      if (rfread(fileinfo, length, 1, wadfile->handle) <= 0)
      {
         I_Error("W_AddFile: read failed");
         free(fileinfo2free);
         return;
      }
#else
      memcpy(fileinfo, &wadfile->data[header.infotableofs], length);
#endif
      numlumps += header.numlumps;
   }

   // Fill in lumpinfo
   lumpinfo = realloc(lumpinfo, numlumps*sizeof(lumpinfo_t));

   lump_p = &lumpinfo[startlump];

   for (i=startlump ; (int)i<numlumps ; i++,lump_p++, fileinfo++)
   {
      lump_p->wadfile = wadfile;                    //  killough 4/25/98
      lump_p->position = LONG(fileinfo->filepos);
      lump_p->size = LONG(fileinfo->size);
      /* a lump is read where it lies, so it has to be in the file */
      if (   lump_p->size < 0
          || (lump_p->size && (lump_p->position < 0
                            || lump_p->position >= wadlen)))
      {
         lprintf(LO_WARN, "W_AddFile: %s: %.8s is not in the file\n",
                 wadfile->name, fileinfo->name);
         lump_p->size = 0;
      }
      else if (lump_p->size > wadlen - lump_p->position && lump_p->size)
      {
         lprintf(LO_WARN, "W_AddFile: %s: %.8s is cut short\n",
                 wadfile->name, fileinfo->name);
         lump_p->size = (int)(wadlen - lump_p->position);
      }
      lump_p->li_namespace = ns_global;              // killough 4/17/98
      strncpy (lump_p->name, fileinfo->name, 8);
      lump_p->source = wadfile->src;                    // Ty 08/29/98
   }

   free(fileinfo2free);      // killough
}

// jff 1/23/98 Create routines to reorder the master directory
// putting all flats into one marked block, and all sprites into another.
// This will allow loading of sprites and flats from a PWAD with no
// other changes to code, particularly fast hashes of the lumps.
//
// killough 1/24/98 modified routines to be a little faster and smaller

static int IsMarker(const char *marker, const char *name)
{
  return !strncasecmp(name, marker, 8) ||
    // doubled first character test for single-character prefixes only
    // FF_* is valid alias for F_*, but HI_* should not allow HHI_*
    (marker[1] == '_' && *name == *marker && !strncasecmp(name+1, marker, 7));
}

// killough 4/17/98: add namespace tags

static void W_CoalesceMarkedResource(const char *start_marker,
                                     const char *end_marker,
                                     lumpinfo_namespace_t li_namespace)
{
  lumpinfo_t *marked = malloc(sizeof(*marked) * numlumps);
  size_t i, num_marked = 0, num_unmarked = 0;
  int is_marked = 0, mark_end = 0;
  lumpinfo_t *lump = lumpinfo;

  for (i=numlumps; i--; lump++)
    if (IsMarker(start_marker, lump->name))       // start marker found
      { // If this is the first start marker, add start marker to marked lumps
        if (!num_marked)
          {
            strncpy(marked->name, start_marker, 8);
            marked->size = 0;  // killough 3/20/98: force size to be 0
            marked->li_namespace = ns_global;        // killough 4/17/98
            marked->wadfile = NULL;
            num_marked = 1;
          }
        is_marked = 1;                            // start marking lumps
      }
    else
      if (IsMarker(end_marker, lump->name))       // end marker found
        {
          mark_end = 1;                           // add end marker below
          is_marked = 0;                          // stop marking lumps
        }
      else
        if (is_marked)                            // if we are marking lumps,
          {                                       // move lump to marked list
            marked[num_marked] = *lump;
            marked[num_marked++].li_namespace = li_namespace;  // killough 4/17/98
          }
        else
          lumpinfo[num_unmarked++] = *lump;       // else move down THIS list

  // Append marked list to end of unmarked list
  memcpy(lumpinfo + num_unmarked, marked, num_marked * sizeof(*marked));

  free(marked);                                   // free marked list

  numlumps = num_unmarked + num_marked;           // new total number of lumps

  if (mark_end)                                   // add end marker
    {
      lumpinfo[numlumps].size = 0;  // killough 3/20/98: force size to be 0
      lumpinfo[numlumps].wadfile = NULL;
      lumpinfo[numlumps].li_namespace = ns_global;   // killough 4/17/98
      strncpy(lumpinfo[numlumps++].name, end_marker, 8);
    }
}

// Hash function used for lump names.
// Must be mod'ed with table size.
// Can be used for any 8-character names.
// by Lee Killough

unsigned W_LumpNameHash(const char *s)
{
  unsigned hash;
  if (!s[0]) return 0;
  (void) ((hash =        toupper((unsigned char)s[0]), s[1]) &&
          (hash = hash*3+toupper((unsigned char)s[1]), s[2]) &&
          (hash = hash*2+toupper((unsigned char)s[2]), s[3]) &&
          (hash = hash*2+toupper((unsigned char)s[3]), s[4]) &&
          (hash = hash*2+toupper((unsigned char)s[4]), s[5]) &&
          (hash = hash*2+toupper((unsigned char)s[5]), s[6]) &&
          (hash = hash*2+toupper((unsigned char)s[6]),
           hash = hash*2+toupper((unsigned char)s[7]))
         );
  return hash;
}

//
// W_CheckNumForName
// Returns -1 if name not found.
//
// Rewritten by Lee Killough to use hash table for performance. Significantly
// cuts down on time -- increases Doom performance over 300%. This is the
// single most important optimization of the original Doom sources, because
// lump name lookup is used so often, and the original Doom used a sequential
// search. For large wads with > 1000 lumps this meant an average of over
// 500 were probed during every search. Now the average is under 2 probes per
// search. There is no significant benefit to packing the names into longwords
// with this new hashing algorithm, because the work to do the packing is
// just as much work as simply doing the string comparisons with the new
// algorithm, which minimizes the expected number of comparisons to under 2.
//
// killough 4/17/98: add namespace parameter to prevent collisions
// between different resources such as flats, sprites, colormaps
//

// W_FindNumFromName, an iterative version of W_CheckNumForName
// returns list of lump numbers for a given name (latest first)
//
int (W_FindNumFromName)(const char *name, lumpinfo_namespace_t li_namespace, int i)
{
  // Hash function maps the name to one of possibly numlump chains.
  // It has been tuned so that the average chain length never exceeds 2.

  // proff 2001/09/07 - check numlumps==0, this happens when called before WAD loaded
  if (numlumps == 0)
    i = -1;
  else
  {
    if (i < 0)
      i = lumpinfo[W_LumpNameHash(name) % (unsigned) numlumps].index;
    else
      i = lumpinfo[i].next;

  // We search along the chain until end, looking for case-insensitive
  // matches which also match a namespace tag. Separate hash tables are
  // not used for each namespace, because the performance benefit is not
  // worth the overhead, considering namespace collisions are rare in
  // Doom wads.

  while (i >= 0 && (strncasecmp(lumpinfo[i].name, name, 8) ||
                    lumpinfo[i].li_namespace != li_namespace))
    i = lumpinfo[i].next;
  }

  // Return the matching lump, or -1 if none found.

  return i;
}

//
// killough 1/31/98: Initialize lump hash table
//

void W_HashLumps(void)
{
  int i;

  for (i=0; i<numlumps; i++)
    lumpinfo[i].index = -1;                     // mark slots empty

  // Insert nodes to the beginning of each chain, in first-to-last
  // lump order, so that the last lump of a given name appears first
  // in any chain, observing pwad ordering rules. killough

  for (i=0; i<numlumps; i++)
    {                                           // hash function:
      int j = W_LumpNameHash(lumpinfo[i].name) % (unsigned) numlumps;
      lumpinfo[i].next = lumpinfo[j].index;     // Prepend to list
      lumpinfo[j].index = i;
    }
}

// End of lump hashing -- killough 1/31/98



// W_GetNumForName
// Calls W_CheckNumForName, but bombs out if not found.
//
int W_GetNumForName (const char* name)     // killough -- const added
{
  int i = W_CheckNumForName (name);
  if (i == -1)
    I_Error("W_GetNumForName: %.8s not found", name);
  return i;
}

// W_GetNameForNum
// Returns the name for the giiven lump number
//
char* W_GetNameForNum (const int lump)
{
  return (lump >=0 && lump < numlumps)? lumpinfo[lump].name : NULL;
}

// W_ListNumFromName
// calls W_FindNumFromName and returns the lumps in ascending order
//
int W_ListNumFromName(const char *name, int lump)
{
  int i, next;

  for (i = -1; (next = W_FindNumFromName(name, i)) >= 0; i = next)
    if (next == lump)
      break;

  return i;
}


// W_Init
// Loads each of the files in the wadfiles array.
// All files are optional, but at least one file
//  must be found.
// Files with a .wad extension are idlink files
//  with multiple lumps.
// Other files are single lumps with the base filename
//  for the lump name.
// Lump names can appear multiple times.
// The name searcher looks backwards, so a later file
//  does override all earlier ones.
//
// CPhipps - modified to use the new wadfiles array
//
wadfile_info_t *wadfiles=NULL;

size_t numwadfiles = 0; // CPhipps - size of the wadfiles array (dynamic, no limit)

/* A palette or light table too short to be one is read past its end in
 * many places.  It is left out by its name, before the names are hashed, so
 * the one of the wad below it is found. */
static void W_DropShortLumps(const char *name, int least)
{
  int i;

  for (i = 0; i < numlumps; i++)
    if (lumpinfo[i].size < least && !strncasecmp(lumpinfo[i].name, name, 8))
    {
      lprintf(LO_WARN, "W_Init: %s of %i bytes is too short, and not used\n",
              name, (int)lumpinfo[i].size);
      lumpinfo[i].name[0] = '-';
    }
}

unsigned w_inits;

void W_Init(void)
{
  w_inits++;
  // CPhipps - start with nothing

  numlumps = 0; lumpinfo = NULL;

  { // CPhipps - new wadfiles array used
    // open all the files, load headers, and count lumps
    unsigned i;
    for (i=0; i < numwadfiles; i++)
      W_AddFile(&wadfiles[i]);
  }

  if (!numlumps)
    I_Error ("W_Init: No files found");

  //jff 1/23/98
  // get all the sprites and flats into one marked block each
  // killough 1/24/98: change interface to use M_START/M_END explicitly
  // killough 4/17/98: Add namespace tags to each entry
  // killough 4/4/98: add colormap markers
  W_CoalesceMarkedResource("S_START", "S_END", ns_sprites);
  W_CoalesceMarkedResource("F_START", "F_END", ns_flats);
  W_CoalesceMarkedResource("C_START", "C_END", ns_colormaps);
  W_CoalesceMarkedResource("B_START", "B_END", ns_prboom);
  W_CoalesceMarkedResource("HI_START", "HI_END", ns_hires);
  /* modern-format PK3 members synthesized by W_TranslatePK3 */
  W_CoalesceMarkedResource("PD_START", "PD_END", ns_pk3_deferred);
  W_CoalesceMarkedResource("TX_START", "TX_END", ns_zdoom_tx);

  W_DropShortLumps("PLAYPAL", 256 * 3);
  W_DropShortLumps("COLORMAP", 256 * 33);
  W_DropShortLumps("PNAMES", 4);
  W_DropShortLumps("TEXTURE1", 4);
  W_DropShortLumps("TEXTURE2", 4);

  // killough 1/31/98: initialize lump hash table
  W_HashLumps();

  /* cph 2001/07/07 - separated cache setup */
  lprintf(LO_INFO,"W_InitCache\n");
  W_InitCache();
}

void W_Exit(void)
{
   unsigned i;
   for (i = 0; i < numwadfiles; i++)
      W_CloseFile(&wadfiles[i]);
}

static void W_FreeReplaced(void);

void W_ReleaseAllWads(void)
{
   unsigned i;
   W_DoneCache();

   for(i = 0; i < numwadfiles; i++)
   {
      /* Free the name string strdup'd in D_AddFile (system malloc,
       * which maps to Z_Malloc PU_STATIC).  This was previously
       * leaked per session because W_ReleaseAllWads wasn't called
       * from D_DoomDeinit at all -- but with that hookup added, the
       * names need releasing too or each retro_load_game leaks
       * numwadfiles strings of ~PATH_MAX bytes. */
      if(wadfiles[i].name)
      {
         free((void *)wadfiles[i].name);
         wadfiles[i].name = NULL;
      }

      W_CloseFile(&wadfiles[i]);
   }

   W_CloseDiscs();
   W_PK3Forget();
   U_PNGForget();

   numwadfiles = 0;
   free(wadfiles);
   wadfiles = NULL;
   numlumps = 0;
   free(lumpinfo);
   lumpinfo = NULL;
   W_FreeReplaced();
}

//
// W_LumpLength
// Returns the buffer size needed to load the given lump.
//
int W_LumpLength (int lump)
{
  if (lump < 0 || lump >= numlumps)
    return 0;                   /* one that is not there has nothing in it */
  return lumpinfo[lump].size;
}

/* the buffers lumps were pointed at, freed with the wads */
typedef struct replaced_s
{
  wadfile_info_t wf;
  void *data;
  struct replaced_s *next;
} replaced_t;
static replaced_t *replaced;

/* W_ReplaceLumpData
 * Repoint a lump at a malloc'd buffer, which is the lump's from then on.  Implemented through the
 * embedded-wad path, which W_ReadLump serves with a straight memcpy in
 * both normal and MEMORY_LOW builds. */
void W_ReplaceLumpData(int lump, void *data, int size)
{
  replaced_t *r;

  if (lump < 0 || lump >= numlumps)
    I_Error("W_ReplaceLumpData: %i >= numlumps", lump);
  r = (replaced_t *)calloc(1, sizeof(*r));
  if (!r)
    I_Error("W_ReplaceLumpData: out of memory");
  r->wf.embedded_data = data;
  r->wf.embedded_length = size;
  r->data = data;
  r->next = replaced;
  replaced = r;
  lumpinfo[lump].wadfile = &r->wf;
  lumpinfo[lump].position = 0;
  lumpinfo[lump].size = size;
  W_InvalidateLumpCache(lump);
}

static void W_FreeReplaced(void)
{
  while (replaced)
  {
    replaced_t *r = replaced;
    replaced = r->next;
    free(r->data);
    free(r);
  }
}

/* W_LumpMemory
 * Where the lump lies in memory, at any alignment; NULL if it is empty or
 * is read from the file (MEMORY_LOW).  Good until the wads are released,
 * for a lump that is replaced as well, and never to be written to. */
const void *W_LumpMemory(int lump)
{
  const lumpinfo_t     *l = &lumpinfo[lump];
  const wadfile_info_t *f;

  if (lump < 0 || lump >= numlumps || !(f = l->wadfile) || l->size <= 0)
    return NULL;
  if (f->embedded_data)
    return &f->embedded_data[l->position];
#ifndef MEMORY_LOW
  if (f->data)
    return &f->data[l->position];
#endif
  return NULL;
}

dbool W_LumpIsMapped(int lump)
{
#if !defined(MEMORY_LOW) && defined(HAVE_MMAP)
  const wadfile_info_t *f = lumpinfo[lump].wadfile;
  return f && !f->embedded_data && f->mmapped;
#else
  (void)lump;
  return FALSE;
#endif
}

/* W_ReadLumpHead
 * The first `size` bytes of a lump that has as many, without the rest. */
dbool W_ReadLumpHead(int lump, void *dest, int size)
{
  const lumpinfo_t *l   = &lumpinfo[lump];
  const void       *mem = W_LumpMemory(lump);

  if (!l->wadfile || l->size < size)
    return FALSE;
  if (mem)
  {
    memcpy(dest, mem, size);
    return TRUE;
  }
#ifdef MEMORY_LOW
  return rfseek(l->wadfile->handle, l->position, SEEK_SET) == 0
      && rfread(dest, size, 1, l->wadfile->handle) == 1;
#else
  return FALSE;
#endif
}

//
// W_ReadLump
// Loads the lump into the given buffer,
//  which must be >= W_LumpLength().
//

void W_ReadLump(int lump, void *dest)
{
  lumpinfo_t *l   = lumpinfo + lump;
  const void *mem = W_LumpMemory(lump);

  if (mem)
    memcpy(dest, mem, l->size);
#ifdef MEMORY_LOW
  else if (l->wadfile && !l->wadfile->embedded_data)
  {
    if (l->size > 0)
    {
      rfseek(l->wadfile->handle, l->position, SEEK_SET);
      if (rfread(dest, l->size, 1, l->wadfile->handle) <= 0)
        I_Error("W_ReadLump: read failed");
    }
    else
      I_Error("W_ReadLump: attempt to read lump of zero size");
  }
#endif
}
