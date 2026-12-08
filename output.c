/**
 * @file output.c
 * @author Warren Mann (warren@nonvol.io)
 * @brief Print a response as it streams in and collect it for the history.
 * @version 0.1.0
 * @date 2026-12-08
 * @copyright Copyright (c) 2026
 */

#include <stdlib.h>
#include <string.h>

#include <json-c/json.h>

#include "chewie.h"
#include "file.h"
#include "output.h"
#include "setting.h"

static int emit(output_t *o, const char *s);

/** @brief Streamed text ended partway through a line. */
static bool line_open = false;

void output_init(output_t *o, json_object *options) {
    debug_enter();
    json_object *buffered = NULL;
    memset(o, 0, sizeof(*o));
    o->buffered = json_object_object_get_ex(options, SETTING_KEY_BUFFERED, &buffered) && json_object_get_boolean(buffered);
    debug_return();
}

int output_text(output_t *o, const char *s) {
    debug_enter();
    if (s == NULL || s[0] == '\0') {
        debug_return(0);
    }
    if (o->new_turn) {
        o->new_turn = false;
        if (o->last != '\0' && o->last != '\n' && emit(o, "\n")) {
            debug_return(1);
        }
    }
    debug_return(emit(o, s));
}

void output_next_turn(output_t *o) {
    debug_enter();
    o->new_turn = true;
    debug_return();
}

char *output_finish(output_t *o) {
    debug_enter();
    char *text = o->tmp != NULL ? file_read_tmp(&o->tmp) : strdup("");
    if (text == NULL) {
        log_error(&logger, "Error reading the response from its temporary file");
        debug_return(NULL);
    }
    if (o->buffered) {
        fputs(text, stdout);
    }
    fputs("\n", stdout);
    fflush(stdout);
    line_open = false;
    debug_return(text);
}

void output_end_line(void) {
    debug_enter();
    if (line_open) {
        fputs("\n", stdout);
        fflush(stdout);
        line_open = false;
    }
    debug_return();
}

void output_free(output_t *o) {
    debug_enter();
    if (o->tmp != NULL) {
        fclose(o->tmp);
        o->tmp = NULL;
    }
    debug_return();
}

static int emit(output_t *o, const char *s) {
    if (file_append_tmp(&o->tmp, s)) {
        return 1;
    }
    if (!o->buffered) {
        fputs(s, stdout);
        fflush(stdout);
        line_open = s[strlen(s) - 1] != '\n';
    }
    o->last = s[strlen(s) - 1];
    return 0;
}
