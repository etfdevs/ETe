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

==========================================================================
*/
// cl_discord.c

#ifdef USE_DISCORD

#include "client.h"
#include "cl_discord.h"

// The engine-side part of bg_public.h defines pmtype_t but not the pmove
// flags, which normally only the game modules need. Keep the protocol values
// local so the client can detect follow-mode and ETF spectators.
#ifndef PMF_FOLLOW
#define PMF_FOLLOW 4096
#endif
#define ETF_PMF_CHASE 0x8000
#define ETF_PM_LIMITEDSPECTATOR 3
#define ETF_PM_ADMINSPECTATOR 4

// Discord RPC string field limits (including the terminating null byte)
#define DISCORD_FIELD_MAX	128
#define DISCORD_KEY_MAX		32

// ETF uses a different player configstring range than regular ET
#define DISCORD_ETF_CS_PLAYERS	800

static void *discordlib = NULL;

static void (*discordRegister)(const char* applicationId, const char* command);
static void (*discordInitialize)(const char* applicationId,
                                       DiscordEventHandlers* handlers,
                                       int autoRegister,
                                       const char* optionalSteamId);
static void (*discordShutdown)(void);
static void (*discordRunCallbacks)(void);
static void (*discordUpdatePresence)(const DiscordRichPresence* presence);
static void (*discordClearPresence)(void);
static void (*discordRespond)(const char* userid, /* DISCORD_REPLY_ */ int reply);

// This is the discord appid for Enemy Territory (ETe)
static const char* discord_appid = "556373888875888640";

cvar_t* cl_discordRichPresenceSharePassword;

typedef struct discordState_s {
	char hostName[MAX_CVAR_VALUE_STRING];
	char mapName[MAX_QPATH];
	char gameDir[MAX_QPATH];
	qboolean isETF;
	qboolean needPassword;
	int gametype;
	int maxPlayers;
} discordState_t;

static discordState_t s_state;

typedef struct discordCounts_s {
	int playerCount;
	int redTeam, blueTeam, yellowTeam, greenTeam;
} discordCounts_t;

typedef struct discordPresence_s {
	DiscordRichPresence presence;
	char state[DISCORD_FIELD_MAX];
	char details[DISCORD_FIELD_MAX];
	char largeImageKey[DISCORD_KEY_MAX];
	char largeImageText[DISCORD_FIELD_MAX];
	char smallImageKey[DISCORD_KEY_MAX];
	char smallImageText[DISCORD_FIELD_MAX];
	char partyId[DISCORD_FIELD_MAX];
	char joinSecret[DISCORD_FIELD_MAX];
} discordPresence_t;

static discordPresence_t s_presence;
static qboolean s_havePresence = qfalse;
static DiscordEventHandlers s_handlers;

typedef struct statusIcon_s {
	const char *string;
	const char *icon;
} statusIcon_t;

static const char* unknownMapIcon = "unknownmap";
static const char* unknownMapIcon_etf = "unknownmap_etf";

static const statusIcon_t mapIcons[] = {
	{"battery", "battery"},
	{"fueldump", "fueldump"},
	{"goldrush", "goldrush"},
	{"oasis", "oasis"},
	{"radar", "radar"},
	{"railgun", "railgun"},
	{"etf_allduel", "etf_allduel"},
	{"etf_bases", "etf_bases"},
	{"etf_canalzone", "etf_canalzone"},
	{"etf_chaos", "etf_chaos"},
	{"etf_forts", "etf_forts"},
	{"etf_gotduck", "etf_gotduck"},
	{"etf_hardcore", "etf_hardcore"},
	{"etf_japanc", "etf_japanc"},
	{"etf_lastresort", "etf_lastresort"},
	{"etf_mach", "etf_mach"},
	{"etf_muon", "etf_muon"},
	{"etf_nocturne", "etf_nocturne"},
	{"etf_openfire", "etf_openfire"},
	{"etf_rock", "etf_rock"},
	{"etf_silverfort", "etf_silverfort"},
	{"etf_smooth", "etf_smooth"},
	{"etf_stag", "etf_stag"},
	{"etf_well", "etf_well"},
	{"etf_entropy", "etf_entropy"},
	{"etf_spring", "etf_spring"},
	{"etf_xpress", "etf_xpress"}
};
static const size_t numMapIcons = ARRAY_LEN(mapIcons);

