/* Heretic intermission entry points (see in_lude.c). */
#ifndef HERETIC_IN_LUDE_H
#define HERETIC_IN_LUDE_H

#include "wi_stuff.h"

void IN_Start(wbstartstruct_t *wbstartstruct);
void IN_Ticker(void);
void IN_Drawer(void);

/* for a save state */
#define IN_WORDS 18
void IN_Save(int *words);
void IN_Load(const int *words, wbstartstruct_t *wbstartstruct);

#endif
