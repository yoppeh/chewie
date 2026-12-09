/**
 * @file context.c
 * @author Warren Mann (warren@nonvol.io)
 * @brief Manage context file.
 * @version 0.1.0
 * @date 2024-04-27
 * @copyright Copyright (c) 2024
 */
 
#include <ctype.h>
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>

#include <json-c/json_tokener.h>

#include "chewie.h"
#include "context.h"
#include "file.h"

/** @brief Strings used as context object keys */
#define CONTEXT_KEY_PROMPT              "prompt"
#define CONTEXT_KEY_AI_HOST             "ai-host"
#define CONTEXT_KEY_AI_PROVIDER         "ai-provider"
#define CONTEXT_KEY_MODEL               "model"
#define CONTEXT_KEY_CONTEXT_FILENAME    "context-filename"
/** @brief The Lua file older versions saved, removed when a context is loaded. */
#define CONTEXT_KEY_FUNCTION_FILENAME   "function-filename"
#define CONTEXT_KEY_RESPONSE            "response"
#define CONTEXT_KEY_HISTORY             "history"
#define CONTEXT_KEY_TIMESTAMP           "timestamp"
#define CONTEXT_KEY_SYSTEM_PROMPT       "system-prompt"
#define CONTEXT_KEY_NO_KEY              "no-key"

const char context_dir_default[] = "/.cache/chewie";
const char context_fn_default[] = "default-context.json";

static const char *context_fn = NULL;
static json_object *context_obj = NULL;
/** @brief Set by context_history_only(). */
static bool history_only = false;
/** @brief What a history-only context keeps: the history, and the conversation state ollama keeps under its name. */
static const char *const conversation_keys[] = {CONTEXT_KEY_HISTORY, "ollama"};

static bool is_conversation_key(const char *key);
static json_object *conversation_only(json_object *obj);
static int read_context_file(const char *fn, json_object **obj);
static json_object *new_trimmed_string(const char *s);

void context_add_history(const char *prompt, const char *response, const int64_t timestamp) {
    debug_enter();
    json_object *history_obj = NULL;
    json_object *new_entry = NULL;
    json_object *prompt_obj = NULL;
    json_object *response_obj = NULL;
    json_object *timestamp_obj = NULL;
    if (context_obj == NULL) {
        debug_return();
    }
    if (!json_object_object_get_ex(context_obj, CONTEXT_KEY_HISTORY, &history_obj) || !json_object_is_type(history_obj, json_type_array)) {
        if (history_obj != NULL) {
            log_warn(&logger, "Context history is not a list; starting a new history");
        }
        history_obj = json_object_new_array();
        if (history_obj == NULL) {
            debug_return();
        }
        json_object_object_add(context_obj, CONTEXT_KEY_HISTORY, history_obj);
    }
    if (prompt != NULL) {
        prompt_obj = new_trimmed_string(prompt);
    }
    if (response != NULL) {
        response_obj = new_trimmed_string(response);
    }
    timestamp_obj = json_object_new_int64(timestamp);
    if (timestamp_obj != NULL && prompt_obj != NULL && response_obj != NULL) {
        new_entry = json_object_new_object();
        json_object_object_add(new_entry, CONTEXT_KEY_TIMESTAMP, timestamp_obj);
        json_object_object_add(new_entry, CONTEXT_KEY_PROMPT, prompt_obj);
        json_object_object_add(new_entry, CONTEXT_KEY_RESPONSE, response_obj);
    }
    if (new_entry != NULL) {
        if (json_object_array_add(history_obj, new_entry) != 0) {
            json_object_put(new_entry);
        }
    } else {
        json_object_put(timestamp_obj);
        json_object_put(prompt_obj);
        json_object_put(response_obj);
    }
    debug_return();
}

json_object *context_get(const char *field) {
    debug_enter();
    json_object *result = NULL;
    if (context_obj == NULL) {
        debug_return(NULL);
    }
    json_object_object_get_ex(context_obj, field, &result);
    debug_return(result);
}

