/*
 * Internal parser/lexer test harness.
 *
 * This is not part of the engine or mod ABI. It links parser.c and lexer.c
 * with minimal stubs so the preprocessor can be tested from memory/static files.
 */

#include "q_shared.h"
#include "qcommon.h"
#include "lexer.h"
#include "parser.h"

#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <ctype.h>
#include <math.h>

/* -------------------------------------------------------------------------- */
/* Minimal engine stubs                                                       */
/* -------------------------------------------------------------------------- */

static int z_allocations;
static int test_errors;
static int test_warnings;
static char last_message[4096];

#ifdef ZONE_DEBUG
void *Z_TagMallocDebug( size_t size, memtag_t tag, const char *label, const char *file, int line ) {
	(void)tag;
	(void)label;
	(void)file;
	(void)line;
	z_allocations++;
	return malloc( size ? size : 1 );
}
#else
void *Z_TagMalloc( size_t size, memtag_t tag ) {
	(void)tag;
	z_allocations++;
	return malloc( size ? size : 1 );
}
#endif

void Z_Free( void *ptr ) {
	if ( ptr ) {
		z_allocations--;
		free( ptr );
	}
}

float Q_fabs( float f ) {
	return f < 0.0f ? -f : f;
}

int Q_stricmp( const char *s1, const char *s2 ) {
	int c1, c2;

	do {
		c1 = tolower( (unsigned char)*s1++ );
		c2 = tolower( (unsigned char)*s2++ );
	} while ( c1 && c1 == c2 );

	return c1 - c2;
}

void Q_strncpyz( char *dest, const char *src, int destsize ) {
	if ( !dest || destsize <= 0 ) {
		return;
	}
	strncpy( dest, src, (size_t)destsize - 1 );
	dest[destsize - 1] = '\0';
}

void Q_strcat( char *dest, int size, const char *src ) {
	int len;

	if ( !dest || !src || size <= 0 ) {
		return;
	}
	len = (int)strlen( dest );
	if ( len >= size - 1 ) {
		return;
	}
	Q_strncpyz( dest + len, src, size - len );
}

int Com_sprintf( char *dest, int size, const char *fmt, ... ) {
	va_list ap;
	int ret;

	va_start( ap, fmt );
	ret = vsnprintf( dest, (size_t)size, fmt, ap );
	va_end( ap );
	return ret;
}

void QDECL Com_Printf( const char *fmt, ... ) {
	va_list ap;
	char buf[4096];

	va_start( ap, fmt );
	vsnprintf( buf, sizeof( buf ), fmt, ap );
	va_end( ap );

	Q_strncpyz( last_message, buf, sizeof( last_message ) );
	if ( strstr( buf, "Error:" ) ) {
		test_errors++;
	}
	if ( strstr( buf, "Warning:" ) ) {
		test_warnings++;
	}
	if ( getenv( "PARSER_TEST_VERBOSE" ) ) {
		fputs( buf, stderr );
	}
}

void Q_NO_RETURN QDECL Com_Error( errorParm_t level, const char *fmt, ... ) {
	va_list ap;

	(void)level;
	fprintf( stderr, "FATAL: " );
	va_start( ap, fmt );
	vfprintf( stderr, fmt, ap );
	va_end( ap );
	fprintf( stderr, "\n" );
	abort();
}

/* -------------------------------------------------------------------------- */
/* Tiny in-memory virtual filesystem                                          */
/* -------------------------------------------------------------------------- */

#define VFS_MAX_FILES   32
#define VFS_MAX_HANDLES 64

typedef struct {
	const char *name;
	const char *data;
	int length;
} vfs_file_t;

typedef struct {
	int used;
	const vfs_file_t *file;
	int offset;
} vfs_handle_t;

static vfs_file_t vfs_files[VFS_MAX_FILES];
static int vfs_file_count;
static vfs_handle_t vfs_handles[VFS_MAX_HANDLES];

