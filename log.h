/**
 * @file log.h
 * @author Warren Mann (warren@nonvol.io)
 * @brief Leveled logging to a stream in c.
 * @details A log_t writes messages at or below its level to a FILE *, one
 * line each, starting with the time (UTC), the application's name, the
 * process id, the source file and line, and the message's level. The macros
 * log_error(), log_warn(), log_info(), log_debug() and log_trace() fill in
 * the file and line, and evaluate their arguments only when the message
 * will be written.
 *
 * How lines are written is chosen when log.c is compiled. Ordinarily
 * log_write() writes the line to the stream and flushes it before
 * returning, so the line is with the operating system, and survives the
 * program crashing, by the time the call returns. Compiled with
 * LOG_THREADED defined, log.c gives each log_t a thread of its own that
 * writes the lines, so log_write() only formats the line and queues it;
 * this needs POSIX threads, which on Windows MinGW-w64 provides. Code that uses the log is the same either way,
 * and log_t has the same layout, so only log.c needs LOG_THREADED.
 * @version 0.0.1
 * @date 2026-11-03
 * @copyright Copyright (c) 2026
 */

#ifndef LOG_H
#define LOG_H

#include <stddef.h>
#include <stdio.h>

#if defined(__MINGW32__)
/// @brief Has the compiler check log_write()'s format against its
/// arguments. MinGW's gcc takes printf to mean Microsoft's old runtime,
/// without %zu or %lld, so the c99 formats the library needs are named.
#define LOG_PRINTF_FORMAT(f, a) __attribute__((format(gnu_printf, f, a)))
#elif defined(__GNUC__) || defined(__clang__)
/// @brief Has the compiler check log_write()'s format against its arguments.
#define LOG_PRINTF_FORMAT(f, a) __attribute__((format(printf, f, a)))
#else
#define LOG_PRINTF_FORMAT(f, a)
#endif

/**
 * @brief Error codes for the log functions.
 */
typedef enum log_error_t {
    LOG_OK = 0,
    LOG_NO_MEM,
    LOG_NO_MATCH,
    LOG_ERROR,
} log_error_t;

/**
 * @brief The levels of messages, from the most to the least important.
 * @details A log writes the messages at its own level and every level
 * before it: a log at LOG_LEVEL_INFO writes errors, warnings and info
 * messages, and drops debug and trace messages.
 */
typedef enum log_level_t {
    /// @brief Something failed.
    LOG_LEVEL_ERROR = 0,
    /// @brief Something may be wrong.
    LOG_LEVEL_WARN,
    /// @brief What the program is doing, in outline.
    LOG_LEVEL_INFO,
    /// @brief Detail for finding problems.
    LOG_LEVEL_DEBUG,
    /// @brief Everything.
    LOG_LEVEL_TRACE,
    /// @brief The same as LOG_LEVEL_TRACE: a log that writes every message.
    LOG_LEVEL_ALL = LOG_LEVEL_TRACE,
} log_level_t;

/**
 * @brief A log.
 * @details stream and level are those given to log_init() (level can be
 * changed with log_set_level()), and name a copy of its name, made with
 * malloc() (NULL if it was given none).
 * writer is the writer thread's state where log.c was compiled with
 * LOG_THREADED, and NULL otherwise. These fields can be read, but should not
 * be changed by the application.
 *
 * log_init() must be called before using a log, and log_free() when it is
 * no longer needed. Every function accepts a NULL log, and a log that was
 * freed or whose log_init() failed (stream is NULL), which writes nothing.
 *
 * log_write(), the macros and log_flush() can be called from any number of
 * threads at once; see log_write(). log_init(), log_set_level() and
 * log_free() must not run at the same time as any other call on the same
 * log.
 */
typedef struct log_t {
    FILE *stream;
    log_level_t level;
    char *name;
    struct log_writer_t *writer;
} log_t;

/**
 * @brief Waits until every line written so far is in the stream, and
 * flushes it.
 * @details Without LOG_THREADED, log_write() has already written
 * and flushed each line, so this only calls fflush() again. With it, this waits for the
 * writer thread to write every line queued before the call, then flushes. The log's
 * fields aren't changed, so it can be const; with LOG_THREADED, the
 * writer's failure flag is cleared under the writer's own lock.
 * @param log The log.
 * @return LOG_OK, or LOG_ERROR if log is NULL or empty, or if writing or
 * flushing a line failed since log_init() or the last log_flush().
 */
extern log_error_t log_flush(const log_t *log);

/**
 * @brief Stops a log, after writing every line queued, and frees what it
 * allocated.
 * @details With LOG_THREADED, the writer thread writes every queued line and
 * ends before this returns. The stream is flushed but not closed: it belongs
 * to the caller, who closes it, if it needs closing, after this. The log_t
 * itself isn't freed; it is left empty, and acts like a log whose log_init()
 * failed until it is initialized again.
 * @param log The log to free.
 * @return LOG_OK, or LOG_ERROR if log is NULL.
 */
extern log_error_t log_free(log_t *log);

/**
 * @brief Initializes a log in a log_t the caller provides.
 * @param log The log to initialize. It can be anywhere: on the stack, in
 * another structure or on the heap.
 * @param stream Where to write, such as stderr or a file the caller opened.
 * The log doesn't close it.
 * @param level The least important level written; see log_level_t.
 * @param name The application's name, written on every line. The log keeps
 * a copy. NULL or "" leaves it out of the lines.
 * @return LOG_OK, LOG_NO_MEM, or LOG_ERROR if log or stream is NULL, level
 * isn't a log_level_t, or the writer thread
 * couldn't be started; on an error, the log is left empty.
 */
