#ifndef __CL_NUKLEAR_H__
#define __CL_NUKLEAR_H__

#include "../qcommon/q_shared.h"

void CL_Nuklear_Register( void );
void CL_Nuklear_Init( void );
void CL_Nuklear_Shutdown( void );
void CL_Nuklear_Draw( void );

qboolean CL_Nuklear_DownloadUIAvailable( void );
void CL_Nuklear_UpdateDownloadUI( void );
void CL_Nuklear_ResetDownloadUI( void );

qboolean CL_Nuklear_HandleKey( int key, qboolean down );
qboolean CL_Nuklear_HandleChar( int ch );
qboolean CL_Nuklear_HandleMouse( int dx, int dy );

#endif