static void vfs_reset( void ) {
	vfs_file_count = 0;
	memset( vfs_files, 0, sizeof( vfs_files ) );
	memset( vfs_handles, 0, sizeof( vfs_handles ) );
}

static void vfs_add( const char *name, const char *data ) {
	if ( vfs_file_count >= VFS_MAX_FILES ) {
		fprintf( stderr, "vfs table full\n" );
		abort();
	}
	vfs_files[vfs_file_count].name = name;
	vfs_files[vfs_file_count].data = data;
	vfs_files[vfs_file_count].length = (int)strlen( data );
	vfs_file_count++;
}

int FS_FOpenFileByMode( const char *qpath, fileHandle_t *f, fsMode_t mode ) {
	int i, j;

	if ( f ) {
		*f = 0;
	}
	if ( !f || mode != FS_READ ) {
		return -1;
	}
	for ( i = 0; i < vfs_file_count; i++ ) {
		if ( !strcmp( vfs_files[i].name, qpath ) ) {
			for ( j = 1; j < VFS_MAX_HANDLES; j++ ) {
				if ( !vfs_handles[j].used ) {
					vfs_handles[j].used = 1;
					vfs_handles[j].file = &vfs_files[i];
					vfs_handles[j].offset = 0;
					*f = j;
					return vfs_files[i].length;
				}
			}
			return -1;
		}
	}
	return -1;
}

int FS_Read( void *buffer, int len, fileHandle_t f ) {
	vfs_handle_t *h;
	int remaining, count;

	if ( f <= 0 || f >= VFS_MAX_HANDLES || !vfs_handles[f].used ) {
		return -1;
	}
	h = &vfs_handles[f];
	remaining = h->file->length - h->offset;
	count = len < remaining ? len : remaining;
	if ( count > 0 ) {
		memcpy( buffer, h->file->data + h->offset, (size_t)count );
		h->offset += count;
	}
	return count;
}

void FS_FCloseFile( fileHandle_t f ) {
	if ( f > 0 && f < VFS_MAX_HANDLES ) {
		vfs_handles[f].used = 0;
	}
}

/* -------------------------------------------------------------------------- */
/* Test helpers                                                               */
/* -------------------------------------------------------------------------- */

static int failures;

#define CHECK( cond ) \
	do { \
		if ( !(cond) ) { \
			fprintf( stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond ); \
			failures++; \
		} \
	} while ( 0 )

static void reset_parser_state( void ) {
	int i;

	PC_RemoveAllGlobalDefines();
	for ( i = 1; i < 64; i++ ) {
		PC_FreeSourceHandle( i );
	}
	vfs_reset();
	test_errors = 0;
	test_warnings = 0;
	last_message[0] = '\0';
}

static void finish_test( void ) {
	int i;

	PC_RemoveAllGlobalDefines();
	for ( i = 1; i < 64; i++ ) {
		PC_FreeSourceHandle( i );
	}
	if ( z_allocations != 0 ) {
		fprintf( stderr, "FAIL leak: %d allocations still live\n", z_allocations );
		failures++;
		z_allocations = 0;
	}
}

static int load_script( const char *name, const char *content ) {
	int handle;

	vfs_add( name, content );
	handle = PC_LoadSourceHandle( name );
	CHECK( handle > 0 );
	return handle;
}

static int read_token( int handle, pc_token_t *token ) {
	memset( token, 0, sizeof( *token ) );
	return PC_ReadTokenHandle( handle, token );
}

static void expect_token( int handle, const char *string, int type ) {
	pc_token_t token;

	if ( !read_token( handle, &token ) ) {
		fprintf( stderr, "FAIL: expected token '%s', got EOF/error\n", string );
		failures++;
		return;
	}
	if ( strcmp( token.string, string ) != 0 || token.type != type ) {
		fprintf( stderr, "FAIL: expected '%s' (type %d), got '%s' (type %d)\n",
				 string, type, token.string, token.type );
		failures++;
	}
}

