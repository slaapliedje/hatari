/*
  Hatari - vme_atw800.h

  This file is distributed under the GNU General Public License, version 2
  or at your option any later version. Read the file gpl.txt for details.
*/

#ifndef HATARI_VME_ATW800_H
#define HATARI_VME_ATW800_H

#include "vme.h"

extern const VME_CARD *ATW800_Init(void);
extern void ATW800_T425_InterruptHandler(void);

#endif /* HATARI_VME_ATW800_H */
