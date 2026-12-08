/**
 * @file anthropic.c
 * @author Warren Mann (warren@nonvol.io)
 * @brief Interface to Anthropic API.
 * @version 0.1.0
 * @date 2026-12-08
 * @copyright Copyright (c) 2026
 */

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <curl/curl.h>
#include <json-c/json.h>

#include "chewie.h"
#include "action.h"
#include "api.h"
#include "anthropic.h"
#include "context.h"
#include "file.h"
#include "function.h"
#include "option.h"
#include "output.h"
#include "setting.h"
#include "sse.h"

static const char default_host[] = "https://api.anthropic.com";
static const char api_query_endpoint[] = "/v1/messages";
static const char api_listmodels_endpoint[] = "/v1/models?limit=1000";
static const char default_model[] = "claude-sonnet-5-5";
static const char api_version_header[] = "anthropic-version: 2023-06-01";
static const char auth_prefix[] = "x-api-key: ";
static const char ai_provider[] = "anthropic";
/** @brief Anthropic requires an upper bound on the length of each response. */
static const int max_tokens = 8192;

/** @brief Growable buffer that collects a response body as curl delivers it. */
typedef struct response_buffer_t {
    char *data;
    size_t len;
} response_buffer_t;

/** @brief What query_event() collects from a streamed response. */
typedef struct query_state_t {
    output_t *output;           // Where the response text goes.
    json_object *content;       // The response's content blocks, put together from the stream.
    char stop_reason[32];       // Why the model stopped, empty until message_delta says.
    bool done;                  // The message_stop event arrived.
} query_state_t;

/** @brief Key under which a block's streamed tool input is collected until the block ends. Removed before the block is sent back. */
static const char partial_input_key[] = "chewie_partial_input";

static CURL *curl = NULL;
static struct curl_slist *curl_headers = NULL;

static void anthropic_exit(void);
static int anthropic_init(void);
static action_t **get_actions(void);
static const char *get_api_name(void);
static const char *get_default_host(void);
static const char *get_default_model(void);
static int get_embeddings(json_object *settings);
static char *get_endpoint(const char *host, const char *endpoint);
static option_t **get_options(void);
static json_object *get_tools(json_object *options);
static int append_field(json_object *obj, const char *key, const char *s);
static json_object *perform_request(json_object *body, const char *endpoint);
static int print_model_list(json_object *options);
static int query(json_object *options);
static int query_event(const char *event, const char *data, void *user_data);
static json_object *query_get_history(void);
static int setup_request(json_object *body, const char *endpoint);
static int string_compare(const void *a, const void *b);
static json_object *use_tools(json_object *content);
static size_t write_callback(void *contents, size_t size, size_t nmemb, void *user_data);

static api_interface_t anthropic_api_interface = {
    .get_actions = get_actions,
    .get_options = get_options,
    .get_default_host = get_default_host,
    .get_default_model = get_default_model,
    .get_embeddings = get_embeddings,
    .get_api_name = get_api_name,
    .print_model_list = print_model_list,
    .query = query
};

const api_interface_t *anthropic_get_aip_interface(void) {
    debug_enter();
    debug_return &anthropic_api_interface;
}

static void anthropic_exit(void) {
    debug_enter();
    if (curl != NULL) {
        curl_easy_cleanup(curl);
        curl = NULL;
    }
    if (curl_headers != NULL) {
        curl_slist_free_all(curl_headers);
        curl_headers = NULL;
    }
    curl_global_cleanup();
    debug_return;
}

static int anthropic_init(void) {
    debug_enter();
    CURLcode res = curl_global_init(CURL_GLOBAL_DEFAULT);
    if (res != CURLE_OK) {
        fprintf(stderr, "API request error: %s\n", curl_easy_strerror(res));
        debug_return 1;
    }
    curl = curl_easy_init();
    if (curl == NULL) {
        fprintf(stderr, "Error initializing curl\n");
        debug_return 1;
    }
    debug_return 0;
}