static void expect_tokens( int handle, const char **tokens, int count, int type ) {
	int i;

	for ( i = 0; i < count; i++ ) {
		expect_token( handle, tokens[i], type );
	}
}

static void expect_eof( int handle ) {
	pc_token_t token;

	if ( read_token( handle, &token ) ) {
		fprintf( stderr, "FAIL: expected EOF, got '%s'\n", token.string );
		failures++;
	}
}

/* -------------------------------------------------------------------------- */
/* Tests                                                                      */
/* -------------------------------------------------------------------------- */

static void test_numbers( void ) {
	pc_token_t token;
	int handle;

	reset_parser_state();
	handle = load_script( "numbers.txt",
		"0b1010 0B1111 0b101u 0b10L 0x1f 077 42 1.5 .5 1.2.3 0b 0x\n" );

	CHECK( read_token( handle, &token ) );
	CHECK( token.type == TT_NUMBER );
	CHECK( token.subtype & TT_BINARY );
	CHECK( token.subtype & TT_INTEGER );
	CHECK( strcmp( token.string, "0b1010" ) == 0 );
	CHECK( token.intvalue == 10 );
	CHECK( token.floatvalue == 10.0f );

	CHECK( read_token( handle, &token ) );
	CHECK( strcmp( token.string, "0B1111" ) == 0 );
	CHECK( token.intvalue == 15 );
	CHECK( token.subtype & TT_BINARY );

	CHECK( read_token( handle, &token ) );
	CHECK( strcmp( token.string, "0b101" ) == 0 );
	CHECK( token.intvalue == 5 );
	CHECK( token.subtype & ( TT_BINARY | TT_UNSIGNED ) );

	CHECK( read_token( handle, &token ) );
	CHECK( strcmp( token.string, "0b10" ) == 0 );
	CHECK( token.intvalue == 2 );
	CHECK( token.subtype & ( TT_BINARY | TT_LONG ) );

	CHECK( read_token( handle, &token ) );
	CHECK( strcmp( token.string, "0x1f" ) == 0 );
	CHECK( token.intvalue == 31 );
	CHECK( token.subtype & TT_HEX );

	CHECK( read_token( handle, &token ) );
	CHECK( strcmp( token.string, "077" ) == 0 );
	CHECK( token.intvalue == 63 );
	CHECK( token.subtype & TT_OCTAL );

	CHECK( read_token( handle, &token ) );
	CHECK( strcmp( token.string, "42" ) == 0 );
	CHECK( token.intvalue == 42 );
	CHECK( token.subtype & TT_DECIMAL );

	CHECK( read_token( handle, &token ) );
	CHECK( strcmp( token.string, "1.5" ) == 0 );
	CHECK( token.subtype & TT_FLOAT );
	CHECK( Q_fabs( token.floatvalue - 1.5f ) < 0.001f );

	CHECK( read_token( handle, &token ) );
	CHECK( strcmp( token.string, ".5" ) == 0 );
	CHECK( token.subtype & TT_FLOAT );
	CHECK( Q_fabs( token.floatvalue - 0.5f ) < 0.001f );

	/* 1.2.3 must not be consumed as one number after the second dot fix. */
	CHECK( read_token( handle, &token ) );
	CHECK( strcmp( token.string, "1.2" ) == 0 );
	CHECK( token.subtype & TT_FLOAT );
	CHECK( Q_fabs( token.floatvalue - 1.2f ) < 0.001f );
	CHECK( read_token( handle, &token ) );
	CHECK( strcmp( token.string, ".3" ) == 0 );
	CHECK( token.subtype & TT_FLOAT );
	CHECK( Q_fabs( token.floatvalue - 0.3f ) < 0.001f );

	/* Empty 0b/0x prefixes remain consistent with the existing 0x behavior. */
	CHECK( read_token( handle, &token ) );
	CHECK( strcmp( token.string, "0b" ) == 0 );
	CHECK( token.intvalue == 0 );
	CHECK( token.subtype & TT_BINARY );

	CHECK( read_token( handle, &token ) );
	CHECK( strcmp( token.string, "0x" ) == 0 );
	CHECK( token.intvalue == 0 );
	CHECK( token.subtype & TT_HEX );

	expect_eof( handle );
	CHECK( test_errors == 0 );
	CHECK( PC_FreeSourceHandle( handle ) );
	finish_test();
}

