/*
  Hatari - dlgHardDisk.c

  This file is distributed under the GNU General Public License, version 2
  or at your option any later version. Read the file gpl.txt for details.
*/
const char DlgHardDisk_fileid[] = "Hatari dlgHardDisk.c";

#include <assert.h>
#include <string.h>
#include "main.h"
#include "configuration.h"
#include "dialog.h"
#include "sdlgui.h"
#include "filename.h"


#define DISKDLG_ACSIPREVID         4
#define DISKDLG_ACSIID             6
#define DISKDLG_ACSINEXTID         7
#define DISKDLG_ACSIEJECT          8
#define DISKDLG_ACSIBROWSE         9
#define DISKDLG_ACSINAME          10
#define DISKDLG_SCSIPREVID        13
#define DISKDLG_SCSIID            15
#define DISKDLG_SCSINEXTID        16
#define DISKDLG_SCSIEJECT         17
#define DISKDLG_SCSIBROWSE        18
#define DISKDLG_SCSINET           19
#define DISKDLG_SCSINAME          20
#define DISKDLG_IDEPREVID         23
#define DISKDLG_IDEID             25
#define DISKDLG_IDENEXTID         26
#define DISKDLG_IDESWAPOFF        28
#define DISKDLG_IDESWAPON         29
#define DISKDLG_IDESWAPAUTO       30
#define DISKDLG_IDEEJECT          31
#define DISKDLG_IDEBROWSE         32
#define DISKDLG_IDENAME           33
#define DISKDLG_GEMDOSEJECT       36
#define DISKDLG_GEMDOSBROWSE      37
#define DISKDLG_GEMDOSNAME        38
#define DISKDLG_GEMDOSCONV        39
#define DISKDLG_DRIVESKIP         40
#define DISKDLG_PROTOFF           42
#define DISKDLG_PROTON            43
#define DISKDLG_PROTAUTO          44
#define DISKDLG_BOOTHD            45
#define DISKDLG_EXIT              46

static char acsi_id_txt[2];
static char scsi_id_txt[2];
static char ide_id_txt[2];
static char dlgname_gdos[64], dlgname_acsi[64];
static char dlgname_scsi[64], dlgname_ide[64];