static action_t **get_actions(void) {
    debug_enter();
    debug_return NULL;
}

static const char *get_api_name(void) {
    debug_enter();
    debug_return ai_provider;
}

static const char *get_default_host(void) {
    debug_enter();
    char *host = NULL;
    const char *s = getenv("ANTHROPIC_HOST");
    if (s != NULL) {
        if (strstr(s, "://") == NULL) {
            size_t l = strlen(s) + sizeof("https://");
            host = malloc(l);
            if (host != NULL) {
                snprintf(host, l, "https://%s", s);
            }
        } else {
            host = strdup(s);
        }
    } else {
        host = strdup(default_host);
    }
    debug_return host;
}

static const char *get_default_model(void) {
    debug_enter();
    debug_return strdup(default_model);
}

static int get_embeddings(json_object *settings) {
    debug_enter();
    (void)settings;
    fprintf(stderr, "Error: %s doesn't provide an embeddings API\n", ai_provider);
    debug_return 1;
}

static char *get_endpoint(const char *host, const char *api_endpoint) {
    debug_enter();
    size_t endpoint_size = strlen(host) + strlen(api_endpoint) + 1;
    char *endpoint = malloc(endpoint_size);
    if (endpoint == NULL) {
        fprintf(stderr, "Error allocating memory for API endpoint\n");
        debug_return NULL;
    }
    snprintf(endpoint, endpoint_size, "%s%s", host, api_endpoint);
    debug_return endpoint;
}

static option_t **get_options(void) {
    debug_enter();
    debug_return NULL;
}

/**
 * @brief Convert the tool definitions in the settings (OpenAI's format) to Anthropic's format.
 * @return New array of tools, NULL if there are none or on error.
 */
static json_object *get_tools(json_object *options) {
    debug_enter();
    json_object *tools = NULL;
    if (!json_object_object_get_ex(options, SETTING_KEY_TOOLS, &tools) || !json_object_is_type(tools, json_type_array)) {
        debug_return NULL;
    }
    json_object *result = json_object_new_array();
    if (result == NULL) {
        fprintf(stderr, "Error creating new JSON object\n");
        debug_return NULL;
    }
    for (size_t i = 0, n = json_object_array_length(tools); i < n; i++) {
        json_object *tool = json_object_array_get_idx(tools, i);
        json_object *function = NULL;
        json_object *value = NULL;
        if (!json_object_object_get_ex(tool, "function", &function)) {
            function = tool;
        }
        json_object *new_tool = json_object_new_object();
        if (new_tool == NULL) {
            fprintf(stderr, "Error creating new JSON object\n");
            json_object_put(result);
            debug_return NULL;
        }
        if (json_object_object_get_ex(function, "name", &value)) {
            json_object_object_add(new_tool, "name", json_object_get(value));
        }
        if (json_object_object_get_ex(function, "description", &value)) {
            json_object_object_add(new_tool, "description", json_object_get(value));
        }
        if (json_object_object_get_ex(function, "parameters", &value) && value != NULL) {
            json_object_object_add(new_tool, "input_schema", json_object_get(value));
        } else {
            json_object *schema = json_object_new_object();
            json_object_object_add(schema, "type", json_object_new_string("object"));
            json_object_object_add(schema, "properties", json_object_new_object());
            json_object_object_add(new_tool, "input_schema", schema);
        }
        json_object_array_add(result, new_tool);
    }
    debug_return result;
}

/**
 * @brief Send a request and parse the response.
 * @param body Request body to POST, or NULL to GET.
 * @param endpoint Full URL.
 * @return The parsed response, which the caller must release, or NULL on error (the error has already been reported).
 */
/**
 * @brief Set up a request: headers, body and URL. The caller sets the write callback.
 * @param body The request body, or NULL for a GET.
 * @param endpoint The URL.
 * @return 0 on success, 1 on failure.
 */
