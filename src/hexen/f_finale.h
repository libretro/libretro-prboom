#ifndef HEXEN_F_FINALE_H
#define HEXEN_F_FINALE_H

#include "doomtype.h"
#include "d_event.h"

void  Hexen_F_StartFinale(void);
void  Hexen_F_Save(int *words);
void  Hexen_F_Load(const int *words);
dbool Hexen_F_Responder(event_t *event);
void  Hexen_F_Ticker(void);
void  Hexen_F_Drawer(void);

#endif