/* The disks dialog: */
static SGOBJ diskdlg[] =
{
	{ SGBOX, 0, 0, 0,0, 64,25, NULL },
	{ SGTEXT, 0, 0, 27,1, 10,1, "Hard disks" },

	{ SGBOX, 0, 0, 1,3, 62,2, NULL },
	{ SGBOX, 0, 0, 1,3, 62,1, NULL },
	{ SGBUTTON, 0, 0,  1,3, 3,1, "\x04" },
	{ SGTEXT, 0, 0, 5,3, 7,1, "ACSI HD" },
	{ SGTEXT, 0, 0, 13,3, 3,1, acsi_id_txt },
	{ SGBUTTON, 0, 0, 15,3, 3,1, "\x03" },
	{ SGBUTTON, 0, 0, 47,3, 7,1, "Ejec_t" },
	{ SGBUTTON, 0, 0, 55,3, 8,1, "Brow_se" },
	{ SGTEXT, 0, 0, 2,4, 60,1, dlgname_acsi },

	{ SGBOX, 0, 0, 1,6, 62,2, NULL },
	{ SGBOX, 0, 0, 1,6, 62,1, NULL },
	{ SGBUTTON, 0, 0,  1,6, 3,1, "\x04" },
	{ SGTEXT, 0, 0, 5,6, 9,1, "SCSI HD" },
	{ SGTEXT, 0, 0, 13,6, 1,1, scsi_id_txt },
	{ SGBUTTON, 0, 0, 15,6, 3,1, "\x03" },
	{ SGBUTTON, 0, 0, 47,6, 7,1, "Eje_ct" },
	{ SGBUTTON, 0, 0, 55,6, 8,1, "Bro_wse" },
	{ SGBUTTON, 0, 0, 38,6, 8,1, "Networ_k" },
	{ SGTEXT, 0, 0, 2,7, 60,1, dlgname_scsi },

	{ SGBOX, 0, 0, 1,9, 62,2, NULL },
	{ SGBOX, 0, 0, 1,9, 62,1, NULL },
	{ SGBUTTON, 0, 0,  1,9, 3,1, "\x04" },
	{ SGTEXT, 0, 0, 5,9, 19,1, "IDE HD" },
	{ SGTEXT, 0, 0, 12,9, 1,1, ide_id_txt },
	{ SGBUTTON, 0, 0, 15,9, 3,1, "\x03" },
	{ SGTEXT, 0, 0, 19,9, 9,1, "Byteswap:" },
	{ SGRADIOBUT, 0, 0, 29,9, 5,1, "Off" },
	{ SGRADIOBUT, 0, 0, 35,9, 4,1, "On" },
	{ SGRADIOBUT, 0, 0, 40,9, 6,1, "Auto" },
	{ SGBUTTON, 0, 0, 47,9, 7,1, "E_ject" },
	{ SGBUTTON, 0, 0, 55,9, 8,1, "Br_owse" },
	{ SGTEXT, 0, 0, 2,10, 60,1, dlgname_ide },

	{ SGBOX, 0, 0, 1,12, 62,8, NULL },
	{ SGTEXT, 0, 0, 2,12, 13,1, "GEMDOS drive:" },
	{ SGBUTTON, 0, 0, 47,12, 7,1, "_Eject" },
	{ SGBUTTON, 0, 0, 55,12, 8,1, "B_rowse" },
	{ SGTEXT, 0, 0, 3,13, 58,1, dlgname_gdos },

	{ SGCHECKBOX, 0, 0, 8,15, 43,1, "Atari <-> _host 8-bit file name conversion" },
	{ SGCHECKBOX, 0, 0, 8,16, 46,1, "Add GEMDOS HD after ACSI/SCSI/IDE _partitions" },

	{ SGTEXT, 0, 0, 8,18, 31,1, "Write protection:" },
	{ SGRADIOBUT, 0, 0, 26,18, 5,1, "O_ff" },
	{ SGRADIOBUT, 0, 0, 32,18, 4,1, "O_n" },
	{ SGRADIOBUT, 0, 0, 37,18, 6,1, "_Auto" },

	{ SGCHECKBOX, 0, 0, 2,21, 21,1, "_Boot from hard disk" },

	{ SGBUTTON, SG_DEFAULT, 0, 22,23, 20,1, "Back to main menu" },
	{ SGSTOP, 0, 0, 0,0, 0,0, NULL }
};


/* The DaynaPORT dialog: what --scsi-net <id>=<net> takes, for one SCSI id */
#define NETDLG_SPEC     3
#define NETDLG_OK       9
#define NETDLG_CANCEL  10
#define NETDLG_SPEC_LEN 54

static char dlgnet_title[40];
static char dlgnet_spec[NETDLG_SPEC_LEN+1];

static SGOBJ netdlg[] =
{
	{ SGBOX, 0, 0, 0,0, 58,14, NULL },
	{ SGTEXT, 0, 0, 2,1, 36,1, dlgnet_title },
	{ SGTEXT, 0, 0, 2,3, 13,1, "Host network:" },
	{ SGEDITFIELD, 0, 0, 2,4, NETDLG_SPEC_LEN,1, dlgnet_spec },
	{ SGTEXT, 0, 0, 2,6, 54,1, "slirp[,hostfwd=tcp:<hostport>-:<guestport>]  NAT, any OS" },
	{ SGTEXT, 0, 0, 2,7, 54,1, "pcap:<interface>   bridged (list them with pcap:list)" },
	{ SGTEXT, 0, 0, 2,8, 54,1, "<name>             a Linux TAP interface you own" },
	{ SGTEXT, 0, 0, 2,9, 54,1, "Options: ,rom = real ROM gating   ,wedge=<frames>" },
	{ SGTEXT, 0, 0, 2,10, 54,1, "Takes effect after a reset." },
	{ SGBUTTON, SG_DEFAULT, 0, 14,12, 8,1, "OK" },
	{ SGBUTTON, SG_CANCEL, 0, 36,12, 8,1, "Cancel" },
	{ SGSTOP, 0, 0, 0,0, 0,0, NULL }
};