static const statusIcon_t gameType_etf = { "CTF", "etfctf" };

static const statusIcon_t gameTypes[] = {
	{"Solo", "solo"},
	{"Cooperative", "coop"},
	{"Objective", "objective"},
	{"Stopwatch", "stopwatch"},
	{"Campaign", "campaign"},
	{"Last Man Standing", "lms"}
};
static const size_t numGameTypes = ARRAY_LEN(gameTypes);

/*
==================
Discord_Utf8CharSize

Returns the length of the UTF-8 character at s, or 0 if it is invalid.
==================
*/
static size_t Discord_Utf8CharSize( const unsigned char *s )
{
	unsigned char c = s[0];

	if ( c < 0x80 ) {
		return 1;
	}
	if ( ( c & 0xE0 ) == 0xC0 ) {
		return ( s[1] && ( s[1] & 0xC0 ) == 0x80 ) ? 2 : 0;
	}
	if ( ( c & 0xF0 ) == 0xE0 ) {
		return ( s[1] && s[2] && ( s[1] & 0xC0 ) == 0x80 && ( s[2] & 0xC0 ) == 0x80 ) ? 3 : 0;
	}
	if ( ( c & 0xF8 ) == 0xF0 ) {
		return ( s[1] && s[2] && s[3] && ( s[1] & 0xC0 ) == 0x80 &&
			( s[2] & 0xC0 ) == 0x80 && ( s[3] & 0xC0 ) == 0x80 ) ? 4 : 0;
	}
	return 0;
}

/*
==================
Discord_CleanString

Copies a string for use in Discord presence fields: strips ET color codes and
control characters, preserves UTF-8, and truncates on a character boundary.
==================
*/
static void Discord_CleanString( const char *src, char *dst, size_t dstSize )
{
	const unsigned char *s = (const unsigned char *)src;
	size_t out = 0;

	if ( !dst || dstSize == 0 ) {
		return;
	}
	if ( !s ) {
		dst[0] = '\0';
		return;
	}

	while ( *s ) {
		size_t charLen;

		if ( Q_IsColorString( (const char *)s ) ) {
			s += 2;
			continue;
		}
		if ( *s < 0x20 || *s == 0x7F ) {
			s++;
			continue;
		}

		charLen = Discord_Utf8CharSize( s );
		if ( charLen == 0 ) {
			s++;
			continue;
		}
		if ( out + charLen >= dstSize ) {
			break;
		}

		memcpy( dst + out, s, charLen );
		out += charLen;
		s += charLen;
	}
	dst[out] = '\0';
}

static void Discord_CopyField( char *dst, size_t dstSize, const char *src )
{
	Discord_CleanString( src, dst, dstSize );
}

static void Discord_FormatLine( char *dst, size_t dstSize, const char *prefix, const char *value )
{
	size_t len = 0;

	if ( !dst || dstSize == 0 ) {
		return;
	}
	dst[0] = '\0';

	if ( prefix ) {
		len = strlen( prefix );
		if ( len >= dstSize ) {
			len = dstSize - 1;
		}
		memcpy( dst, prefix, len );
		dst[len] = '\0';
	}

	if ( value && value[0] && len + 1 < dstSize ) {
		Discord_CleanString( value, dst + len, dstSize - len );
	}
}

static const char* GetMapName(void) {
	if (cls.state <= CA_DISCONNECTED || cls.state == CA_CONNECTING)
	{
		return "menu";
	}
	return s_state.mapName;
}

static const char* GetServerName(void) {
	return s_state.hostName;
}

static const char* GetMapIcon(void) {
	const char* mapname = GetMapName();
	size_t i;

	for (i = 0; i < numMapIcons; i++)
	{
		if (!Q_stricmp(mapname, mapIcons[i].string))
		{
			return mapIcons[i].icon;
		}
	}

	return s_state.isETF ? unknownMapIcon_etf : unknownMapIcon;
}

static qboolean IsSpectating(void) {
	if (!cl.snap.valid)
		return qfalse;
	if ((cl.snap.ps.pm_flags & PMF_FOLLOW))
		return qtrue;
	if (s_state.isETF && (cl.snap.ps.pm_flags & ETF_PMF_CHASE))
		return qtrue;
	if (cl.snap.ps.pm_type == PM_SPECTATOR)
		return qtrue;
	if (s_state.isETF && (cl.snap.ps.pm_type == ETF_PM_LIMITEDSPECTATOR ||
		cl.snap.ps.pm_type == ETF_PM_ADMINSPECTATOR))
		return qtrue;
	return qfalse;
}

