/*
  Hatari - vme_lightning.h

  This file is distributed under the GNU General Public License, version 2
  or at your option any later version. Read the file gpl.txt for details.
*/
#ifndef HATARI_VME_LIGHTNING_H
#define HATARI_VME_LIGHTNING_H

#include "vme.h"

extern bool Lightning_IsEnabled(void);
extern const VME_CARD *Lightning_Init(void);
extern void Lightning_Info(FILE *fp, uint32_t arg);

#endif /* HATARI_VME_LIGHTNING_H */
