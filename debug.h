/**
 * @file debug.h
 * @author Warren Mann (warren@nonvol.io)
 * @brief Debug tracing, indented by call depth, in c.
 * @details The macros debug(), debug_enter(), debug_leave(),
 * debug_return(), debug_indent_inc() and debug_indent_dec()
 * trace a program's calls and messages to stderr, each line indented by how
 * deep the calling thread is in the functions that called
 * debug_enter(), and starting with the source file and line. They do
 * this only where DEBUG is defined when this header is included. Otherwise
 * they do nothing, their arguments aren't evaluated, and debug_return()
 * simply returns.
 *
 * Like <assert.h>, this header can be included again after defining or
 * undefining DEBUG, and the macros follow the new setting. Define
 * DEBUG_STREAM before including it to trace to another FILE * than
 * stderr.
 *
 * The functions behind the macros, debug_print(), debug_indent()
 * and debug_depth(), are always compiled, so tracing can be turned on
 * in some source files and not others.
 * @version 0.0.1
 * @date 2026-11-03
 * @copyright Copyright (c) 2026
 */

#ifndef DEBUG_H
#define DEBUG_H

#include <stddef.h>
#include <stdio.h>

#if defined(__MINGW32__)
/// @brief Has the compiler check debug_print()'s format against its
/// arguments. MinGW's gcc takes printf to mean Microsoft's old runtime,
/// without %zu or %lld, so the c99 formats the library needs are named.
#define DEBUG_PRINTF_FORMAT(f, a) __attribute__((format(gnu_printf, f, a)))
#elif defined(__GNUC__) || defined(__clang__)
/// @brief Has the compiler check debug_print()'s format against its
/// arguments.
#define DEBUG_PRINTF_FORMAT(f, a) __attribute__((format(printf, f, a)))
#else
#define DEBUG_PRINTF_FORMAT(f, a)
#endif

/// @brief The spaces each level of depth indents by.
#define DEBUG_INDENT_WIDTH 4

/// @brief The most spaces a line is indented by, however deep the thread is.
#define DEBUG_INDENT_MAX 80

/**
 * @brief Writes one line of trace: indentation, location and message.
 * @details Writes DEBUG_INDENT_WIDTH spaces for each level of the
 * calling thread's depth (at most DEBUG_INDENT_MAX), then "file:line: ",
 * then format and its arguments, as fprintf() would. No newline is added.
 * The line is formatted into a 512-byte buffer on the stack and written
 * with one fwrite(), so lines from different threads, and from processes
 * sharing an unbuffered stream such as stderr, don't mix. A longer line is
 * written in parts, with the stream locked where the platform has
 * flockfile() (POSIX) or _lock_file() (Windows).
 * @param stream Where to write. NULL writes nothing.
 * @param file The source file to name, normally __FILE__. NULL leaves out
 * the location.
 * @param line The line to name, normally __LINE__.
 * @param format A printf() format. NULL writes the indentation and location
 * alone.
 */
extern void debug_print(FILE *stream, const char *file, int line, const char *format, ...) DEBUG_PRINTF_FORMAT(4, 5);

/**
 * @brief Returns the calling thread's depth.
 * @details Each thread has its own depth, starting at 0.
 * @return The depth.
 */
extern size_t debug_depth(void);

/**
 * @brief Changes the calling thread's depth.
 * @details The depth never goes below 0: a change that would take it there
 * leaves it at 0.
 * @param levels The levels to add, or, if negative, to take away.
 */
extern void debug_indent(int levels);

#endif // DEBUG_H

// The macros are outside the include guard, so that including this header
// again redefines them to follow DEBUG, as <assert.h> does with NDEBUG.

#undef debug
#undef debug_enter
#undef debug_indent_dec
#undef debug_indent_inc
#undef debug_leave
#undef debug_return

#ifndef DEBUG_STREAM
/// @brief The stream the macros write to. Define it before including this
/// header to write somewhere else.
#define DEBUG_STREAM stderr
#endif

#ifdef DEBUG

/**
 * @brief Writes a message, as printf() would, indented and with the file and
 * line. No newline is added.
 */
#define debug(...)                                                    \
    debug_print(DEBUG_STREAM, __FILE__, __LINE__, __VA_ARGS__)

/**
 * @brief Writes the name of the function it is in, as "name()", and goes one
 * level deeper. Put it at the start of a function, and leave the function
 * with debug_return() or debug_leave().
 */
#define debug_enter()                                                 \
    do {                                                                  \
        debug_print(DEBUG_STREAM, __FILE__, __LINE__, "%s()\n", \
                        __func__);                                       \
        debug_indent(1);                                              \
    } while (0)

/// @brief Comes back one level, for the end of a void function that called
/// debug_enter() and doesn't return through debug_return().
#define debug_leave() debug_indent(-1)

/**
 * @brief Comes back one level and returns, from a function that called
 * debug_enter(): debug_return(value) returns value, and
 * debug_return() returns from a void function. The value is evaluated after coming back,
 * so what it traces is at the caller's depth.
 */
#define debug_return(...)                                             \
    do {                                                                  \
        debug_indent(-1);                                             \
        return __VA_ARGS__;                                               \
    } while (0)

/// @brief Goes one level deeper, without writing anything.
#define debug_indent_inc() debug_indent(1)

/// @brief Comes back one level, without writing anything.
#define debug_indent_dec() debug_indent(-1)

#else

#define debug(...) ((void)0)
#define debug_enter() ((void)0)
#define debug_leave() ((void)0)
#define debug_return(...) return __VA_ARGS__
#define debug_indent_inc() ((void)0)
#define debug_indent_dec() ((void)0)

#endif // DEBUG
