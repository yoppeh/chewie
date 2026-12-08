/**
 * @file sse.c
 * @author Warren Mann (warren@nonvol.io)
 * @brief Server-sent events parser for streamed API responses.
 * @version 0.1.0
 * @date 2026-12-08
 * @copyright Copyright (c) 2026
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <json-c/json.h>

#include "chewie.h"
#include "output.h"
#include "sse.h"

static int buffer_append(sse_buffer_t *b, const char *s, size_t len);
static void buffer_clear(sse_buffer_t *b);
static int check_response(sse_parser_t *p);
static int dispatch(sse_parser_t *p);
static int process_line(sse_parser_t *p, const char *line, size_t len);
static size_t write_callback(void *contents, size_t size, size_t nmemb, void *user_data);

void sse_init(sse_parser_t *p, CURL *curl, sse_event_func_t handler, void *user_data) {
    debug_enter();
    memset(p, 0, sizeof(*p));
    p->curl = curl;
    p->handler = handler;
    p->user_data = user_data;
    debug_return();
}

int sse_perform(sse_parser_t *p) {
    debug_enter();
    curl_easy_setopt(p->curl, CURLOPT_WRITEFUNCTION, write_callback);
    curl_easy_setopt(p->curl, CURLOPT_WRITEDATA, (void *)p);
    CURLcode res = curl_easy_perform(p->curl);
    if (p->stopped) {
        /* The handler, or write_callback() on an allocation failure, already said why. */
        debug_return(1);
    }
    if (res != CURLE_OK) {
        output_end_line();
        fprintf(stderr, "API request error: %s\n", curl_easy_strerror(res));
        debug_return(1);
    }
    if (p->raw) {
        long status = 0;
        curl_easy_getinfo(p->curl, CURLINFO_RESPONSE_CODE, &status);
        debug("raw response (HTTP status %ld): %s\n", status, p->body.s != NULL ? p->body.s : "");
        if (p->body.s == NULL || !sse_print_error(p->body.s)) {
            fprintf(stderr, "Error: unexpected response from API (HTTP status %ld)\n", status);
            if (p->body.s != NULL) {
                fprintf(stderr, "%s\n", p->body.s);
            }
        }
        debug_return(1);
    }
    /* A stream may end without the blank line that ends its last event. */
    if (p->line.len > 0 && process_line(p, p->line.s, p->line.len) != 0) {
        debug_return(1);
    }
    if (dispatch(p) != 0) {
        debug_return(1);
    }
    debug_return(0);
}

void sse_free(sse_parser_t *p) {
    debug_enter();
    free(p->line.s);
    free(p->event.s);
    free(p->data.s);
    free(p->body.s);
    memset(p, 0, sizeof(*p));
    debug_return();
}

bool sse_print_error(const char *data) {
    debug_enter();
    bool found = false;
    json_object *obj = json_tokener_parse(data);
    json_object *error = NULL;
    json_object *message = NULL;
    /* Gemini wraps its error in an array. */
    json_object *o = json_object_is_type(obj, json_type_array) ? json_object_array_get_idx(obj, 0) : obj;
    if (json_object_is_type(o, json_type_object) && json_object_object_get_ex(o, "error", &error) && error != NULL) {
        output_end_line();
        if (json_object_is_type(error, json_type_string)) {
            fprintf(stderr, "API error: %s\n", json_object_get_string(error));
        } else if (json_object_object_get_ex(error, "message", &message) && message != NULL) {
            fprintf(stderr, "API error: %s\n", json_object_get_string(message));
        } else {
            fprintf(stderr, "API error: %s\n", json_object_to_json_string_ext(error, JSON_C_TO_STRING_PLAIN));
        }
        found = true;
    }
    json_object_put(obj);
    debug_return(found);
}

static int buffer_append(sse_buffer_t *b, const char *s, size_t len) {
    if (b->len + len + 1 > b->cap) {
        size_t cap = b->cap > 0 ? b->cap : 256;
        while (cap < b->len + len + 1) {
            cap *= 2;
        }
        char *n = realloc(b->s, cap);
        if (n == NULL) {
            fprintf(stderr, "Error allocating memory for API response\n");
            return 1;
        }
        b->s = n;
        b->cap = cap;
    }
    memcpy(b->s + b->len, s, len);
    b->len += len;
    b->s[b->len] = '\0';
    return 0;
}

