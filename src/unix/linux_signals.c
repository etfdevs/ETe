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
#include <signal.h>
#include <unistd.h>

#ifdef _DEBUG
#include <execinfo.h>
#endif

#include "../qcommon/q_shared.h"
#include "../qcommon/qcommon.h"
#include "linux_local.h"

// Termination signals are handled by the main loop so engine shutdown never
// runs from signal context. Fatal signals exit immediately below.
static volatile sig_atomic_t pendingSignal = 0;

static size_t Sig_StrLen( const char *s )
{
	const char *end = s;

	while ( *end ) {
		end++;
	}
	return (size_t)( end - s );
}

static void Sig_Write( const char *s )
{
	(void)!write( STDERR_FILENO, s, Sig_StrLen( s ) );
}

static void Sig_WriteInt( int value )
{
	char buf[16];
	unsigned int v;
	int negative = ( value < 0 ) ? 1 : 0;
	int i = (int)sizeof( buf );

	v = negative ? (unsigned int)( -value ) : (unsigned int)value;
	do {
		buf[--i] = (char)( '0' + ( v % 10 ) );
		v /= 10;
	} while ( v && i > 0 );

	if ( negative && i > 0 ) {
		buf[--i] = '-';
	}

	(void)!write( STDERR_FILENO, buf + i, sizeof( buf ) - (size_t)i );
}

static void signal_handler( int sig )
{
	if ( sig == SIGHUP || sig == SIGINT || sig == SIGQUIT || sig == SIGTERM ) {
		pendingSignal = sig;
		return;
	}

#ifdef _DEBUG
	if ( sig == SIGSEGV || sig == SIGILL || sig == SIGBUS ) {
		void *syms[32];
		const size_t size = backtrace( syms, ARRAY_LEN( syms ) );
		backtrace_symbols_fd( syms, size, STDERR_FILENO );
	}
#endif

	Sig_Write( "Received fatal signal " );
	Sig_WriteInt( sig );
	Sig_Write( ", exiting...\n" );

	_exit( 128 + sig );
}

int Sys_CheckPendingSignal( void )
{
	int sig = pendingSignal;

	if ( sig ) {
		pendingSignal = 0;
	}
	return sig;
}

void InitSig( void )
{
	static const int fatalSignals[] = { SIGILL, SIGTRAP, SIGIOT, SIGBUS, SIGFPE, SIGSEGV };
	static const int termSignals[] = { SIGHUP, SIGINT, SIGQUIT, SIGTERM };
	struct sigaction sa;
	int i;

	Com_Memset( &sa, 0, sizeof( sa ) );
	sa.sa_handler = signal_handler;
	sigfillset( &sa.sa_mask );
	sa.sa_flags = 0;

	for ( i = 0; i < (int)ARRAY_LEN( fatalSignals ); i++ ) {
		sigaction( fatalSignals[ i ], &sa, NULL );
	}
	for ( i = 0; i < (int)ARRAY_LEN( termSignals ); i++ ) {
		sigaction( termSignals[ i ], &sa, NULL );
	}
}