static void test_macros( void ) {
	const char *expected[] = { "1", "2", "+", "3", "abc", "foobar" };
	int handle;

	reset_parser_state();
	handle = load_script( "macros.txt",
		"#define A 1\n"
		"#define ADD(x,y) x+y\n"
		"#define STR(x) #x\n"
		"#define CAT(a,b) a##b\n"
		"#define EMPTY\n"
		"A EMPTY ADD(2,3) STR(abc) CAT(foo,bar)\n" );

	expect_token( handle, expected[0], TT_NUMBER );
	expect_token( handle, expected[1], TT_NUMBER );
	expect_token( handle, expected[2], TT_PUNCTUATION );
	expect_token( handle, expected[3], TT_NUMBER );
	expect_token( handle, expected[4], TT_STRING );
	expect_token( handle, expected[5], TT_NAME );
	expect_eof( handle );
	CHECK( test_errors == 0 );
	CHECK( PC_FreeSourceHandle( handle ) );
	finish_test();
}

static void test_recursive_macro( void ) {
	pc_token_t token;
	int handle;

	reset_parser_state();
	handle = load_script( "recursive.txt",
		"#define A B\n"
		"#define B A\n"
		"A\n" );

	CHECK( read_token( handle, &token ) == 0 );
	CHECK( test_errors > 0 );
	CHECK( PC_FreeSourceHandle( handle ) );
	finish_test();
}

static void test_conditionals( void ) {
	const char *expected[] = { "one", "two", "three", "four" };
	int handle;

	reset_parser_state();
	handle = load_script( "cond.txt",
		"#define A\n"
		"#ifdef A\n"
		"one\n"
		"#elifdef A\n"
		"bad\n"
		"#endif\n"
		"#ifndef B\n"
		"two\n"
		"#else\n"
		"bad2\n"
		"#endif\n"
		"#if 0\n"
		"skip\n"
		"#elif 1\n"
		"three\n"
		"#else\n"
		"bad3\n"
		"#endif\n"
		"$if (1)\n"
		"$ifdef A\n"
		"four\n"
		"$elifdef A\n"
		"bad4\n"
		"$endif\n"
		"$endif\n" );

	expect_tokens( handle, expected, 4, TT_NAME );
	expect_eof( handle );
	CHECK( test_errors == 0 );
	CHECK( PC_FreeSourceHandle( handle ) );
	finish_test();
}

static void test_templates( void ) {
	pc_token_t token;
	const char *expected[] = { "val", "val" };
	const char *expected2[] = { "foo", "after" };
	int handle;

	reset_parser_state();
	handle = load_script( "template.txt",
		"$template TWICE(x)\n"
		"x x\n"
		"$endtemplate\n"
		"TWICE(val)\n" );

	expect_tokens( handle, expected, 2, TT_NAME );
	expect_eof( handle );
	CHECK( test_errors == 0 );
	CHECK( PC_FreeSourceHandle( handle ) );

	reset_parser_state();
	handle = load_script( "template2.txt",
		"$template ADDONE(x)\n"
		"$evalint((x)+1)\n"
		"$endtemplate\n"
		"ADDONE(4)\n" );

	CHECK( read_token( handle, &token ) );
	CHECK( token.type == TT_NUMBER );
	CHECK( strcmp( token.string, "5" ) == 0 );
	CHECK( token.intvalue == 5 );
	expect_eof( handle );
	CHECK( test_errors == 0 );
	CHECK( PC_FreeSourceHandle( handle ) );

	reset_parser_state();
	handle = load_script( "template3.txt",
		"$template T\n"
		"foo\n"
		"$endtemplate\n"
		"T\n"
		"after\n" );

	expect_tokens( handle, expected2, 2, TT_NAME );
	expect_eof( handle );
	CHECK( test_errors == 0 );
	CHECK( PC_FreeSourceHandle( handle ) );

	/* Unterminated template must error and not leave a partial define. */
	reset_parser_state();
	handle = load_script( "template_bad.txt",
		"$template BAD\n"
		"body\n" );

	CHECK( read_token( handle, &token ) == 0 );
	CHECK( test_errors > 0 );
	CHECK( PC_FreeSourceHandle( handle ) );

	/* '$' immediately at EOF inside a template must not read uninitialized data. */
	reset_parser_state();
	handle = load_script( "template_bad2.txt",
		"$template BAD2\n"
		"$" );

	CHECK( read_token( handle, &token ) == 0 );
	CHECK( test_errors > 0 );
	CHECK( PC_FreeSourceHandle( handle ) );
	finish_test();
}