int context_load(const char *fn) {
    debug_enter();
    int result = 0;
    if (context_obj != NULL) {
        json_object_put(context_obj);
        context_obj = NULL;
    }
    if (fn != NULL) {
        free((void *)context_fn);
        context_fn = strdup(fn);
        result = read_context_file(fn, &context_obj);
        if (context_obj != NULL) {
            json_object_object_del(context_obj, CONTEXT_KEY_FUNCTION_FILENAME);
            if (history_only) {
                json_object *kept = conversation_only(context_obj);
                json_object_put(context_obj);
                context_obj = kept;
                if (context_obj == NULL) {
                    context_obj = json_object_new_object();
                }
            }
            debug_return(result);
        }
    }
    debug("creating new context_obj\n");
    context_obj = json_object_new_object();
    debug_return(result);
}

void context_history_only(void) {
    debug_enter();
    history_only = true;
    debug_return();
}

void context_new(const char *fn) {
    debug_enter();
    if (fn != NULL && fn != context_fn) {
        free((void *)context_fn);
        context_fn = strdup(fn);
    }
    debug("creating new context_obj\n");
    if (context_obj != NULL) {
        json_object_put(context_obj);
    }
    context_obj = json_object_new_object();
    debug_return();
}

void context_clear_provider_settings(void) {
    debug_enter();
    if (context_obj != NULL) {
        json_object_object_del(context_obj, CONTEXT_KEY_AI_HOST);
        json_object_object_del(context_obj, CONTEXT_KEY_MODEL);
        json_object_object_del(context_obj, CONTEXT_KEY_NO_KEY);
    }
    debug_return();
}

int context_delete_system_prompt(void) {
    debug_enter();
    if (context_obj == NULL) {
        debug_return(1);
    }
    json_object_object_del(context_obj, CONTEXT_KEY_SYSTEM_PROMPT);
    debug_return(0);
}

int context_dump_history(void) {
    debug_enter();
    int result = 1;
    if (context_obj == NULL) {
        log_error(&logger, "Error parsing context file");
        debug_return(1);
    }
    json_object *history_obj = NULL;
    json_object_object_get_ex(context_obj, CONTEXT_KEY_HISTORY, &history_obj);
    if (history_obj == NULL) {
        goto term;
    }
    int history_len = json_object_array_length(history_obj);
    for (int i = 0; i < history_len; i++) {
        json_object *query_obj = json_object_array_get_idx(history_obj, i);
        json_object *prompt_obj = NULL;
        json_object *response_obj = NULL;
        json_object *timestamp_obj = NULL;
        if (query_obj == NULL) {
            log_error(&logger, "Error getting history item");
            goto term;
        }
        json_object_object_get_ex(query_obj, CONTEXT_KEY_PROMPT, &prompt_obj);
        if (prompt_obj == NULL) {
            log_error(&logger, "Error getting prompt from history");
            goto term;
        }
        json_object_object_get_ex(query_obj, CONTEXT_KEY_RESPONSE, &response_obj);
        if (response_obj == NULL) {
            log_error(&logger, "Error getting AI response from history");
            goto term;
        }
        json_object_object_get_ex(query_obj, CONTEXT_KEY_TIMESTAMP, &timestamp_obj);
        if (timestamp_obj == NULL) {
            log_error(&logger, "Error getting query timestamp from history");
            goto term;
        }
        time_t ts = json_object_get_int64(timestamp_obj);
        printf("%s", ctime(&ts));
        printf("User: \"%s\"\n", json_object_get_string(prompt_obj));
        printf("AI: %s\n\n", json_object_get_string(response_obj));
    }
    result = 0;
term:
    debug_return(result);
}

const char *context_get_ai_host(void) {
    debug_enter();
    json_object *ai_host_obj = NULL;
    const char *ai_host = NULL;
    if (context_obj == NULL) {
        debug("context_obj is NULL\n");
        goto term;
    }
    if (!json_object_object_get_ex(context_obj, CONTEXT_KEY_AI_HOST, &ai_host_obj)) {
        debug("context_obj does not contain key \"%s\"\n", CONTEXT_KEY_AI_HOST);
        goto term;
    }
    ai_host = json_object_get_string(ai_host_obj);
term:
    debug_return(ai_host);
}

const char *context_get_ai_provider(void) {
    debug_enter();
    json_object *ai_provider_obj = NULL;
    const char *ai_provider = NULL;
    if (context_obj == NULL) {
        goto term;
    }
    if (!json_object_object_get_ex(context_obj, CONTEXT_KEY_AI_PROVIDER, &ai_provider_obj)) {
        goto term;
    }
    ai_provider = json_object_get_string(ai_provider_obj);
term:
    debug_return(ai_provider);
}

