#ifndef HEXEN_IN_LUDE_H
#define HEXEN_IN_LUDE_H

#include "d_player.h"

void Hexen_IN_Start(wbstartstruct_t *wbstartstruct);
void Hexen_IN_Ticker(void);
void Hexen_IN_Drawer(void);
/* is there nothing to draw: no text to leave the maps with, or it is over */
dbool Hexen_IN_Blank(void);
struct wi_state;
void Hexen_IN_Save(struct wi_state *save);
void Hexen_IN_Load(const struct wi_state *save);

#endif