static void test_evaluator( void ) {
	pc_token_t token;
	const char *expected[] = { "yes", "ok" };
	int handle;

	/* '#if defined' with no operand must error, not crash. */
	reset_parser_state();
	handle = load_script( "eval_defined.txt",
		"#if defined\n"
		"bad\n"
		"#endif\n" );

	CHECK( read_token( handle, &token ) == 0 );
	CHECK( test_errors > 0 );
	CHECK( PC_FreeSourceHandle( handle ) );

	reset_parser_state();
	handle = load_script( "eval_string.txt",
		"#if \"foo\" == \"foo\"\n"
		"yes\n"
		"#else\n"
		"bad\n"
		"#endif\n"
		"#if 1 / 0.5\n"
		"ok\n"
		"#else\n"
		"bad2\n"
		"#endif\n" );

	expect_tokens( handle, expected, 2, TT_NAME );
	expect_eof( handle );
	CHECK( test_errors == 0 );
	CHECK( PC_FreeSourceHandle( handle ) );

	reset_parser_state();
	handle = load_script( "eval_mixed.txt",
		"#if \"foo\" == 1\n"
		"bad\n"
		"#endif\n" );

	CHECK( read_token( handle, &token ) == 0 );
	CHECK( test_errors > 0 );
	CHECK( PC_FreeSourceHandle( handle ) );

	reset_parser_state();
	handle = load_script( "eval_divzero.txt",
		"#if 1 / 0\n"
		"bad\n"
		"#endif\n" );

	CHECK( read_token( handle, &token ) == 0 );
	CHECK( test_errors > 0 );
	CHECK( PC_FreeSourceHandle( handle ) );

	reset_parser_state();
	handle = load_script( "eval_directives.txt",
		"#eval 2+2\n"
		"$evalint(2*3+1)\n"
		"$evalfloat(1/2)\n"
		"#eval -5\n" );

	CHECK( read_token( handle, &token ) );
	CHECK( token.type == TT_NUMBER );
	CHECK( strcmp( token.string, "4" ) == 0 );
	CHECK( token.intvalue == 4 );
	CHECK( token.floatvalue == 4.0f );

	CHECK( read_token( handle, &token ) );
	CHECK( strcmp( token.string, "7" ) == 0 );
	CHECK( token.intvalue == 7 );

	CHECK( read_token( handle, &token ) );
	CHECK( strcmp( token.string, "0.50" ) == 0 );
	CHECK( token.type == TT_NUMBER );
	CHECK( Q_fabs( token.floatvalue - 0.5f ) < 0.001f );

	CHECK( read_token( handle, &token ) );
	CHECK( token.type == TT_PUNCTUATION );
	CHECK( strcmp( token.string, "-" ) == 0 );
	CHECK( read_token( handle, &token ) );
	CHECK( token.type == TT_NUMBER );
	CHECK( strcmp( token.string, "5" ) == 0 );
	CHECK( token.floatvalue == -5.0f );

	expect_eof( handle );
	CHECK( test_errors == 0 );
	CHECK( PC_FreeSourceHandle( handle ) );
	finish_test();
}