static int setup_request(json_object *body, const char *endpoint) {
    debug_enter();
    const char *token = getenv("ANTHROPIC_API_KEY");
    if (token == NULL) {
        fprintf(stderr, "Error: ANTHROPIC_API_KEY is not set\n");
        debug_return 1;
    }
    size_t auth_header_size = sizeof(auth_prefix) + strlen(token);
    char *auth_header = malloc(auth_header_size);
    if (auth_header == NULL) {
        fprintf(stderr, "Error allocating %zu bytes of memory for auth header\n", auth_header_size);
        debug_return 1;
    }
    snprintf(auth_header, auth_header_size, "%s%s", auth_prefix, token);
    curl_easy_reset(curl);
    if (curl_headers != NULL) {
        curl_slist_free_all(curl_headers);
    }
    curl_headers = curl_slist_append(NULL, auth_header);
    free(auth_header);
    curl_headers = curl_slist_append(curl_headers, api_version_header);
    if (body != NULL) {
        const char *s = json_object_to_json_string_ext(body, JSON_C_TO_STRING_PLAIN);
        debug("anthropic request: %s\n", s);
        curl_headers = curl_slist_append(curl_headers, "Content-Type: application/json");
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, s);
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, (long)strlen(s));
        curl_easy_setopt(curl, CURLOPT_POST, 1L);
    }
    curl_easy_setopt(curl, CURLOPT_URL, endpoint);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, curl_headers);
    debug_return 0;
}

static json_object *perform_request(json_object *body, const char *endpoint) {
    debug_enter();
    response_buffer_t buffer = { NULL, 0 };
    json_object *response = NULL;
    json_object *error = NULL;
    if (setup_request(body, endpoint)) {
        debug_return NULL;
    }
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_callback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, (void *)&buffer);
    CURLcode res = curl_easy_perform(curl);
    if (res != CURLE_OK) {
        fprintf(stderr, "API request error: %s\n", curl_easy_strerror(res));
        goto term;
    }
    debug("anthropic response: %.*s\n", (int)buffer.len, buffer.data != NULL ? buffer.data : "");
    response = buffer.data != NULL ? json_tokener_parse(buffer.data) : NULL;
    if (!json_object_is_type(response, json_type_object)) {
        long status = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
        fprintf(stderr, "Error parsing response from API (HTTP status %ld)\n", status);
        json_object_put(response);
        response = NULL;
        goto term;
    }
    if (json_object_object_get_ex(response, "error", &error) && error != NULL) {
        json_object *message = NULL;
        if (json_object_object_get_ex(error, "message", &message)) {
            fprintf(stderr, "API error: %s\n", json_object_get_string(message));
        } else {
            fprintf(stderr, "API error: %s\n", json_object_to_json_string_ext(error, JSON_C_TO_STRING_PLAIN));
        }
        json_object_put(response);
        response = NULL;
    }
term:
    free(buffer.data);
    debug_return response;
}

static int print_model_list(json_object *options) {
    debug_enter();
    json_object *field_obj = NULL;
    json_object *response = NULL;
    json_object *data = NULL;
    const char **model_names = NULL;
    const char *host = default_host;
    char *endpoint = NULL;
    int result = 1;
    if (anthropic_init()) {
        goto term;
    }
    if (json_object_object_get_ex(options, SETTING_KEY_AI_HOST, &field_obj)) {
        host = json_object_get_string(field_obj);
    }
    if ((endpoint = get_endpoint(host, api_listmodels_endpoint)) == NULL) {
        goto term;
    }
    if ((response = perform_request(NULL, endpoint)) == NULL) {
        goto term;
    }
    if (!json_object_object_get_ex(response, "data", &data) || !json_object_is_type(data, json_type_array)) {
        fprintf(stderr, "Error getting models from response\n");
        goto term;
    }
    size_t model_count = json_object_array_length(data);
    model_names = malloc((model_count + 1) * sizeof(char *));
    if (model_names == NULL) {
        fprintf(stderr, "Error allocating memory for model names\n");
        goto term;
    }
    for (size_t i = 0; i < model_count; i++) {
        json_object *id = NULL;
        if (!json_object_object_get_ex(json_object_array_get_idx(data, i), "id", &id) || json_object_get_string(id) == NULL) {
            fprintf(stderr, "Error getting model id from response\n");
            goto term;
        }
        model_names[i] = json_object_get_string(id);
    }
    qsort(model_names, model_count, sizeof(char *), string_compare);
    printf("Models available at %s:\n", host);
    for (size_t i = 0; i < model_count; i++) {
        printf("    %s\n", model_names[i]);
    }
    result = 0;
term:
    /* model_names points into response's strings, so free response last. */
    free(model_names);
    json_object_put(response);
    free(endpoint);
    anthropic_exit();
    debug_return result;
}

