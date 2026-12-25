#ifndef NK_CONFIG_H
#define NK_CONFIG_H

/*
 * Shared Nuklear configuration.  Keep this in sync between the implementation
 * and any translation unit that includes nuklear.h in header mode.
 */

#define NK_INCLUDE_FIXED_TYPES
#define NK_INCLUDE_STANDARD_VARARGS
#define NK_INCLUDE_VERTEX_BUFFER_OUTPUT
#define NK_INCLUDE_FONT_BAKING
#define NK_INCLUDE_DEFAULT_FONT

/*
 * Activate buttons on mouse release instead of mouse press.  This gives the
 * close buttons (and every other Nuklear button) the usual press-down visual
 * state before the action fires.
 */
#define NK_BUTTON_TRIGGER_ON_RELEASE

/* The engine provides its own allocator; do not pull in malloc/realloc/free. */
/* #define NK_INCLUDE_DEFAULT_ALLOCATOR */

/* The engine provides its own file system, therefore we only support memory functions instead */
/* #define NK_INCLUDE_STANDARD_IO */

#endif
