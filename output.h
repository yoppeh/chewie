/**
 * @file output.h
 * @author Warren Mann (warren@nonvol.io)
 * @brief Print a response as it streams in and collect it for the history.
 * @version 0.1.0
 * @date 2026-12-08
 * @copyright Copyright (c) 2026
 * @details
 * Text is printed as it arrives unless the buffered setting (the b option) is
 * on, in which case it's printed once the response is complete. Either way the
 * whole response is collected so it can be saved in the context history.
 */

#ifndef _OUTPUT_H
#define _OUTPUT_H

#include <stdbool.h>
#include <stdio.h>

#include <json-c/json_object.h>

/** @brief Response output state. */
typedef struct output_t {
    bool buffered;      // Print the response only when it's complete.
    bool new_turn;      // A new model turn began; its text goes on a new line.
    char last;          // The last character of the response so far, '\0' if none.
    FILE *tmp;          // The response so far.
} output_t;

/**
 * @brief Prepare to output a response.
 * @param o The output state.
 * @param options The settings, which say whether output is buffered.
 */
extern void output_init(output_t *o, json_object *options);

/**
 * @brief Add a piece of the response, printing it unless output is buffered.
 * @param o The output state.
 * @param s The text.
 * @return 0 on success, 1 on failure.
 */
extern int output_text(output_t *o, const char *s);

/**
 * @brief Start a new model turn, as after tool calls. If the previous turn's text didn't end a line, the next text starts on a new one.
 * @param o The output state.
 */
extern void output_next_turn(output_t *o);

/**
 * @brief Finish the response: print it if output is buffered, then end the line.
 * @param o The output state.
 * @return The whole response, which the caller frees, or NULL on error.
 */
extern char *output_finish(output_t *o);

/**
 * @brief If streamed text left a line unfinished, end it, so an error message printed next starts on its own line.
 */
extern void output_end_line(void);

/**
 * @brief Release the output state without finishing it, as when a query fails.
 * @param o The output state.
 */
extern void output_free(output_t *o);

#endif // _OUTPUT_H