static int query(json_object *options) {
    debug_enter();
    json_object *messages = NULL;
    json_object *tools = NULL;
    json_object *json_obj = NULL;
    query_state_t state = { 0 };
    output_t output;
    sse_parser_t parser;
    char *response_text = NULL;
    const char *prompt_str = NULL;
    const char *host = default_host;
    const char *model = default_model;
    char *endpoint = NULL;
    int result = 1;
    const int max_tool_rounds = api_get_max_tool_rounds(options);
    int tool_rounds = 0;
    output_init(&output, options);
    sse_init(&parser, NULL, NULL, NULL);
    state.output = &output;
    if (anthropic_init()) {
        goto term;
    }
    if ((messages = query_get_history()) == NULL) {
        goto term;
    }
    if (json_object_object_get_ex(options, SETTING_KEY_AI_HOST, &json_obj)) {
        host = json_object_get_string(json_obj);
    }
    if (json_object_object_get_ex(options, SETTING_KEY_AI_MODEL, &json_obj)) {
        model = json_object_get_string(json_obj);
    }
    if ((endpoint = get_endpoint(host, api_query_endpoint)) == NULL) {
        goto term;
    }
    if (json_object_object_get_ex(options, SETTING_KEY_PROMPT, &json_obj) && json_obj != NULL) {
        prompt_str = json_object_get_string(json_obj);
        json_object *user_obj = json_object_new_object();
        json_object_object_add(user_obj, "role", json_object_new_string("user"));
        json_object_object_add(user_obj, "content", json_object_new_string(prompt_str));
        json_object_array_add(messages, user_obj);
    }
    tools = get_tools(options);
    while (1) {
        json_object *query_obj = json_object_new_object();
        state.content = json_object_new_array();
        if (query_obj == NULL || state.content == NULL) {
            json_object_put(query_obj);
            fprintf(stderr, "Error creating new JSON object\n");
            goto term;
        }
        state.stop_reason[0] = '\0';
        state.done = false;
        json_object_object_add(query_obj, "model", json_object_new_string(model));
        json_object_object_add(query_obj, "max_tokens", json_object_new_int(max_tokens));
        json_object_object_add(query_obj, "stream", json_object_new_boolean(true));
        if (json_object_object_get_ex(options, SETTING_KEY_SYSTEM_PROMPT, &json_obj) && json_obj != NULL && json_object_get_string_len(json_obj) > 0) {
            json_object_object_add(query_obj, "system", json_object_get(json_obj));
        }
        json_object_object_add(query_obj, "messages", json_object_get(messages));
        if (tools != NULL) {
            json_object_object_add(query_obj, "tools", json_object_get(tools));
        }
        if (setup_request(query_obj, endpoint)) {
            json_object_put(query_obj);
            goto term;
        }
        sse_free(&parser);
        sse_init(&parser, curl, query_event, &state);
        int r = sse_perform(&parser);
        /* query_obj owns the buffer curl posted from, so free it only after the request is done. */
        json_object_put(query_obj);
        if (r != 0) {
            goto term;
        }
        if (!state.done) {
            output_end_line();
        fprintf(stderr, "Error: the response from %s ended before it was complete\n", host);
            goto term;
        }
        if (strcmp(state.stop_reason, "tool_use") == 0) {
            if (tool_rounds >= max_tool_rounds) {
                output_end_line();
                fprintf(stderr, "Error: the model asked for more than %d rounds of tool calls; set a higher limit with tlc=\n", max_tool_rounds);
                goto term;
            }
            tool_rounds++;
            /* The assistant's turn, including its tool_use blocks, goes back to the model followed by the results. */
            json_object *tool_results = use_tools(state.content);
            if (tool_results == NULL) {
                goto term;
            }
            json_object *assistant_obj = json_object_new_object();
            json_object_object_add(assistant_obj, "role", json_object_new_string("assistant"));
            json_object_object_add(assistant_obj, "content", json_object_get(state.content));
            json_object_array_add(messages, assistant_obj);
            json_object *user_obj = json_object_new_object();
            json_object_object_add(user_obj, "role", json_object_new_string("user"));
            json_object_object_add(user_obj, "content", tool_results);
            json_object_array_add(messages, user_obj);
            json_object_put(state.content);
            state.content = NULL;
            output_next_turn(&output);
            continue;
        }
        if (strcmp(state.stop_reason, "max_tokens") == 0) {
            fprintf(stderr, "Warning: the response was cut off at %d tokens\n", max_tokens);
        } else if (strcmp(state.stop_reason, "refusal") == 0) {
            fprintf(stderr, "Warning: the model declined to respond\n");
        }
        break;
    }
    if ((response_text = output_finish(&output)) == NULL) {
        goto term;
    }
    context_add_history(prompt_str, response_text, time(NULL));
    context_update();
    result = 0;
term:
    free(response_text);
    json_object_put(state.content);
    json_object_put(tools);
    json_object_put(messages);
    sse_free(&parser);
    output_free(&output);
    free(endpoint);
    anthropic_exit();
    debug_return result;
}

