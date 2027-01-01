//-----------------------------------------------------------------------------
//
// Copyright 2017 Christoph Oelckers
// Copyright 2019 Fernando Carmona Varo
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU Lesser General Public License as published by
// the Free Software Foundation, either version 2 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program.  If not, see http://www.gnu.org/licenses/
//
//-----------------------------------------------------------------------------

#include "config.h"
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#include "doomdef.h"
#include "info.h"
#include "dsda_hacked.h"
#include "u_zmapinfo.h"
#include "m_misc.h"
#include "g_game.h"
#include "u_scanner.h"

#include "u_mapinfo.h"

void M_AddEpisode(const char *map, char *def);

umapinfo_t U_mapinfo;

// -----------------------------------------------
//
//
// -----------------------------------------------

static void FreeMap(mapentry_t *mape)
{
  if (mape->mapname) free(mape->mapname);
  if (mape->levelname) free(mape->levelname);
  if (mape->intertext) free(mape->intertext);
  if (mape->intertextsecret) free(mape->intertextsecret);
  mape->mapname = NULL;
  free(mape->bossactions);
  mape->bossactions = NULL;
}

static void ReplaceString(char **pptr, const char *newstring)
{
  if (*pptr != NULL) free(*pptr);
  *pptr = strdup(newstring);
}


// -----------------------------------------------
// Parses a set of string and concatenates them
// Returns a pointer to the string (must be freed)
// -----------------------------------------------
static char *ParseMultiString(u_scanner_t* s, int error)
{
  char *build = NULL;

  if (U_CheckToken(s, TK_Identifier))
  {
    if (!strcasecmp(s->string, "clear"))
    {
      return strdup("-"); // this was explicitly deleted to override the default.
    }
    else
    {
      U_Error(s, "Either 'clear' or string constant expected");
    }
  }

  do
  {
    U_MustGetToken(s, TK_StringConst);
    if (build == NULL) build = strdup(s->string);
    else
    {
      size_t oldlen = strlen(build);
      size_t newlen = oldlen + strlen(s->string) + 2;

      build = (char*)realloc(build, newlen);
      build[oldlen] = '\n';
      strcpy(build + oldlen + 1, s->string);
      build[newlen-1] = 0;
    }
  } while (U_CheckToken(s, ','));
  return build;
}


// -----------------------------------------------
// Parses a lump name. The buffer must be at least 9 characters.
// If parsed name is longer than 8 chars, sets NULL pointer.
//
// returns 1 on successfully parsing an element
//         0 on parse error in last read token
// -----------------------------------------------
static int ParseLumpName(u_scanner_t* s, char *buffer)
{
  if (!U_MustGetToken(s, TK_StringConst))
    return 0;

  if (strlen(s->string) > 8)
  {
    U_Error(s, "String too long. Maximum size is 8 characters.");
    return 1; // not a parse error
  }
  strncpy(buffer, s->string, 8);
  buffer[8] = 0;
  M_Strupr(buffer);
  return 1;
}