/**
 * Ask for the host network of a DaynaPORT adapter at SCSI id and, on OK,
 * make the slot that adapter. Returns true when the slot changed.
 */
static bool DlgHardDisk_Network(int id)
{
	CNF_SCSIDEV *dev = &ConfigureParams.Scsi[id];

	snprintf(dlgnet_title, sizeof(dlgnet_title), "DaynaPORT SCSI/Link at SCSI id %d", id);
	if (dev->bUseDevice && dev->nDeviceType == SCSI_DEVTYPE_NETWORK)
	{
		strncpy(dlgnet_spec, dev->sNetworkIf, NETDLG_SPEC_LEN);
		dlgnet_spec[NETDLG_SPEC_LEN] = '\0';
	}
	else
	{
		strcpy(dlgnet_spec, "slirp");
	}

	SDLGui_CenterDlg(netdlg);
	if (SDLGui_DoDialog(netdlg) != NETDLG_OK || dlgnet_spec[0] == '\0')
		return false;

	strcpy(dev->sNetworkIf, dlgnet_spec);
	dev->nDeviceType = SCSI_DEVTYPE_NETWORK;
	dev->bUseDevice = true;
	return true;
}


static void DlgHardDisk_PrepAcsi(int id)
{
	if (ConfigureParams.Acsi[id].bUseDevice)
	{
		FileName_Shrink(dlgname_acsi, ConfigureParams.Acsi[id].sDeviceFile,
		                diskdlg[DISKDLG_ACSINAME].w);
	}
	else
	{
		dlgname_acsi[0] = '\0';
	}

	acsi_id_txt[0] = '0' + id;
	acsi_id_txt[1] = 0;
}

static void DlgHardDisk_PrepScsi(int id)
{
	if (ConfigureParams.Scsi[id].bUseDevice
	    && ConfigureParams.Scsi[id].nDeviceType == SCSI_DEVTYPE_NETWORK)
	{
		char net[sizeof(ConfigureParams.Scsi[id].sNetworkIf) + 16];

		snprintf(net, sizeof(net), "DaynaPORT: %s", ConfigureParams.Scsi[id].sNetworkIf);
		FileName_Shrink(dlgname_scsi, net, diskdlg[DISKDLG_SCSINAME].w);
	}
	else if (ConfigureParams.Scsi[id].bUseDevice)
	{
		FileName_Shrink(dlgname_scsi, ConfigureParams.Scsi[id].sDeviceFile,
		                diskdlg[DISKDLG_SCSINAME].w);
	}
	else
	{
		dlgname_scsi[0] = '\0';
	}

	scsi_id_txt[0] = '0' + id;
	scsi_id_txt[1] = 0;
}

static void DlgHardDisk_PrepIde(int id)
{
	int idx;

	if (ConfigureParams.Ide[id].bUseDevice)
	{
		FileName_Shrink(dlgname_ide, ConfigureParams.Ide[id].sDeviceFile,
		                diskdlg[DISKDLG_IDENAME].w);
	}
	else
	{
		dlgname_ide[0] = '\0';
	}

	for (idx = DISKDLG_IDESWAPOFF; idx <= DISKDLG_IDESWAPAUTO; idx++)
		diskdlg[idx].state &= ~SG_SELECTED;
	diskdlg[DISKDLG_IDESWAPOFF + ConfigureParams.Ide[id].nByteSwap].state |= SG_SELECTED;

	ide_id_txt[0] = '0' + id;
	ide_id_txt[1] = '\0';
}