/**
 * @brief Append text to a string field of an object, creating the field if needed.
 * @return 0 on success, 1 on failure.
 */
static int append_field(json_object *obj, const char *key, const char *s) {
    json_object *field = NULL;
    if (!json_object_object_get_ex(obj, key, &field) || !json_object_is_type(field, json_type_string)) {
        json_object_object_add(obj, key, json_object_new_string(s));
        return 0;
    }
    size_t old_len = (size_t)json_object_get_string_len(field);
    size_t len = strlen(s);
    char *n = malloc(old_len + len + 1);
    if (n == NULL) {
        fprintf(stderr, "Error allocating memory for API response\n");
        return 1;
    }
    memcpy(n, json_object_get_string(field), old_len);
    memcpy(n + old_len, s, len + 1);
    int result = json_object_set_string(field, n) ? 0 : 1;
    free(n);
    return result;
}

/**
 * @brief Handle one streamed event: print text as it arrives, and put the content blocks back together so a tool_use turn can be sent back to the model.
 */
static int query_event(const char *event, const char *data, void *user_data) {
    query_state_t *state = (query_state_t *)user_data;
    json_object *obj = NULL;
    json_object *index_obj = NULL;
    json_object *value = NULL;
    json_object *block = NULL;
    int result = 1;
    if (strcmp(event, "ping") == 0) {
        return 0;
    }
    obj = json_tokener_parse(data);
    if (!json_object_is_type(obj, json_type_object)) {
        fprintf(stderr, "Error parsing streamed response: %s\n", data);
        goto term;
    }
    if (strcmp(event, "error") == 0) {
        if (!sse_print_error(data)) {
            output_end_line();
            fprintf(stderr, "API error: %s\n", data);
        }
        goto term;
    }
    if (strcmp(event, "message_stop") == 0) {
        state->done = true;
    } else if (strcmp(event, "message_delta") == 0) {
        json_object *delta = NULL;
        if (json_object_object_get_ex(obj, "delta", &delta) && json_object_object_get_ex(delta, "stop_reason", &value) && value != NULL) {
            snprintf(state->stop_reason, sizeof(state->stop_reason), "%s", json_object_get_string(value));
        }
    } else if (strncmp(event, "content_block_", 14) == 0) {
        if (!json_object_object_get_ex(obj, "index", &index_obj) || json_object_get_int(index_obj) < 0) {
            fprintf(stderr, "Error getting content block index: %s\n", data);
            goto term;
        }
        size_t index = (size_t)json_object_get_int(index_obj);
        if (strcmp(event, "content_block_start") == 0) {
            if (!json_object_object_get_ex(obj, "content_block", &block) || !json_object_is_type(block, json_type_object)) {
                fprintf(stderr, "Error getting content block: %s\n", data);
                goto term;
            }
            /* The block outlives the event, so it gets its own reference. */
            json_object_array_put_idx(state->content, index, json_object_get(block));
            if (json_object_object_get_ex(block, "type", &value) && strcmp(json_object_get_string(value), "text") == 0 && json_object_object_get_ex(block, "text", &value) && output_text(state->output, json_object_get_string(value))) {
                goto term;
            }
        } else if ((block = json_object_array_get_idx(state->content, index)) == NULL) {
            fprintf(stderr, "Error: content block %zu was never started\n", index);
            goto term;
        } else if (strcmp(event, "content_block_delta") == 0) {
            json_object *delta = NULL;
            json_object *type = NULL;
            if (!json_object_object_get_ex(obj, "delta", &delta) || !json_object_object_get_ex(delta, "type", &type)) {
                fprintf(stderr, "Error getting content block delta: %s\n", data);
                goto term;
            }
            const char *t = json_object_get_string(type);
            if (strcmp(t, "text_delta") == 0 && json_object_object_get_ex(delta, "text", &value)) {
                if (append_field(block, "text", json_object_get_string(value)) || output_text(state->output, json_object_get_string(value))) {
                    goto term;
                }
            } else if (strcmp(t, "input_json_delta") == 0 && json_object_object_get_ex(delta, "partial_json", &value)) {
                /* The tool input arrives as pieces of JSON text, kept on the block until it ends. */
                if (append_field(block, partial_input_key, json_object_get_string(value))) {
                    goto term;
                }
            } else if (strcmp(t, "thinking_delta") == 0 && json_object_object_get_ex(delta, "thinking", &value)) {
                if (append_field(block, "thinking", json_object_get_string(value))) {
                    goto term;
                }
            } else if (strcmp(t, "signature_delta") == 0 && json_object_object_get_ex(delta, "signature", &value)) {
                if (append_field(block, "signature", json_object_get_string(value))) {
                    goto term;
                }
            }
        } else if (strcmp(event, "content_block_stop") == 0) {
            json_object *type = NULL;
            json_object *partial = NULL;
            bool has_partial = json_object_object_get_ex(block, partial_input_key, &partial);
            if (has_partial || (json_object_object_get_ex(block, "type", &type) && strcmp(json_object_get_string(type), "tool_use") == 0)) {
                const char *s = has_partial ? json_object_get_string(partial) : "";
                /* A tool with no parameters sends no input at all. */
                json_object *input = s[0] != '\0' ? json_tokener_parse(s) : json_object_new_object();
                if (!json_object_is_type(input, json_type_object)) {
                    json_object_put(input);
                    fprintf(stderr, "Error parsing tool input: %s\n", s);
                    goto term;
                }
                json_object_object_add(block, "input", input);
                json_object_object_del(block, partial_input_key);
            }
        }
    }
    /* message_start and unknown events need nothing. */
    result = 0;
term:
    json_object_put(obj);
    return result;
}