static const char* GetState(void) {
	if (cls.state == CA_ACTIVE && cl.snap.valid) {
		if (IsSpectating())
			return "spectating";
		else
			return "playing";
	}
	else if (cls.state > CA_DISCONNECTED && cls.state < CA_PRIMED) {
		return "connecting";
	}
	else if (cls.state <= CA_DISCONNECTED) {
		return "menu";
	}

	return "";
}

static const char* GetGameType(qboolean imageKey)
{
	if (s_state.isETF) {
		return imageKey ? gameType_etf.icon : gameType_etf.string;
	}
	else {
		int index = s_state.gametype;

		if (index < 0 || index >= (int)numGameTypes)
			index = 0;

		return imageKey ? gameTypes[index].icon : gameTypes[index].string;
	}
}

/*
==================
Discord_CountPlayers

Reads player configstrings on demand instead of reparsing them on every
configstring update.
==================
*/
static void Discord_CountPlayers( discordCounts_t *counts )
{
	int start, end, i;

	Com_Memset( counts, 0, sizeof( *counts ) );

	start = s_state.isETF ? DISCORD_ETF_CS_PLAYERS : CS_PLAYERS;
	end = start + MAX_CLIENTS;
	if ( start < 0 || end > MAX_CONFIGSTRINGS ) {
		return;
	}

	for ( i = start; i < end; i++ ) {
		const char *s;
		int offset = cl.gameState.stringOffsets[i];
		int team;

		if ( offset <= 0 || offset >= cl.gameState.dataCount ) {
			continue;
		}

		s = cl.gameState.stringData + offset;
		if ( !s[0] ) {
			continue;
		}

		counts->playerCount++;

		team = atoi( Info_ValueForKey( s, "t" ) );
		switch ( team ) {
		case 1:
			counts->redTeam++;
			break;
		case 2:
			counts->blueTeam++;
			break;
		case 3:
			if ( s_state.isETF ) {
				counts->yellowTeam++;
			}
			break;
		case 4:
			if ( s_state.isETF ) {
				counts->greenTeam++;
			}
			break;
		default:
			break;
		}
	}
}

static void Discord_FormatServerState( char *out, size_t outSize, const discordCounts_t *counts )
{
	if ( !out || outSize == 0 ) {
		return;
	}

	if ( cls.state == CA_ACTIVE ) {
		if ( clc.demoplaying ) {
			Discord_CopyField( out, outSize, GetGameType( qfalse ) );
			return;
		}

		if ( s_state.isETF && ( counts->yellowTeam || counts->greenTeam ) ) {
			Com_sprintf( out, (int)outSize, "%s | %dv%d %dv%d", GetGameType( qfalse ),
				counts->redTeam, counts->blueTeam, counts->yellowTeam, counts->greenTeam );
		} else {
			Com_sprintf( out, (int)outSize, "%s | %dv%d", GetGameType( qfalse ),
				counts->redTeam, counts->blueTeam );
		}
		return;
	}

	if ( cls.state <= CA_DISCONNECTED || cls.state == CA_CINEMATIC ) {
		out[0] = '\0';
		return;
	}

	Discord_CopyField( out, outSize, GetState() );
}

static void Discord_FormatServerDetails( char *out, size_t outSize )
{
	if ( !out || outSize == 0 ) {
		return;
	}
	out[0] = '\0';

	if ( cls.state == CA_ACTIVE ) {
		if ( clc.demoplaying ) {
			Discord_FormatLine( out, outSize, "Playing demo - ", GetServerName() );
			return;
		}

		if ( com_sv_running->integer ) {
			if ( Q_stricmp( Cvar_VariableString( "sv_hostname" ), "ETHost" ) ) {
				Discord_FormatLine( out, outSize, "Playing offline - ", GetServerName() );
			} else {
				Q_strncpyz( out, "Playing offline", (int)outSize );
			}
			return;
		}

		if ( IsSpectating() ) {
			Discord_FormatLine( out, outSize, "Spectating on ", GetServerName() );
			return;
		}

		Discord_FormatLine( out, outSize, "Playing on ", GetServerName() );
		return;
	}

	if ( cls.state > CA_DISCONNECTED && cls.state < CA_ACTIVE ) {
		out[0] = '\0';
		return;
	}

	if ( cls.state <= CA_DISCONNECTED || cls.state == CA_CINEMATIC ) {
		Q_strncpyz( out, "In Menu", (int)outSize );
	}
}