const char *context_get_model(void) {
    debug_enter();
    json_object *model_obj = NULL;
    const char *model = NULL;
    if (context_obj == NULL) {
        goto term;
    }
    if (!json_object_object_get_ex(context_obj, CONTEXT_KEY_MODEL, &model_obj)) {
        goto term;
    }
    if (model_obj != NULL) {
        model = json_object_get_string(model_obj);
    }
term:
    debug_return(model);
}

const char *context_get_system_prompt(void) {
    debug_enter();
    json_object *system_prompt_obj = NULL;
    const char *system_prompt = NULL;
    const char *result = NULL;
    if (context_obj == NULL) {
        goto term;
    }
    if (!json_object_object_get_ex(context_obj, CONTEXT_KEY_SYSTEM_PROMPT, &system_prompt_obj)) {
        goto term;
    }
    system_prompt = json_object_get_string(system_prompt_obj);
    if (system_prompt == NULL || system_prompt[0] == '\0') {
        goto term;
    }
    result = strdup(system_prompt);
term:
    debug_return(result);
}

json_object *context_get_history(void) {
    debug_enter();
    json_object *history_obj = NULL;
    if (context_obj == NULL) {
        debug("No context object\n");
        debug_return(NULL);
    }
    if (!json_object_object_get_ex(context_obj, CONTEXT_KEY_HISTORY, &history_obj)) {
        debug("No history object\n");
        debug_return(NULL);
    }
    debug("history_obj: %s\n", json_object_to_json_string_ext(history_obj, JSON_C_TO_STRING_PRETTY));
    debug_return(history_obj);
}

const char *context_get_history_prompt(json_object *entry) {
    debug_enter();
    debug_return(json_object_get_string(json_object_object_get(entry, CONTEXT_KEY_PROMPT)));
}

const char *context_get_history_response(json_object *entry) {
    debug_enter();
    debug_return(json_object_get_string(json_object_object_get(entry, CONTEXT_KEY_RESPONSE)));
}

int64_t context_get_history_timestamp(json_object *entry) {
    debug_enter();
    debug_return(json_object_get_int64(json_object_object_get(entry, CONTEXT_KEY_TIMESTAMP)));
}

int context_set(const char *field, json_object *obj) {
    debug_enter();
    if (context_obj == NULL || obj == NULL || field == NULL) {
        debug_return(1);
    }
    if (json_object_object_add(context_obj, field, json_object_get(obj))) {
        log_error(&logger, "Error adding field \"%s\" to context object", field);
        debug_return(1);
    }
    debug_return(0);
}

int context_set_ai_host(const char *s) {
    debug_enter();
    json_object *ai_host_obj = NULL;
    int result = 1;
    if (context_obj == NULL) {
        goto term;
    }
    ai_host_obj = json_object_new_string(s);
    if (ai_host_obj == NULL) {
        goto term;
    }
    json_object_object_add(context_obj, CONTEXT_KEY_AI_HOST, ai_host_obj);
    result = 0;
term:
    debug_return(result);
}

int context_set_ai_provider(const char *s) {
    debug_enter();
    json_object *ai_provider_obj = NULL;
    int result = 1;
    if (context_obj == NULL) {
        goto term;
    }
    ai_provider_obj = json_object_new_string(s);
    if (ai_provider_obj == NULL) {
        goto term;
    }
    json_object_object_add(context_obj, CONTEXT_KEY_AI_PROVIDER, ai_provider_obj);
    result = 0;
term:
    debug_return(result);
}

int context_set_model(const char *s) {
    debug_enter();
    json_object *model_obj = NULL;
    int result = 1;
    if (context_obj == NULL) {
        goto term;
    }
    model_obj = json_object_new_string(s);
    if (model_obj == NULL) {
        goto term;
    }
   json_object_object_add(context_obj, CONTEXT_KEY_MODEL, model_obj);
   result = 0;
term:
    debug_return(result);
}

int context_set_system_prompt(const char *s) {
    debug_enter();
    if (s == NULL) {
        debug_return(0);
    }
    json_object *system_prompt_obj = NULL;
    if (context_obj == NULL) {
        debug_return(1);
    }
    system_prompt_obj = json_object_new_string(s);
    if (system_prompt_obj == NULL) {
        debug_return(1);
    }
    json_object_object_add(context_obj, CONTEXT_KEY_SYSTEM_PROMPT, system_prompt_obj);
    debug_return(0);
}