/**
 * @brief Build the message list from the conversation history in the context. The system prompt is sent separately.
 * @return New array of messages, or NULL on error.
 */
static json_object *query_get_history(void) {
    debug_enter();
    json_object *history_obj = json_object_new_array();
    if (history_obj == NULL) {
        fprintf(stderr, "Error creating new JSON object\n");
        debug_return NULL;
    }
    json_object *context_history_obj = context_get_history();
    if (context_history_obj == NULL) {
        debug_return history_obj;
    }
    for (size_t i = 0, n = json_object_array_length(context_history_obj); i < n; i++) {
        json_object *entry = json_object_array_get_idx(context_history_obj, i);
        if (entry == NULL) {
            continue;
        }
        const char *prompt_str = context_get_history_prompt(entry);
        const char *response_str = context_get_history_response(entry);
        /* Anthropic rejects empty messages, so skip any that were saved empty. */
        if (prompt_str != NULL && prompt_str[0] != '\0') {
            json_object *new_entry = json_object_new_object();
            json_object_object_add(new_entry, "role", json_object_new_string("user"));
            json_object_object_add(new_entry, "content", json_object_new_string(prompt_str));
            json_object_array_add(history_obj, new_entry);
        }
        if (response_str != NULL && response_str[0] != '\0') {
            json_object *new_entry = json_object_new_object();
            json_object_object_add(new_entry, "role", json_object_new_string("assistant"));
            json_object_object_add(new_entry, "content", json_object_new_string(response_str));
            json_object_array_add(history_obj, new_entry);
        }
    }
    debug_return history_obj;
}