static int Discord_HexVal( char c )
{
	if ( c >= '0' && c <= '9' ) {
		return c - '0';
	}
	if ( c >= 'a' && c <= 'f' ) {
		return c - 'a' + 10;
	}
	if ( c >= 'A' && c <= 'F' ) {
		return c - 'A' + 10;
	}
	return -1;
}

typedef struct discordBuilder_s {
	char *buf;
	size_t size;
	size_t len;
	qboolean overflow;
} discordBuilder_t;

static void Discord_BuilderInit( discordBuilder_t *b, char *buf, size_t size )
{
	b->buf = buf;
	b->size = size;
	b->len = 0;
	b->overflow = qfalse;
	if ( buf && size ) {
		buf[0] = '\0';
	}
}

static void Discord_BuilderAppendRaw( discordBuilder_t *b, const char *s )
{
	size_t len = strlen( s );

	if ( b->overflow || b->len + len + 1 > b->size ) {
		b->overflow = qtrue;
		return;
	}
	memcpy( b->buf + b->len, s, len );
	b->len += len;
	b->buf[b->len] = '\0';
}

static void Discord_BuilderAppendEncoded( discordBuilder_t *b, const char *s )
{
	static const char hex[] = "0123456789ABCDEF";
	const unsigned char *p = (const unsigned char *)s;

	if ( b->overflow ) {
		return;
	}

	while ( p && *p ) {
		unsigned char c = *p++;
		qboolean safe = ( c >= 'a' && c <= 'z' ) || ( c >= 'A' && c <= 'Z' ) ||
			( c >= '0' && c <= '9' ) || c == '-' || c == '_' || c == '.';

		if ( safe ) {
			if ( b->len + 1 + 1 > b->size ) {
				b->overflow = qtrue;
				return;
			}
			b->buf[b->len++] = (char)c;
		} else {
			if ( b->len + 3 + 1 > b->size ) {
				b->overflow = qtrue;
				return;
			}
			b->buf[b->len++] = '%';
			b->buf[b->len++] = hex[c >> 4];
			b->buf[b->len++] = hex[c & 0xF];
		}
	}
	b->buf[b->len] = '\0';
}

static void Discord_BuildPartyId( char *out, size_t outSize )
{
	size_t len;

	if ( !out || outSize == 0 ) {
		return;
	}
	out[0] = '\0';

	if ( clc.demoplaying || cls.state < CA_LOADING || cls.state > CA_ACTIVE || !cls.servername[0] ) {
		return;
	}

	Discord_CleanString( cls.servername, out, outSize );
	len = strlen( out );
	if ( len + 1 < outSize ) {
		out[len++] = 'x';
		out[len] = '\0';
	}
}

static qboolean Discord_BuildJoinSecret( char *out, size_t outSize )
{
	const char *password = "";
	discordBuilder_t builder;
	int attempt;

	if ( !out || outSize == 0 ) {
		return qfalse;
	}
	out[0] = '\0';

	if ( clc.demoplaying || cls.state < CA_LOADING || cls.state > CA_ACTIVE || !cls.servername[0] ) {
		return qfalse;
	}

	if ( cl_discordRichPresenceSharePassword && cl_discordRichPresenceSharePassword->integer && s_state.needPassword ) {
		password = Cvar_VariableString( "password" );
		if ( !password ) {
			password = "";
		}
	}

	for ( attempt = 0; attempt < 2; attempt++ ) {
		Discord_BuilderInit( &builder, out, outSize );
		Discord_BuilderAppendRaw( &builder, "\\ip\\" );
		Discord_BuilderAppendEncoded( &builder, cls.servername );
		Discord_BuilderAppendRaw( &builder, "\\game\\" );
		Discord_BuilderAppendEncoded( &builder, s_state.gameDir );
		if ( password[0] ) {
			Discord_BuilderAppendRaw( &builder, "\\pass\\" );
			Discord_BuilderAppendEncoded( &builder, password );
		}

		if ( !builder.overflow ) {
			return qtrue;
		}
		// Retry without the password if it does not fit in the secret field
		password = "";
	}

	out[0] = '\0';
	return qfalse;
}