extern log_error_t log_init(log_t *log, FILE *stream, log_level_t level, const char *name);

/**
 * @brief Returns the name of a level, as it appears in log lines.
 * @param level The level.
 * @return "ERROR", "WARN", "INFO", "DEBUG" or "TRACE", or NULL if level isn't
 * a log_level_t.
 */
extern const char *log_level_name(log_level_t level);

/**
 * @brief Finds the level with a name, for reading a level from an option or
 * a configuration file.
 * @param name A name as log_level_name() returns it, in any case ("warn",
 * "Warn" and "WARN" are the same), or "all", for LOG_LEVEL_ALL.
 * @param level Set to the level found; left as it was if there is none.
 * @return LOG_OK, LOG_NO_MATCH if name isn't the name of a level, or
 * LOG_ERROR if name or level is NULL.
 */
extern log_error_t log_level_parse(const char *name, log_level_t *level);

/**
 * @brief Changes the least important level a log writes.
 * @details It must not be called while other threads use the log.
 * @param log The log.
 * @param level The new level; see log_level_t.
 * @return LOG_OK, or LOG_ERROR if log is NULL or empty or level isn't a
 * log_level_t, leaving the level as it was.
 */
extern log_error_t log_set_level(log_t *log, log_level_t level);

/**
 * @brief Writes a message to the log, if its level is at or before the
 * log's.
 * @details The line is the time (UTC, as "2026-11-03 21:54:01"), the log's
 * name, the process id (where there is one: on POSIX systems), "file:line",
 * the level's name and the message, separated by two spaces and followed by
 * a newline, as in:
 *
 *     2026-11-03 21:54:01  server  4242  main.c:31  WARN   disk 91% full
 *
 * Without LOG_THREADED, the line is formatted in a 512-byte buffer on
 * the stack, written with one fwrite() and flushed, with the stream locked
 * where there is flockfile() (on POSIX systems), so lines from threads
 * writing at once don't mix; a longer line is written in parts under the
 * same lock. The line is with the operating system when this returns, so
 * a crash, abort() or _exit() afterwards doesn't lose it. The flush is a
 * system call, most of what a line costs: about 140 ns to a file on Linux
 * and 1.4 us on macOS. With LOG_THREADED, the line is formatted, in memory allocated
 * for it, and queued for the writer thread, which writes the lines in the
 * order they were queued and flushes the stream whenever it has written
 * every queued line; lines still queued when the program exits or crashes
 * are lost, so call log_flush() or log_free() first. The log's fields aren't changed, so it can be const;
 * with LOG_THREADED, the writer's queue is changed under the writer's
 * own lock.
 * @param log The log.
 * @param level The message's level.
 * @param file The source file to name, normally __FILE__. NULL leaves out
 * "file:line".
 * @param line The line to name, normally __LINE__.
 * @param format A printf() format, then its arguments. No newline is needed.
 * @return LOG_OK, also when the message's level is after the log's and
 * nothing is written; LOG_NO_MEM if the line couldn't be allocated (with
 * LOG_THREADED); or LOG_ERROR if log or format is NULL, the log is empty,
 * level isn't a log_level_t, or writing failed (without LOG_THREADED; with
 * it, log_flush() reports failed writes).
 */
extern log_error_t log_write(const log_t *log, log_level_t level, const char *file, int line, const char *format, ...) LOG_PRINTF_FORMAT(5, 6);

/**
 * @brief Writes a message at a level, from this file and line, if the log
 * writes that level.
 * @details log can be a const log_t *. The arguments after log, a
 * printf() format and its arguments, are evaluated only if the message will
 * be written. log is evaluated once.
 * The macro is a single statement, safe in an if without braces.
 */
#define LOG_AT(log, at, ...)                                                                        \
    do {                                                                                                \
        const log_t *log_at_log_ = (log);                                                       \
        if (log_at_log_ != NULL && log_at_log_->stream != NULL && (at) <= log_at_log_->level) { \
            log_write(log_at_log_, (at), __FILE__, __LINE__, __VA_ARGS__);                      \
        }                                                                                               \
    } while (0)

/// @brief Writes an error message: log_error(&log, "format", ...).
#define log_error(log, ...) LOG_AT((log), LOG_LEVEL_ERROR, __VA_ARGS__)
/// @brief Writes a warning: log_warn(&log, "format", ...).
#define log_warn(log, ...) LOG_AT((log), LOG_LEVEL_WARN, __VA_ARGS__)
/// @brief Writes an info message: log_info(&log, "format", ...).
#define log_info(log, ...) LOG_AT((log), LOG_LEVEL_INFO, __VA_ARGS__)
/// @brief Writes a debug message: log_debug(&log, "format", ...).
#define log_debug(log, ...) LOG_AT((log), LOG_LEVEL_DEBUG, __VA_ARGS__)
/// @brief Writes a trace message: log_trace(&log, "format", ...).
#define log_trace(log, ...) LOG_AT((log), LOG_LEVEL_TRACE, __VA_ARGS__)

#endif // LOG_H