static int string_compare(const void *a, const void *b) {
    debug_enter();
    debug_return strcmp(*(char **)a, *(char **)b);
}

/**
 * @brief Run the tool_use blocks in a response.
 * @param content The response's content array.
 * @return New array of tool_result blocks, or NULL on error.
 */
static json_object *use_tools(json_object *content) {
    debug_enter();
    json_object *results = json_object_new_array();
    if (results == NULL) {
        fprintf(stderr, "Error creating new JSON object\n");
        debug_return NULL;
    }
    for (size_t i = 0, n = json_object_array_length(content); i < n; i++) {
        json_object *block = json_object_array_get_idx(content, i);
        json_object *type = NULL;
        json_object *id = NULL;
        json_object *name = NULL;
        json_object *input = NULL;
        if (!json_object_object_get_ex(block, "type", &type) || strcmp(json_object_get_string(type), "tool_use") != 0) {
            continue;
        }
        if (!json_object_object_get_ex(block, "id", &id) || !json_object_object_get_ex(block, "name", &name)) {
            fprintf(stderr, "Error getting tool call id or name\n");
            goto fail;
        }
        json_object_object_get_ex(block, "input", &input);
        debug("Received tool call: %s\n", json_object_to_json_string_ext(block, JSON_C_TO_STRING_PLAIN));
        char *output = function_invoke(json_object_get_string(name), input);
        if (output == NULL) {
            fprintf(stderr, "Tool function returned a NULL result\n");
            goto fail;
        }
        json_object *result = json_object_new_object();
        json_object_object_add(result, "type", json_object_new_string("tool_result"));
        json_object_object_add(result, "tool_use_id", json_object_get(id));
        json_object_object_add(result, "content", json_object_new_string(output));
        free(output);
        json_object_array_add(results, result);
    }
    debug_return results;
fail:
    json_object_put(results);
    debug_return NULL;
}

static size_t write_callback(void *contents, size_t size, size_t nmemb, void *user_data) {
    response_buffer_t *buffer = (response_buffer_t *)user_data;
    size_t len = size * nmemb;
    char *data = realloc(buffer->data, buffer->len + len + 1);
    if (data == NULL) {
        fprintf(stderr, "Error allocating memory for API response\n");
        return 0;
    }
    memcpy(data + buffer->len, contents, len);
    buffer->data = data;
    buffer->len += len;
    buffer->data[buffer->len] = '\0';
    return len;
}