static qboolean Discord_IsSafeAddress( const char *addr )
{
	const unsigned char *s = (const unsigned char *)addr;

	if ( !addr || !addr[0] || addr[0] == '-' ) {
		return qfalse;
	}

	for ( ; *s; s++ ) {
		if ( *s <= 0x20 || *s == 0x7F || *s == '"' || *s == '\'' || *s == ';' || *s == '\\' ) {
			return qfalse;
		}
	}
	return qtrue;
}

static qboolean Discord_SecretValue( const char *info, const char *key, char *out, size_t outSize )
{
	const char *s = info;
	size_t keyLen;

	if ( !out || outSize == 0 ) {
		return qfalse;
	}
	out[0] = '\0';
	if ( !info || !key || !key[0] ) {
		return qfalse;
	}

	keyLen = strlen( key );
	if ( *s == '\\' ) {
		s++;
	}

	while ( *s ) {
		const char *k = s;
		const char *v;
		size_t klen, vlen;

		while ( *s && *s != '\\' ) {
			s++;
		}
		klen = (size_t)( s - k );
		if ( *s == '\\' ) {
			s++;
		}

		v = s;
		while ( *s && *s != '\\' ) {
			s++;
		}
		vlen = (size_t)( s - v );

		if ( klen == keyLen && !Q_stricmpn( k, key, (int)keyLen ) ) {
			size_t i = 0, o = 0;

			while ( i < vlen && o + 1 < outSize ) {
				if ( v[i] == '%' && i + 2 < vlen ) {
					int hi = Discord_HexVal( v[i + 1] );
					int lo = Discord_HexVal( v[i + 2] );

					if ( hi >= 0 && lo >= 0 ) {
						out[o++] = (char)( ( hi << 4 ) | lo );
						i += 3;
						continue;
					}
				}
				out[o++] = v[i++];
			}
			out[o] = '\0';
			return qtrue;
		}

		if ( *s == '\\' ) {
			s++;
		}
	}
	return qfalse;
}

static const char *Discord_NextToken( const char *s, char *out, size_t outSize )
{
	size_t len = 0;

	if ( out && outSize ) {
		out[0] = '\0';
	}

	while ( *s == ' ' || *s == '\t' ) {
		s++;
	}
	while ( *s && *s != ' ' && *s != '\t' ) {
		if ( out && len + 1 < outSize ) {
			out[len++] = *s;
		}
		s++;
	}
	if ( out && outSize ) {
		out[len] = '\0';
	}
	while ( *s == ' ' || *s == '\t' ) {
		s++;
	}
	return s;
}