static void test_lexer_hardening( void ) {
	pc_token_t token;
	static char long_strings[8192];
	int handle, i;
	size_t pos;

	reset_parser_state();
	handle = load_script( "escapes.txt",
		"\"a\\nb\\x41\\065\"\n" );

	CHECK( read_token( handle, &token ) );
	CHECK( token.type == TT_STRING );
	CHECK( strcmp( token.string, "a\nbAA" ) == 0 );
	expect_eof( handle );
	CHECK( test_errors == 0 );
	CHECK( PC_FreeSourceHandle( handle ) );

	reset_parser_state();
	handle = load_script( "bad_escape_hex.txt", "\"\\x\"\n" );
	CHECK( read_token( handle, &token ) == 0 );
	CHECK( test_errors > 0 );
	CHECK( PC_FreeSourceHandle( handle ) );

	reset_parser_state();
	handle = load_script( "bad_escape.txt", "\"\\q\"\n" );
	CHECK( read_token( handle, &token ) == 0 );
	CHECK( test_errors > 0 );
	CHECK( PC_FreeSourceHandle( handle ) );

	reset_parser_state();
	handle = load_script( "unterminated_comment.txt", "a /* nope" );
	expect_token( handle, "a", TT_NAME );
	CHECK( read_token( handle, &token ) == 0 );
	CHECK( test_errors > 0 );
	CHECK( strstr( last_message, "unterminated comment" ) != NULL );
	CHECK( PC_FreeSourceHandle( handle ) );

	/* High-bit bytes must not be treated as whitespace. */
	reset_parser_state();
	handle = load_script( "highbit.txt", "a \xFF b" );
	expect_token( handle, "a", TT_NAME );
	CHECK( read_token( handle, &token ) == 0 );
	CHECK( test_errors > 0 );
	CHECK( PC_FreeSourceHandle( handle ) );

	/* Many adjacent empty strings used to overflow the C stack. */
	reset_parser_state();
	pos = 0;
	for ( i = 0; i < 2000; i++ ) {
		memcpy( long_strings + pos, "\"\" ", 3 );
		pos += 3;
	}
	long_strings[pos] = '\0';
	handle = load_script( "long_strings.txt", long_strings );
	CHECK( read_token( handle, &token ) );
	CHECK( token.type == TT_STRING );
	CHECK( token.string[0] == '\0' );
	expect_eof( handle );
	CHECK( test_errors == 0 );
	CHECK( PC_FreeSourceHandle( handle ) );
	finish_test();
}

static void test_includes_and_lines( void ) {
	pc_token_t token;
	char filename[256];
	int line, handle;

	reset_parser_state();
	vfs_add( "inc.txt", "included\n" );
	handle = load_script( "main.txt", "#include \"inc.txt\"\nmain\n" );

	expect_token( handle, "included", TT_NAME );
	CHECK( PC_SourceFileAndLine( handle, filename, &line ) );
	CHECK( strcmp( filename, "inc.txt" ) == 0 );
	CHECK( line == 1 );

	expect_token( handle, "main", TT_NAME );
	CHECK( PC_SourceFileAndLine( handle, filename, &line ) );
	CHECK( strcmp( filename, "main.txt" ) == 0 );
	CHECK( line == 2 );

	expect_eof( handle );
	CHECK( test_errors == 0 );
	CHECK( PC_FreeSourceHandle( handle ) );

	/* Recursive include must log an error, free the loaded script, and continue. */
	reset_parser_state();
	handle = load_script( "self.txt", "#include \"self.txt\"\nself\n" );
	expect_token( handle, "self", TT_NAME );
	expect_eof( handle );
	CHECK( test_errors > 0 );
	CHECK( PC_FreeSourceHandle( handle ) );

	/* A lexer error in an included file must not silently resume in the parent. */
	reset_parser_state();
	vfs_add( "badinc.txt", "/* unterminated" );
	handle = load_script( "parent.txt", "#include \"badinc.txt\"\nafter\n" );
	CHECK( read_token( handle, &token ) == 0 );
	CHECK( read_token( handle, &token ) == 0 );
	CHECK( test_errors > 0 );
	CHECK( PC_FreeSourceHandle( handle ) );
	finish_test();
}

