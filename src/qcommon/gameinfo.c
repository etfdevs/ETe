/*
===========================================================================

Wolfenstein: Enemy Territory GPL Source Code
Copyright (C) 1999-2010 id Software LLC, a ZeniMax Media company. 

This file is part of the Wolfenstein: Enemy Territory GPL Source Code (Wolf ET Source Code).  

Wolf ET Source Code is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

Wolf ET Source Code is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Wolf ET Source Code.  If not, see <http://www.gnu.org/licenses/>.

In addition, the Wolf: ET Source Code is also subject to certain additional terms. You should have received a copy of these additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the Wolf ET Source Code.  If not, please request a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/

#include "q_shared.h"
#include "qcommon.h"
#include "../server/server.h"

// Arnout: gameinfo, to let the engine know which gametypes are SP and if we should use profiles.
// This can't be dependant on gamecode as we sometimes need to know about it when no game-modules
// are loaded
gameInfo_t com_gameInfo;
static qboolean firstLaunch = qtrue;

#define COM_GAMEINFO_MAX_GAMETYPE 30

static qboolean Com_GameInfoParseInt( const char *token, int *value ) {
	char *end;
	long parsed;

	if ( !token || !token[0] ) {
		return qfalse;
	}

	parsed = strtol( token, &end, 10 );
	if ( end == token || *end != '\0' ) {
		return qfalse;
	}
	if ( parsed < -1 || parsed > COM_GAMEINFO_MAX_GAMETYPE ) {
		return qfalse;
	}

	*value = (int)parsed;
	return qtrue;
}

static void Com_GameInfoParseList( const char *key, const char **buf, int *mask ) {
	const char *token;

	while ( ( token = COM_ParseExt( buf, qfalse ) ) != NULL && token[0] ) {
		int value;

		if ( !Com_GameInfoParseInt( token, &value ) ) {
			Com_Printf( S_COLOR_YELLOW "Com_GetGameInfo: invalid value '%s' for '%s', ignoring\n", token, key );
			continue;
		}

		if ( value < 0 ) {
			*mask = 0;
		} else {
			*mask |= ( 1 << value );
		}
	}
}

static qboolean Com_GameInfoParseScalar( const char *key, const char **buf, int *value ) {
	const char *token;

	token = COM_ParseExt( buf, qfalse );
	if ( !token || !token[0] ) {
		Com_Printf( S_COLOR_YELLOW "Com_GetGameInfo: missing value for '%s', ignoring\n", key );
		return qfalse;
	}

	if ( !Com_GameInfoParseInt( token, value ) ) {
		Com_Printf( S_COLOR_YELLOW "Com_GetGameInfo: invalid value '%s' for '%s', ignoring\n", token, key );
		return qfalse;
	}

	return qtrue;
}

qboolean Com_GetGameInfo( void ) {
	union {
		char* c;
		void* v;
	} text;
	const char *buf, *token;
	qboolean loaded = qfalse;

	memset( &com_gameInfo, 0, sizeof( com_gameInfo ) );
	text.v = NULL;

	if ( FS_ReadFile( "gameinfo.dat", &text.v ) >= 0 && text.v ) {
		loaded = qtrue;
		buf = text.c;

		while ( ( token = COM_Parse( &buf ) ) != NULL && token[0] ) {
			if ( !Q_stricmp( token, "spEnabled" ) ) {
				com_gameInfo.spEnabled = qtrue;
			} else if ( !Q_stricmp( token, "spGameTypes" ) ) {
				Com_GameInfoParseList( "spGameTypes", &buf, &com_gameInfo.spGameTypes );
			} else if ( !Q_stricmp( token, "defaultSPGameType" ) ) {
				Com_GameInfoParseScalar( "defaultSPGameType", &buf, &com_gameInfo.defaultSPGameType );
			} else if ( !Q_stricmp( token, "coopGameTypes" ) ) {
				Com_GameInfoParseList( "coopGameTypes", &buf, &com_gameInfo.coopGameTypes );
			} else if ( !Q_stricmp( token, "defaultCoopGameType" ) ) {
				Com_GameInfoParseScalar( "defaultCoopGameType", &buf, &com_gameInfo.defaultCoopGameType );
			} else if ( !Q_stricmp( token, "defaultGameType" ) ) {
				Com_GameInfoParseScalar( "defaultGameType", &buf, &com_gameInfo.defaultGameType );
			} else if ( !Q_stricmp( token, "usesProfiles" ) ) {
				int value;
				if ( Com_GameInfoParseScalar( "usesProfiles", &buf, &value ) ) {
					com_gameInfo.usesProfiles = ( value != 0 ) ? qtrue : qfalse;
				}
			} else {
				Com_Printf( S_COLOR_YELLOW "Com_GetGameInfo: ignoring unknown token '%s'\n", token );
				while ( ( token = COM_ParseExt( &buf, qfalse ) ) != NULL && token[0] ) {
					// skip the rest of the unknown line
				}
			}
		}

		// all is good
		FS_FreeFile( text.v );
	}

	if ( !firstLaunch )
		Com_UpdateDefaultGametype();

	if ( firstLaunch == qtrue )
		firstLaunch = qfalse;

	return loaded;
}

cvar_t *Cvar_Unset( cvar_t *cv );

void Com_UpdateDefaultGametype( void ) {
	int defaultGameType = com_gameInfo.defaultGameType;

	if ( defaultGameType < 0 || defaultGameType > COM_GAMEINFO_MAX_GAMETYPE ) {
		// -1 is a valid "no gametype" sentinel in some mods (not a valid shift).
		if ( defaultGameType != -1 ) {
			Com_Printf( S_COLOR_YELLOW "Com_UpdateDefaultGametype: invalid defaultGameType %i, using 0\n", defaultGameType );
			defaultGameType = 0;
		}
	}

	if ( sv_gameType ) {
		Cvar_Unset( sv_gameType );
		sv_gameType = NULL;
	}
	sv_gameType = Cvar_Get( "g_gametype", va( "%i", defaultGameType ), CVAR_SERVERINFO | CVAR_LATCH );
}

static qboolean Com_GameTypeInRange( int gameType ) {
	return ( gameType >= 0 && gameType <= COM_GAMEINFO_MAX_GAMETYPE ) ? qtrue : qfalse;
}

/*
====================
Com_GameIsSinglePlayer
====================
*/
qboolean Com_GameIsSinglePlayer( void ) {
	if ( !sv_gameType || !Com_GameTypeInRange( sv_gameType->integer ) ) {
		return qfalse;
	}
	return ( com_gameInfo.spGameTypes & ( 1 << sv_gameType->integer ) ) ? qtrue : qfalse;
}

/*
====================
Com_GameIsCoop

This is a modified SinglePlayer, no savegame capability for example
====================
*/
qboolean Com_GameIsCoop( void ) {
	if ( !sv_gameType || !Com_GameTypeInRange( sv_gameType->integer ) ) {
		return qfalse;
	}
	return ( com_gameInfo.coopGameTypes & ( 1 << sv_gameType->integer ) ) ? qtrue : qfalse;
}