static void Discord_ParseLegacyPassword( const char *s, char *out, size_t outSize )
{
	const char *end;
	size_t len;

	if ( !out || outSize == 0 ) {
		return;
	}
	out[0] = '\0';

	while ( *s == ' ' || *s == '\t' ) {
		s++;
	}
	end = s + strlen( s );
	while ( end > s && ( end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r' || end[-1] == '\n' ) ) {
		end--;
	}

	len = (size_t)( end - s );
	if ( len >= 2 && s[0] == '"' && s[len - 1] == '"' ) {
		s++;
		len -= 2;
	}
	if ( len >= outSize ) {
		len = outSize - 1;
	}
	memcpy( out, s, len );
	out[len] = '\0';
}

static qboolean Discord_ParseJoinSecret( const char *secret, char *ip, size_t ipSize,
	char *game, size_t gameSize, char *password, size_t passwordSize )
{
	if ( !ip || !ipSize || !game || !gameSize || !password || !passwordSize ) {
		return qfalse;
	}
	ip[0] = game[0] = password[0] = '\0';

	if ( !secret || !secret[0] ) {
		return qfalse;
	}

	if ( secret[0] == '\\' ) {
		if ( !Discord_SecretValue( secret, "ip", ip, ipSize ) ) {
			return qfalse;
		}
		Discord_SecretValue( secret, "game", game, gameSize );
		Discord_SecretValue( secret, "pass", password, passwordSize );
		return ip[0] != '\0';
	}

	{
		const char *rest = Discord_NextToken( secret, ip, ipSize );
		rest = Discord_NextToken( rest, game, gameSize );
		Discord_ParseLegacyPassword( rest, password, passwordSize );
	}
	return ip[0] != '\0';
}

static void Discord_OnReady(const DiscordUser* request) {
	Com_DPrintf(S_COLOR_CYAN "Discord::OnReady(%s,%s#%s)\n", request->userId, request->username, request->discriminator);
}

static void Discord_OnDisconnected(int errorCode, const char* message) {
	Com_DPrintf(S_COLOR_CYAN "Discord::OnDisconnected(%d,%s)\n", errorCode, message);
}

static void Discord_OnErrored(int errorCode, const char* message) {
	Com_Printf(S_COLOR_RED "Discord::OnErrored(%d,%s)\n", errorCode, message);
}

static void Discord_JoinGame(const char* secret)
{
	char ip[256];
	char fsgame[MAX_QPATH];
	char password[MAX_CVAR_VALUE_STRING];

	if ( !Discord_ParseJoinSecret( secret, ip, sizeof( ip ), fsgame, sizeof( fsgame ), password, sizeof( password ) ) ) {
		Com_Printf( S_COLOR_CYAN "Discord: Failed to parse server information from join secret\n" );
		return;
	}

	if ( !Discord_IsSafeAddress( ip ) ) {
		Com_Printf( S_COLOR_CYAN "Discord: Refusing invalid server address from join secret\n" );
		return;
	}

	if ( fsgame[0] && FS_InvalidGameDir( fsgame ) ) {
		Com_Printf( S_COLOR_CYAN "Discord: Refusing invalid game directory from join secret\n" );
		return;
	}

	Com_Printf( S_COLOR_CYAN "Discord::JoinGame(%s)\n", ip );

	if ( password[0] ) {
		Cvar_Set( "password", password );
	}
	Cbuf_AddText( va( "connect %s\n", ip ) );
}

static void Discord_JoinRequest(const DiscordUser* request)
{
	int response = DISCORD_REPLY_YES;

	if ( !cls.discordInit || !discordRespond ) {
		return;
	}

	if ( cls.state < CA_LOADING || cls.state > CA_ACTIVE || clc.demoplaying || com_sv_running->integer ) {
		response = DISCORD_REPLY_NO;
	}

	Com_DPrintf( S_COLOR_CYAN "Discord::JoinRequest(%s,%s#%s)\n",
		request->userId,
		request->username,
		request->discriminator
	);

	discordRespond( request->userId, response );
}

#ifdef USE_DISCORD_DLOPEN
static void *GPA(const char *str)
{
	void *rv;

	rv = Sys_LoadFunction(discordlib, str);
	if(!rv)
	{
		Com_Printf("Can't load symbol %s\n", str);
		cls.discordEnabled = qfalse;
		return NULL;
	}
	else
	{
		Com_DPrintf("Loaded symbol %s (0x%p)\n", str, rv);
		return rv;
	}
}
#endif

static void Discord_Unload(void)
{
	if ( discordlib ) {
		Sys_UnloadLibrary( discordlib );
		discordlib = NULL;
	}
	discordRegister = NULL;
	discordInitialize = NULL;
	discordShutdown = NULL;
	discordRunCallbacks = NULL;
	discordUpdatePresence = NULL;
	discordClearPresence = NULL;
	discordRespond = NULL;
	cls.discordEnabled = qfalse;
}

static qboolean Discord_Load(void) {
	if (cls.discordEnabled) {
		return qtrue;
	}

#ifdef USE_DISCORD_DLOPEN
	Com_Printf("Loading \"%s\"...", DEFAULT_DISCORD_LIB);
	if ( ( discordlib = Sys_LoadLibrary( DEFAULT_DISCORD_LIB ) ) == 0 ) {
		char fn[1024];

		Q_strncpyz( fn, Sys_Pwd(), sizeof( fn ) );
		Q_strcat( fn, sizeof( fn ), "/" );
		Q_strcat( fn, sizeof( fn ), DEFAULT_DISCORD_LIB );
		discordlib = Sys_LoadLibrary( fn );
		if ( !discordlib ) {
			return qfalse;
		}
	}
	cls.discordEnabled = qtrue;

	discordRegister = GPA("Discord_Register");
	discordInitialize = GPA("Discord_Initialize");
	discordShutdown = GPA("Discord_Shutdown");
	discordRunCallbacks = GPA("Discord_RunCallbacks");
	discordUpdatePresence = GPA("Discord_UpdatePresence");
	discordClearPresence = GPA("Discord_ClearPresence");
	discordRespond = GPA("Discord_Respond");

	if (!cls.discordEnabled)
	{
		Discord_Unload();
		Com_Printf("FAIL One or more symbols not found\n");
		return qfalse;
	}
	Com_Printf("OK\n");
#else
	discordRegister = Discord_Register;
	discordInitialize = Discord_Initialize;
	discordShutdown = Discord_Shutdown;
	discordRunCallbacks = Discord_RunCallbacks;
	discordUpdatePresence = Discord_UpdatePresence;
	discordClearPresence = Discord_ClearPresence;
	discordRespond = Discord_Respond;

	cls.discordEnabled = qtrue;
#endif

	return qtrue;
}

static void Discord_PresenceBind( discordPresence_t *p )
{
	p->presence.state = p->state;
	p->presence.details = p->details;
	p->presence.largeImageKey = p->largeImageKey[0] ? p->largeImageKey : NULL;
	p->presence.largeImageText = p->largeImageText[0] ? p->largeImageText : NULL;
	p->presence.smallImageKey = p->smallImageKey[0] ? p->smallImageKey : NULL;
	p->presence.smallImageText = p->smallImageText[0] ? p->smallImageText : NULL;
	p->presence.partyId = p->partyId[0] ? p->partyId : NULL;
	p->presence.joinSecret = p->joinSecret[0] ? p->joinSecret : NULL;
	p->presence.matchSecret = NULL;
	p->presence.spectateSecret = NULL;
}

static qboolean Discord_PresenceEquals( const discordPresence_t *a, const discordPresence_t *b )
{
	return !strcmp( a->state, b->state ) &&
		!strcmp( a->details, b->details ) &&
		!strcmp( a->largeImageKey, b->largeImageKey ) &&
		!strcmp( a->largeImageText, b->largeImageText ) &&
		!strcmp( a->smallImageKey, b->smallImageKey ) &&
		!strcmp( a->smallImageText, b->smallImageText ) &&
		!strcmp( a->partyId, b->partyId ) &&
		!strcmp( a->joinSecret, b->joinSecret ) &&
		a->presence.startTimestamp == b->presence.startTimestamp &&
		a->presence.endTimestamp == b->presence.endTimestamp &&
		a->presence.partySize == b->presence.partySize &&
		a->presence.partyMax == b->presence.partyMax &&
		a->presence.instance == b->presence.instance;
}

static void Discord_BuildPresence( discordPresence_t *p )
{
	discordCounts_t counts;

	Com_Memset( p, 0, sizeof( *p ) );

	Discord_CountPlayers( &counts );

	Discord_CopyField( p->largeImageKey, sizeof( p->largeImageKey ), GetMapIcon() );
	Discord_CopyField( p->largeImageText, sizeof( p->largeImageText ), GetMapName() );

	if ( cls.state == CA_ACTIVE ) {
		Discord_CopyField( p->smallImageKey, sizeof( p->smallImageKey ), GetGameType( qtrue ) );
		Discord_CopyField( p->smallImageText, sizeof( p->smallImageText ), GetGameType( qfalse ) );
	} else {
		const char *state = GetState();

		if ( state[0] ) {
			Discord_CopyField( p->smallImageKey, sizeof( p->smallImageKey ), state );
			Discord_CopyField( p->smallImageText, sizeof( p->smallImageText ), state );
		} else {
			Discord_CopyField( p->smallImageKey, sizeof( p->smallImageKey ), GetGameType( qtrue ) );
			Discord_CopyField( p->smallImageText, sizeof( p->smallImageText ), GetGameType( qfalse ) );
		}
	}

	Discord_FormatServerState( p->state, sizeof( p->state ), &counts );
	Discord_FormatServerDetails( p->details, sizeof( p->details ) );

	if ( !clc.demoplaying && !com_sv_running->integer &&
		cls.state >= CA_LOADING && cls.state <= CA_ACTIVE && s_state.maxPlayers > 0 ) {
		Discord_BuildPartyId( p->partyId, sizeof( p->partyId ) );
		p->presence.partySize = counts.playerCount;
		p->presence.partyMax = s_state.maxPlayers;
		if ( p->presence.partySize > p->presence.partyMax ) {
			p->presence.partySize = p->presence.partyMax;
		}
		if ( !Discord_BuildJoinSecret( p->joinSecret, sizeof( p->joinSecret ) ) ) {
			p->joinSecret[0] = '\0';
		}
	}

	Discord_PresenceBind( p );
}

void CL_DiscordInitialize(void) {
	if (cls.discordInit) {
		return;
	}

	if ( !Discord_Load() ) {
		cls.discordFailed = qtrue;
		Com_Printf("WARNING: could not load Discord RPC library\n");
		return;
	}
	cls.discordFailed = qfalse;

	Com_Memset(&s_handlers, 0, sizeof(s_handlers));
	s_handlers.ready = Discord_OnReady;
	s_handlers.errored = Discord_OnErrored;
	s_handlers.disconnected = Discord_OnDisconnected;
	s_handlers.joinGame = Discord_JoinGame;
	s_handlers.joinRequest = Discord_JoinRequest;

	discordInitialize(discord_appid, &s_handlers, 1, "1873030");
	if (discordRegister) {
		discordRegister(discord_appid, NULL);
	}

	if (!s_state.hostName[0]) {
		Q_strncpyz(s_state.hostName, "ETHost", sizeof(s_state.hostName));
	}
	if (!s_state.mapName[0]) {
		Q_strncpyz(s_state.mapName, "nomap", sizeof(s_state.mapName));
	}
	CL_DiscordSystemInfoChanged();

	cls.discordInit = qtrue;
	cls.discordUpdateTime = 0;
	cls.discordCallbackTime = 0;
}

void CL_DiscordShutdown(void)
{
	if (cls.discordEnabled) {
		if (discordClearPresence) {
			discordClearPresence();
		}
		if (discordShutdown) {
			discordShutdown();
		}
	}

	Discord_Unload();
	Com_Memset(&s_state, 0, sizeof(s_state));
	Com_Memset(&s_handlers, 0, sizeof(s_handlers));
	Com_Memset(&s_presence, 0, sizeof(s_presence));
	s_havePresence = qfalse;
	cls.discordUpdateTime = 0;
	cls.discordCallbackTime = 0;
	cls.discordInit = qfalse;
	cls.discordEnabled = qfalse;
	cls.discordFailed = qfalse;
}

void CL_DiscordRunCallbacks(void)
{
	if (!cls.discordInit || !discordRunCallbacks) {
		return;
	}
	discordRunCallbacks();
}

void CL_DiscordUpdatePresence(void)
{
	discordPresence_t next;

	if (!cls.discordInit || !discordUpdatePresence) {
		return;
	}

	Discord_BuildPresence(&next);
	if (s_havePresence && Discord_PresenceEquals(&s_presence, &next)) {
		return;
	}

	s_presence = next;
	Discord_PresenceBind(&s_presence);
	discordUpdatePresence(&s_presence.presence);
	s_havePresence = qtrue;
}

void CL_DiscordParseServerInfo(void)
{
	const char *serverInfo;
	int gametype, maxPlayers;

	CL_DiscordSystemInfoChanged();

	serverInfo = cl.gameState.stringData + cl.gameState.stringOffsets[CS_SERVERINFO];

	Discord_CleanString(Info_ValueForKey(serverInfo, "sv_hostname"), s_state.hostName, sizeof(s_state.hostName));
	Discord_CleanString(Info_ValueForKey(serverInfo, "mapname"), s_state.mapName, sizeof(s_state.mapName));
	Q_strlwr(s_state.mapName);

	maxPlayers = atoi(Info_ValueForKey(serverInfo, "sv_maxclients"));
	if (maxPlayers < 0) {
		maxPlayers = 0;
	} else if (maxPlayers > MAX_CLIENTS) {
		maxPlayers = MAX_CLIENTS;
	}
	s_state.maxPlayers = maxPlayers;

	gametype = atoi(Info_ValueForKey(serverInfo, "g_gametype"));
	if (gametype < 0 || gametype >= (int)numGameTypes) {
		gametype = 0;
	}
	s_state.gametype = gametype;
	s_state.needPassword = atoi(Info_ValueForKey(serverInfo, "g_needpass")) != 0 ? qtrue : qfalse;
}

void CL_DiscordSystemInfoChanged(void)
{
	Q_strncpyz(s_state.gameDir, FS_GetCurrentGameDir(), sizeof(s_state.gameDir));
	s_state.isETF = (FS_GetGameMod() == GAMEMOD_ETF) ? qtrue : qfalse;
}

#endif
