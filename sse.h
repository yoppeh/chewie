/**
 * @file sse.h
 * @author Warren Mann (warren@nonvol.io)
 * @brief Server-sent events parser for streamed API responses.
 * @version 0.1.0
 * @date 2026-12-08
 * @copyright Copyright (c) 2026
 * @details
 * The OpenAI, Anthropic and Gemini APIs stream responses as server-sent events
 * (text/event-stream). This module runs a curl request, splits the body into
 * events as it arrives and passes each one to a handler. When the server
 * answers with an HTTP error, or with something other than an event stream,
 * the body is collected instead and its error message is printed.
 */

#ifndef _SSE_H
#define _SSE_H

#include <stdbool.h>
#include <stddef.h>

#include <curl/curl.h>

/**
 * @brief Called once for each event in the stream.
 * @param event The event name, "message" when the event didn't name one.
 * @param data The event's data, with multiple data lines joined by newlines.
 * @param user_data The pointer given to sse_init().
 * @return 0 to continue, nonzero to stop the transfer. The handler reports the reason for stopping.
 */
typedef int (*sse_event_func_t)(const char *event, const char *data, void *user_data);

/** @brief Growable, NUL-terminated string. */
typedef struct sse_buffer_t {
    char *s;
    size_t len;
    size_t cap;
} sse_buffer_t;

/** @brief State for one streamed request. */
typedef struct sse_parser_t {
    CURL *curl;                 // The request being run.
    sse_event_func_t handler;   // Called for each event.
    void *user_data;            // Passed to handler.
    bool checked;               // The HTTP status and content type have been checked.
    bool raw;                   // The response isn't an event stream, so the body is collected in body.
    bool stopped;               // The handler or an allocation failure stopped the transfer.
    sse_buffer_t line;          // The line being received.
    sse_buffer_t event;         // The current event's name.
    sse_buffer_t data;          // The current event's data.
    sse_buffer_t body;          // The whole body, when raw is set.
} sse_parser_t;

/**
 * @brief Prepare a parser for a request.
 * @param p The parser.
 * @param curl The curl handle, already set up with the URL, headers and body.
 * @param handler Called for each event.
 * @param user_data Passed to handler.
 */
extern void sse_init(sse_parser_t *p, CURL *curl, sse_event_func_t handler, void *user_data);

/**
 * @brief Run the request, passing each event to the handler. Errors are printed.
 * @param p The parser.
 * @return 0 when the whole stream was received, 1 on failure.
 */
extern int sse_perform(sse_parser_t *p);

/**
 * @brief Free the parser's buffers. The parser can be reused after sse_init().
 * @param p The parser.
 */
extern void sse_free(sse_parser_t *p);

/**
 * @brief Print the error message in an API error body: {"error": {"message": ...}}, the same wrapped in an array, or {"error": "..."}.
 * @param data The JSON text.
 * @return true if an error was found and printed.
 */
extern bool sse_print_error(const char *data);

#endif // _SSE_H
