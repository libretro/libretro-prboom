/* p_zacs.h: ZDoom ACS virtual machine.
 *
 * Runs the enhanced ACS object formats ZDoom-era maps carry in their
 * BEHAVIOR lumps: raw ACS0, big-enhanced ACSE, and acc's default
 * little-enhanced ACSe (packed variable-width pcodes) including the
 * ACS0-wrapped compatibility layout.  Covers the full ZDoom pcode set:
 * every opcode decodes its operands correctly (the interpreter can never
 * desync on unknown bytecode); opcodes whose semantics this engine
 * cannot honour yet execute as stack-disciplined no-ops and report
 * themselves once.
 *
 * This VM is separate from the Hexen game's p_acs interpreter: the
 * Hexen game keeps its vanilla VM and savegame format untouched; the
 * zdoom map format routes its ACS specials here. */

#ifndef __P_ZACS__
#define __P_ZACS__

#include "doomtype.h"
#include "r_defs.h"
#include "p_mobj.h"

/* Parse the BEHAVIOR lump for the current level.  Returns true when at
 * least one script was registered.  Frees the previous level's tables. */
dbool Z_ACSLoadBehavior(int lump);

/* Parse a root LOADACS lump into the global ACS-library list.  Call once at
 * startup, after the wads are open; the libraries it names are then loaded
 * for every map alongside that map's own BEHAVIOR imports. */
void Z_ACSLoadGlobalLibraries(void);

/* True when the current level has ZACS scripts loaded. */
dbool Z_ACSActive(void);

/* Run all OPEN scripts (called once from P_SetupLevel after spawn). */
void Z_ACSRunOpenScripts(void);

/* On-screen HudMessage text: tick the hold timers, draw the live messages,
 * and clear them all (level start / reset). */
void Z_ACSHudTicker(void);
void Z_ACSHudDrawer(void);
void Z_ACSHudClear(void);
/* ACS_Execute / ACS_ExecuteAlways.  args may be NULL. */
dbool Z_ACSStart(int number, int map, const int *args, int argc,
                 mobj_t *activator, line_t *line, int side, dbool always);

/* ACS_NamedExecute / ACS_NamedExecuteAlways: identify the script by name.
 * name_index is an index into the active behavior's string table. */
dbool Z_ACSStartNamed(int name_index, int map, const int *args, int argc,
                      mobj_t *activator, line_t *line, int side, dbool always);

/* Start a named script by name string (for non-VM callers, e.g. a DECORATE
 * actor's ACS_NamedExecuteAlways state action). */
dbool Z_ACSStartNamedStr(const char *name, const int *args, int argc,
                         mobj_t *activator, dbool always);

dbool Z_ACSNamedRunning(const char *name);

/* Run a named script synchronously and return its SetResultValue (for
 * DECORATE CallACS()).  Intended for short function-style scripts. */
int Z_ACSCallNamedSync(const char *name, mobj_t *activator);

/* World and global variables begin at 0 with a new game. */
void Z_ACSInitNewGame(void);

/* The scripts of the level that was, which is gone. */
void Z_ACSReset(void);

/* For a savegame, by p_saveg.c: the scripts that run, in among the thinkers
 * that are no things, and all they can see of their own.  The things are
 * those of the savegame, in order. */
void Z_ACSArchive(void);
void Z_ACSUnArchive(mobj_t **things, int count);
/* what outlives a level: world and global variables, and their arrays */
void Z_ACSArchiveWorld(void);
void Z_ACSUnArchiveWorld(void);
void Z_ACSForget(void);           /* none run: a savegame without them */

/* The tables of colours scripts have made; -1 and NULL for no such. */
int            Z_ACSTranslationId(const uint8_t *table);
const uint8_t *Z_ACSTranslation(int id);

/* True if any root LOADACS global ACS libraries are present. */
dbool Z_ACSHasGlobalLibs(void);

dbool Z_ACSSuspend(int number);
dbool Z_ACSTerminate(int number);

/* Per-player ENTER scripts (hook point; currently invoked with the
 * console player from Z_ACSRunOpenScripts). */
void Z_ACSRunEnterScripts(mobj_t *playermo);

/* The strings the level's scripts have, one after another: NULL past the
 * last. */
const char *Z_ACSString(int i);

#endif