static void buffer_clear(sse_buffer_t *b) {
    b->len = 0;
    if (b->s != NULL) {
        b->s[0] = '\0';
    }
}

/**
 * @brief On the first write, check whether the response is an event stream. An HTTP error, or a body of another type, is collected whole so its error message can be printed.
 */
static int check_response(sse_parser_t *p) {
    long status = 0;
    char *content_type = NULL;
    p->checked = true;
    curl_easy_getinfo(p->curl, CURLINFO_RESPONSE_CODE, &status);
    curl_easy_getinfo(p->curl, CURLINFO_CONTENT_TYPE, &content_type);
    debug("HTTP status %ld, content type %s\n", status, content_type != NULL ? content_type : "(none)");
    if (status < 200 || status > 299 || (content_type != NULL && strstr(content_type, "text/event-stream") == NULL)) {
        p->raw = true;
    }
    return 0;
}

static int dispatch(sse_parser_t *p) {
    int result = 0;
    if (p->data.len > 0) {
        /* Each data line added a newline; the last one isn't part of the data. */
        p->data.s[--p->data.len] = '\0';
        debug("event %s: %s\n", p->event.len > 0 ? p->event.s : "message", p->data.s);
        result = p->handler(p->event.len > 0 ? p->event.s : "message", p->data.s, p->user_data);
    }
    buffer_clear(&p->event);
    buffer_clear(&p->data);
    return result;
}

/**
 * @brief Handle one line of the stream, without its line ending.
 * @return 0 to continue, nonzero to stop.
 */
static int process_line(sse_parser_t *p, const char *line, size_t len) {
    if (len == 0) {
        return dispatch(p);
    }
    if (line[0] == ':') {
        /* A comment, such as a keep-alive. */
        return 0;
    }
    const char *colon = memchr(line, ':', len);
    size_t field_len = colon != NULL ? (size_t)(colon - line) : len;
    const char *value = colon != NULL ? colon + 1 : line + len;
    size_t value_len = len - (value - line);
    if (value_len > 0 && value[0] == ' ') {
        value++;
        value_len--;
    }
    if (field_len == 4 && memcmp(line, "data", 4) == 0) {
        if (buffer_append(&p->data, value, value_len) || buffer_append(&p->data, "\n", 1)) {
            return 1;
        }
    } else if (field_len == 5 && memcmp(line, "event", 5) == 0) {
        buffer_clear(&p->event);
        if (buffer_append(&p->event, value, value_len)) {
            return 1;
        }
    }
    /* id, retry and unknown fields are ignored. */
    return 0;
}

static size_t write_callback(void *contents, size_t size, size_t nmemb, void *user_data) {
    sse_parser_t *p = (sse_parser_t *)user_data;
    size_t len = size * nmemb;
    const char *s = (const char *)contents;
    if (!p->checked && check_response(p) != 0) {
        p->stopped = true;
        return 0;
    }
    if (p->raw) {
        if (buffer_append(&p->body, s, len)) {
            p->stopped = true;
            return 0;
        }
        return len;
    }
    /* Lines end with \n or \r\n. A line can be split across writes, so it's collected until its \n arrives. */
    while (len > 0) {
        const char *nl = memchr(s, '\n', len);
        size_t n = nl != NULL ? (size_t)(nl - s) : len;
        if (buffer_append(&p->line, s, n)) {
            p->stopped = true;
            return 0;
        }
        if (nl == NULL) {
            break;
        }
        size_t line_len = p->line.len;
        if (line_len > 0 && p->line.s[line_len - 1] == '\r') {
            line_len--;
        }
        int r = process_line(p, p->line.s, line_len);
        buffer_clear(&p->line);
        if (r != 0) {
            p->stopped = true;
            return 0;
        }
        s += n + 1;
        len -= n + 1;
    }
    return size * nmemb;
}