// -----------------------------------------------
// Parses a standard property that is already known
// These do not get stored in the property list
// but in dedicated struct member variables.
//
// returns 1 on successfully parsing an element
//         0 on parse error in last read token
// -----------------------------------------------
static int ParseStandardProperty(u_scanner_t* s, mapentry_t *mape)
{
  char *pname;
  int status = 1; // 1 for success, 0 for parse error
  if (!U_MustGetToken(s, TK_Identifier))
    return 0;

  pname = strdup(s->string);
  U_MustGetToken(s, '=');

  if (!strcasecmp(pname, "levelname"))
  {
    if (U_MustGetToken(s, TK_StringConst))
      ReplaceString(&mape->levelname, s->string);
  }
  else if (!strcasecmp(pname, "episode"))
  {
    char *lname = ParseMultiString(s, 1);
    if (lname)
    {
      /* the menu has its text from there */
      char *kept = dsda_KeepString(lname);
      free(lname);
      if (kept)
        M_AddEpisode(mape->mapname, kept);
    }
  }
  else if (!strcasecmp(pname, "next"))
  {
    status = ParseLumpName(s, mape->nextmap);
    if (!G_ValidateMapName(mape->nextmap, NULL, NULL))
    {
      U_Error(s, "Invalid map name %s.", mape->nextmap);
      status = 0;
    }
  }
  else if (!strcasecmp(pname, "nextsecret"))
  {
    status = ParseLumpName(s, mape->nextsecret);
    if (!G_ValidateMapName(mape->nextsecret, NULL, NULL))
    {
      U_Error(s, "Invalid map name %s", mape->nextmap);
      status = 0;
    }
  }
  else if (!strcasecmp(pname, "levelpic"))
  {
    status = ParseLumpName(s, mape->levelpic);
  }
  else if (!strcasecmp(pname, "skytexture"))
  {
    status = ParseLumpName(s, mape->skytexture);
  }
  else if (!strcasecmp(pname, "music"))
  {
    status = ParseLumpName(s, mape->music);
  }
  else if (!strcasecmp(pname, "endpic"))
  {
    status = ParseLumpName(s, mape->endpic);
  }
  else if (!strcasecmp(pname, "endcast"))
  {
    U_MustGetToken(s, TK_BoolConst);
    if (s->boolean) strcpy(mape->endpic, "$CAST");
    else strcpy(mape->endpic, "-");
  }
  else if (!strcasecmp(pname, "endbunny"))
  {
    U_MustGetToken(s, TK_BoolConst);
    if (s->boolean) strcpy(mape->endpic, "$BUNNY");
    else strcpy(mape->endpic, "-");
  }
  else if (!strcasecmp(pname, "endgame"))
  {
    U_MustGetToken(s, TK_BoolConst);
    if (s->boolean) strcpy(mape->endpic, "!");
    else strcpy(mape->endpic, "-");
  }
  else if (!strcasecmp(pname, "exitpic"))
  {
    status = ParseLumpName(s, mape->exitpic);
  }
  else if (!strcasecmp(pname, "enterpic"))
  {
    status = ParseLumpName(s, mape->enterpic);
  }
  else if (!strcasecmp(pname, "nointermission"))
  {
    if (U_MustGetToken(s, TK_BoolConst))
      mape->nointermission = s->boolean;
  }
  else if (!strcasecmp(pname, "partime"))
  {
    if (U_MustGetInteger(s))
      mape->partime = (int) ((unsigned) TICRATE * s->number);
  }
  else if (!strcasecmp(pname, "intertext"))
  {
    char *lname = ParseMultiString(s, 1);
    if (lname)
    {
      free(mape->intertext);
      mape->intertext = lname;
    }
    else
      status = 0;
  }
  else if (!strcasecmp(pname, "intertextsecret"))
  {
    char *lname = ParseMultiString(s, 1);
    if (lname)
    {
      free(mape->intertextsecret);
      mape->intertextsecret = lname;
    }
    else
      status = 0;
  }
  else if (!strcasecmp(pname, "interbackdrop"))
  {
    status = ParseLumpName(s, mape->interbackdrop);
  }
  else if (!strcasecmp(pname, "intermusic"))
  {
    status = ParseLumpName(s, mape->intermusic);
  }
  else if (!strcasecmp(pname, "bossaction"))
  {
    if (U_MustGetToken(s, TK_Identifier))
    {
      if (!strcasecmp(s->string, "clear"))
      {
        // mark level free of boss actions
        if (mape->bossactions) free(mape->bossactions);
        mape->bossactions = NULL;
        mape->numbossactions = -1;
      }
      else
      {
        int i, special, tag;
        int of_patch = -1;
        // A thing that a DEHACKED patch adds has no name but its number: the
        // thing 157 of the patch is Deh_Actor_156, as it is for other ports.
        // (one the patch does not have yet may be past the end of the table)
        if (!strncasecmp(s->string, "Deh_Actor_", 10) && isdigit((unsigned char)s->string[10]))
          of_patch = MAX(-1, MIN(atoi(s->string + 10), 999999));
        for (i = 0; i < MAX(num_mobj_types, of_patch + 1); i++)
        {
          if (i == of_patch || (i < num_mobj_types && mobjinfo[i].actorname != NULL
                && !strcasecmp(s->string, mobjinfo[i].actorname)))
          {
            U_MustGetToken(s, ',');
            U_MustGetInteger(s);
            special = s->number;
            U_MustGetToken(s, ',');
            U_MustGetInteger(s);
            tag = s->number;
            // allow no 0-tag specials here, unless a level exit.
            if (tag != 0 || special == 11 || special == 51 || special == 52 || special == 124)
            {
              if (mape->numbossactions == -1) mape->numbossactions = 1;
              else mape->numbossactions++;
              mape->bossactions = (bossaction_t *)realloc(mape->bossactions,
                                                        sizeof(bossaction_t)*mape->numbossactions);
              mape->bossactions[mape->numbossactions - 1].type = i;
              mape->bossactions[mape->numbossactions - 1].special = special;
              mape->bossactions[mape->numbossactions - 1].tag = tag;
            }
            break;
          }
        }
        if (i >= MAX(num_mobj_types, of_patch + 1))
        {
          U_Error(s, "bossaction: unknown thing type '%s'", s->string);
          while (U_CheckToken(s, ','))    // nor are its numbers anything
            U_GetNextToken(s, TRUE);
        }
      }
    }
  }
  // If no known property name was given, skip all comma-separated values after the = sign
  else if (s->token == '=') do
  {
    U_GetNextToken(s, TRUE);
  } while (U_CheckToken(s, ','));

  free(pname);
  return status;
}