static void test_partial_define_cleanup( void ) {
	pc_token_t token;
	int handle;

	reset_parser_state();
	handle = load_script( "partial.txt",
		"#define BAD(a,a)\n"
		"BAD\n" );

	/* First read fails on the malformed define. */
	CHECK( read_token( handle, &token ) == 0 );
	CHECK( test_errors > 0 );

	/* The closing ')' from the malformed parameter list is still pending. */
	CHECK( read_token( handle, &token ) );
	CHECK( token.type == TT_PUNCTUATION );
	CHECK( strcmp( token.string, ")" ) == 0 );

	/* The partial BAD define must have been removed, so BAD reads as a name. */
	CHECK( read_token( handle, &token ) );
	CHECK( token.type == TT_NAME );
	CHECK( strcmp( token.string, "BAD" ) == 0 );
	expect_eof( handle );
	CHECK( PC_FreeSourceHandle( handle ) );
	finish_test();
}

static void test_global_defines_and_unread( void ) {
	int handle;

	reset_parser_state();
	CHECK( PC_AddGlobalDefine( "GLOBAL 7" ) );
	handle = load_script( "global.txt", "GLOBAL\n" );
	expect_token( handle, "7", TT_NUMBER );
	expect_eof( handle );
	CHECK( PC_FreeSourceHandle( handle ) );
	PC_RemoveAllGlobalDefines();

	/* Failed define creation must not leak. */
	CHECK( PC_AddGlobalDefine( "BROKEN(" ) == 0 );
	CHECK( PC_AddGlobalDefine( "OK 2" ) );
	handle = load_script( "global2.txt", "OK\n" );
	expect_token( handle, "2", TT_NUMBER );
	expect_eof( handle );
	CHECK( PC_FreeSourceHandle( handle ) );
	PC_RemoveAllGlobalDefines();

	reset_parser_state();
	handle = load_script( "unread.txt", "one two" );
	expect_token( handle, "one", TT_NAME );
	PC_UnreadLastTokenHandle( handle );
	expect_token( handle, "one", TT_NAME );
	expect_token( handle, "two", TT_NAME );
	expect_eof( handle );
	CHECK( PC_FreeSourceHandle( handle ) );
	finish_test();
}

static void test_binary_in_preprocessor( void ) {
	const char *expected[] = { "yes" };
	int handle;

	reset_parser_state();
	handle = load_script( "binary_eval.txt",
		"#if 0b101 == 5\n"
		"yes\n"
		"#else\n"
		"no\n"
		"#endif\n" );

	expect_tokens( handle, expected, 1, TT_NAME );
	expect_eof( handle );
	CHECK( test_errors == 0 );
	CHECK( PC_FreeSourceHandle( handle ) );
	finish_test();
}

#define RUN_TEST( name ) \
	do { \
		if ( getenv( "PARSER_TEST_VERBOSE" ) ) { \
			fprintf( stderr, "running %s\n", #name ); \
		} \
		name(); \
	} while ( 0 )

int main( void ) {
	RUN_TEST( test_numbers );
	RUN_TEST( test_binary_in_preprocessor );
	RUN_TEST( test_macros );
	RUN_TEST( test_recursive_macro );
	RUN_TEST( test_conditionals );
	RUN_TEST( test_templates );
	RUN_TEST( test_evaluator );
	RUN_TEST( test_lexer_hardening );
	RUN_TEST( test_includes_and_lines );
	RUN_TEST( test_partial_define_cleanup );
	RUN_TEST( test_global_defines_and_unread );

	if ( failures ) {
		fprintf( stderr, "%d test failure(s)\n", failures );
		return 1;
	}
	printf( "parser_tests: all passed\n" );
	return 0;
}