void context_update(void) {
    debug_enter();
    debug("writing context file \"%s\"\n", context_fn);
    if (context_fn == NULL || context_obj == NULL) {
        debug_return();
    }
    json_object *kept = history_only ? conversation_only(context_obj) : json_object_get(context_obj);
    if (kept == NULL) {
        log_error(&logger, "Error saving the context file \"%s\"", context_fn);
        debug_return();
    }
    const char *s = json_object_to_json_string_ext(kept, JSON_C_TO_STRING_PRETTY);
    file_write(context_fn, s);
    json_object_put(kept);
    debug_return();
}

static bool is_conversation_key(const char *key) {
    for (size_t i = 0; i < sizeof(conversation_keys) / sizeof(conversation_keys[0]); i++) {
        if (strcmp(conversation_keys[i], key) == 0) {
            return true;
        }
    }
    return false;
}

/** @brief A new object holding only the conversation keys of obj, sharing their values; NULL if memory runs out. */
static json_object *conversation_only(json_object *obj) {
    json_object *kept = json_object_new_object();
    if (kept == NULL) {
        return NULL;
    }
    json_object_object_foreach(obj, key, value) {
        if (is_conversation_key(key)) {
            json_object_object_add(kept, key, json_object_get(value));
        }
    }
    return kept;
}

/**
 * @brief Read and parse the context file.
 * @param fn The file's name.
 * @param obj Set to the context, or to NULL if the file doesn't exist or holds nothing but white space, which starts a new context.
 * @return 0 on success, or 1 if the file can't be read or doesn't hold a JSON object, which is reported; *obj is then NULL.
 */
static int read_context_file(const char *fn, json_object **obj) {
    debug_enter();
    char *context = NULL;
    json_tokener *json = NULL;
    struct stat sb;
    int result = 1;
    *obj = NULL;
    if (fn == NULL) {
        log_error(&logger, "No context filename");
        debug_return(1);
    }
    if (stat(fn, &sb) != 0) {
        if (errno == ENOENT) {
            debug("context file %s doesn't exist yet\n", fn);
            debug_return(0);
        }
        log_error(&logger, "Unable to read context file \"%s\": %s", fn, strerror(errno));
        debug_return(1);
    }
    if (sb.st_size == 0) {
        debug_return(0);
    }
    /* file_read() reports why it failed. */
    context = file_read(fn);
    if (context == NULL) {
        debug_return(1);
    }
    size_t length = strlen(context);
    size_t start = 0;
    while (start < length && isspace((unsigned char)context[start])) {
        start++;
    }
    if (start == length) {
        result = 0;
        goto term;
    }
    json = json_tokener_new();
    if (json == NULL) {
        log_error(&logger, "Unable to allocate a JSON parser for context file \"%s\"", fn);
        goto term;
    }
    json_object *parsed = json_tokener_parse_ex(json, context, (int)length);
    enum json_tokener_error err = json_tokener_get_error(json);
    if (parsed == NULL) {
        const char *why = err == json_tokener_continue ? "it ends too soon" : json_tokener_error_desc(err);
        log_error(&logger, "Context file \"%s\" isn't valid JSON (%s); fix it, or use --reset to start a new context", fn, why);
        goto term;
    }
    size_t end = json_tokener_get_parse_end(json);
    while (end < length && isspace((unsigned char)context[end])) {
        end++;
    }
    if (end < length) {
        log_error(&logger, "Context file \"%s\" has more after its JSON value; fix it, or use --reset to start a new context", fn);
        json_object_put(parsed);
        goto term;
    }
    if (!json_object_is_type(parsed, json_type_object)) {
        log_error(&logger, "Context file \"%s\" doesn't hold a JSON object; fix it, or use --reset to start a new context", fn);
        json_object_put(parsed);
        goto term;
    }
    *obj = parsed;
    result = 0;
term:
    free(context);
    if (json != NULL) {
        json_tokener_free(json);
    }
    debug_return(result);
}

static json_object *new_trimmed_string(const char *s) {
    debug_enter();
    const char *end = s + strlen(s);
    while (s < end && isspace((unsigned char)*s)) s++;
    while (end > s && isspace((unsigned char)end[-1])) end--;
    debug_return(json_object_new_string_len(s, (int)(end - s)));
}