static void DlgHardDisk_ReadBackIdeByteSwapSetting(int id)
{
	int idx;

	for (idx = DISKDLG_IDESWAPOFF; idx <= DISKDLG_IDESWAPAUTO; idx++)
	{
		if (diskdlg[idx].state & SG_SELECTED)
		{
			ConfigureParams.Ide[id].nByteSwap = idx - DISKDLG_IDESWAPOFF;
			break;
		}
	}
}

/**
 * Show and process the hard disk dialog.
 */
void DlgHardDisk_Main(void)
{
	int but, i;
	static int a_id, s_id, i_id;

	SDLGui_CenterDlg(diskdlg);

	/* Set up dialog to actual values: */

	/* Boot from harddisk? */
	if (ConfigureParams.HardDisk.bBootFromHardDisk)
		diskdlg[DISKDLG_BOOTHD].state |= SG_SELECTED;
	else
		diskdlg[DISKDLG_BOOTHD].state &= ~SG_SELECTED;

	/* Hard disk images: */
	DlgHardDisk_PrepAcsi(a_id);
	DlgHardDisk_PrepScsi(s_id);
	DlgHardDisk_PrepIde(i_id);

	/* GEMDOS hard disk directory: */
	if (ConfigureParams.HardDisk.bUseHardDiskDirectories)
		FileName_Shrink(dlgname_gdos, ConfigureParams.HardDisk.szHardDiskDirectories[0],
		                diskdlg[DISKDLG_GEMDOSNAME].w);
	else
		dlgname_gdos[0] = '\0';
	diskdlg[DISKDLG_GEMDOSNAME].txt = dlgname_gdos;
	if (ConfigureParams.HardDisk.bFilenameConversion)
		diskdlg[DISKDLG_GEMDOSCONV].state |= SG_SELECTED;
	else
		diskdlg[DISKDLG_GEMDOSCONV].state &= ~SG_SELECTED;
	if (ConfigureParams.HardDisk.nGemdosDrive == DRIVE_SKIP)
		diskdlg[DISKDLG_DRIVESKIP].state |= SG_SELECTED;
	else
		diskdlg[DISKDLG_DRIVESKIP].state &= ~SG_SELECTED;

	/* Write protection */
	for (i = DISKDLG_PROTOFF; i <= DISKDLG_PROTAUTO; i++)
	{
		diskdlg[i].state &= ~SG_SELECTED;
	}
	diskdlg[DISKDLG_PROTOFF+ConfigureParams.HardDisk.nWriteProtection].state |= SG_SELECTED;

	/* Draw and process the dialog */
	do
	{
		but = SDLGui_DoDialog(diskdlg);
		switch (but)
		{
		 case DISKDLG_ACSIPREVID:
			if (a_id > 0)
			{
				--a_id;
				DlgHardDisk_PrepAcsi(a_id);
			}
			break;
		 case DISKDLG_ACSINEXTID:
			if (a_id < 7)
			{
				++a_id;
				DlgHardDisk_PrepAcsi(a_id);
			}
			break;
		 case DISKDLG_ACSIEJECT:
			ConfigureParams.Acsi[a_id].bUseDevice = false;
			dlgname_acsi[0] = '\0';
			break;
		 case DISKDLG_ACSIBROWSE:
			if (SDLGui_FileConfSelect("ACSI HD image:", dlgname_acsi,
			                          ConfigureParams.Acsi[a_id].sDeviceFile,
			                          diskdlg[DISKDLG_ACSINAME].w, false))
				ConfigureParams.Acsi[a_id].bUseDevice = true;
			break;

		 case DISKDLG_SCSIPREVID:
			if (s_id > 0)
			{
				--s_id;
				DlgHardDisk_PrepScsi(s_id);
			}
			break;
		 case DISKDLG_SCSINEXTID:
			if (s_id < 7)
			{
				++s_id;
				DlgHardDisk_PrepScsi(s_id);
			}
			break;
		 case DISKDLG_SCSIEJECT:
			ConfigureParams.Scsi[s_id].bUseDevice = false;
			dlgname_scsi[0] = '\0';
			break;
		 case DISKDLG_SCSIBROWSE:
			if (SDLGui_FileConfSelect("SCSI HD image:", dlgname_scsi,
			                          ConfigureParams.Scsi[s_id].sDeviceFile,
			                          diskdlg[DISKDLG_SCSINAME].w, false))
			{
				ConfigureParams.Scsi[s_id].bUseDevice = true;
				ConfigureParams.Scsi[s_id].nDeviceType = SCSI_DEVTYPE_DISK;
			}
			break;
		 case DISKDLG_SCSINET:
			if (DlgHardDisk_Network(s_id))
				DlgHardDisk_PrepScsi(s_id);
			break;

		 case DISKDLG_IDEPREVID:
			DlgHardDisk_ReadBackIdeByteSwapSetting(i_id);
			if (i_id > 0)
			{
				--i_id;
				DlgHardDisk_PrepIde(i_id);
			}
			break;
		 case DISKDLG_IDENEXTID:
			DlgHardDisk_ReadBackIdeByteSwapSetting(i_id);
			if (i_id < 1)
			{
				++i_id;
				DlgHardDisk_PrepIde(i_id);
			}
			break;
		 case DISKDLG_IDEEJECT:
			ConfigureParams.Ide[i_id].bUseDevice = false;
			dlgname_ide[0] = '\0';
			break;
		 case DISKDLG_IDEBROWSE:
			if (SDLGui_FileConfSelect("IDE HD 0 image:", dlgname_ide,
			                          ConfigureParams.Ide[i_id].sDeviceFile,
			                          diskdlg[DISKDLG_IDENAME].w, false))
				ConfigureParams.Ide[i_id].bUseDevice = true;
			break;

		 case DISKDLG_GEMDOSEJECT:
			ConfigureParams.HardDisk.bUseHardDiskDirectories = false;
			dlgname_gdos[0] = '\0';
			break;
		 case DISKDLG_GEMDOSBROWSE:
			if (SDLGui_DirConfSelect("GEMDOS drive directory:", dlgname_gdos,
						 ConfigureParams.HardDisk.szHardDiskDirectories[0],
						 diskdlg[DISKDLG_GEMDOSNAME].w))
				ConfigureParams.HardDisk.bUseHardDiskDirectories = true;
			break;
		}
	}
	while (but != DISKDLG_EXIT && but != SDLGUI_QUIT
	        && but != SDLGUI_ERROR && !bQuitProgram);

	/* Read values from dialog: */
	DlgHardDisk_ReadBackIdeByteSwapSetting(i_id);
	for (i = DISKDLG_PROTOFF; i <= DISKDLG_PROTAUTO; i++)
	{
		if (diskdlg[i].state & SG_SELECTED)
		{
			ConfigureParams.HardDisk.nWriteProtection = i-DISKDLG_PROTOFF;
			break;
		}
	}
	ConfigureParams.HardDisk.bBootFromHardDisk = (diskdlg[DISKDLG_BOOTHD].state & SG_SELECTED);

	if (diskdlg[DISKDLG_DRIVESKIP].state & SG_SELECTED)
		ConfigureParams.HardDisk.nGemdosDrive = DRIVE_SKIP;
	else if (ConfigureParams.HardDisk.nGemdosDrive == DRIVE_SKIP)
		ConfigureParams.HardDisk.nGemdosDrive = DRIVE_C;

	if (diskdlg[DISKDLG_GEMDOSCONV].state & SG_SELECTED)
		ConfigureParams.HardDisk.bFilenameConversion = true;
	else
		ConfigureParams.HardDisk.bFilenameConversion = false;
}