// -----------------------------------------------
//
// Parses a complete map entry
//
// -----------------------------------------------

static int ParseMapEntry(u_scanner_t *s, mapentry_t *val)
{
  val->mapname = NULL;

  if(!U_MustGetIdentifier(s, "map"))
    return 0;

  U_MustGetToken(s, TK_Identifier);
  if (!G_ValidateMapName(s->string, NULL, NULL))
  {
    U_Error(s, "Invalid map name %s", s->string);
    return 0;
  }

  ReplaceString(&val->mapname, s->string);
  U_MustGetToken(s, '{');
  while(!U_CheckToken(s, '}'))
  {
    // If there was an error parsing, skip to next token
    // (an error returns: at the end of the text there is none to skip to)
    if(!ParseStandardProperty(s, val) && !U_GetNextToken(s, TRUE))
      break;
  }
  return 1;
}


// -----------------------------------------------
//
// Parses a complete UMAPINFO lump
//
// -----------------------------------------------

int U_ParseMapInfo(const char *buffer, size_t length)
{
  unsigned int i;
  u_scanner_t scanner = U_ScanOpen(buffer, length, "UMAPINFO");

  while (U_HasTokensLeft(&scanner))
  {
    mapentry_t parsed = { 0 };
    if (!ParseMapEntry(&scanner, &parsed))
    {
      U_Error(&scanner, "Skipping entry: %s", scanner.string);
      // a token that was looked at and not taken is still the next one
      if (!scanner.needNext)
        U_GetNextToken(&scanner, TRUE);
      continue;
    }

    // Does this property already exist? If yes, replace it.
    for(i = 0; i < U_mapinfo.mapcount; i++)
    {
      if (!strcmp(parsed.mapname, U_mapinfo.maps[i].mapname))
      {
        FreeMap(&U_mapinfo.maps[i]);
        U_mapinfo.maps[i] = parsed;
        break;
      }
    }
    // Not found so create a new one.
    if (i == U_mapinfo.mapcount)
    {
      U_mapinfo.mapcount++;
      U_mapinfo.maps = (mapentry_t*)realloc(U_mapinfo.maps, sizeof(mapentry_t)*U_mapinfo.mapcount);
      U_mapinfo.maps[U_mapinfo.mapcount-1] = parsed;
    }
  }
  U_ScanClose(&scanner);
  return 1;
}



void U_FreeMapInfo()
{
  unsigned i;

  for(i = 0; i < U_mapinfo.mapcount; i++)
  {
    FreeMap(&U_mapinfo.maps[i]);
  }
  free(U_mapinfo.maps);
  U_mapinfo.maps = NULL;
  U_mapinfo.mapcount = 0;
  U_mapinfo.translated = 0;
  U_FreeZMapInfo();
}
