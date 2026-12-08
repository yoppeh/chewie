/**
 * @file google.c
 * @author Warren Mann (warren@nonvol.io)
 * @brief Interface to Google Gemini API.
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
#include "context.h"
#include "file.h"
#include "function.h"
#include "google.h"
#include "option.h"
#include "output.h"
#include "setting.h"
#include "sse.h"

#define SETTING_KEY_EMBEDDING_MODEL    "embedding_model"

static const char default_host[] = "https://generativelanguage.googleapis.com";
static const char api_models_endpoint[] = "/v1beta/models";
static const char api_query_method[] = ":streamGenerateContent?alt=sse";
static const char api_get_embeddings_method[] = ":embedContent";
static const char api_listmodels_query[] = "?pageSize=1000";
static const char default_model[] = "gemini-3.5-flash";
static const char default_embedding_model[] = "gemini-embedding-001";
static const char auth_prefix[] = "x-goog-api-key: ";
static const char model_prefix[] = "models/";
static const char ai_provider[] = "google";

/** @brief Growable buffer that collects a response body as curl delivers it. */
typedef struct response_buffer_t {
    char *data;
    size_t len;
} response_buffer_t;

/** @brief What query_event() collects from a streamed response. */
typedef struct query_state_t {
    output_t *output;           // Where the response text goes.
    json_object *parts;         // The model's parts, as they arrived.
    char finish_reason[32];     // Why the model stopped, empty until the last chunk.
    char block_reason[64];      // Why the prompt was blocked, empty if it wasn't.
} query_state_t;

static CURL *curl = NULL;
static struct curl_slist *curl_headers = NULL;

static action_t **get_actions(void);
static const char *get_api_name(void);
static const char *get_default_host(void);
static const char *get_default_model(void);
static int get_embeddings(json_object *settings);
static option_t **get_options(void);
static char *get_model_endpoint(const char *host, const char *model, const char *method);
static json_object *get_tools(json_object *options);
static void google_exit(void);
static int google_init(void);
static bool has_function_calls(json_object *parts);
static json_object *new_text_content(const char *role, const char *text);
static int option_emd_validate(option_t *option, json_object *actions_obj, json_object *settings_obj);
static json_object *perform_request(json_object *body, const char *endpoint);
static int print_model_list(json_object *options);
static int query(json_object *options);
static int query_event(const char *event, const char *data, void *user_data);
static json_object *query_get_history(void);
static int setup_request(json_object *body, const char *endpoint);
static int set_missing_emd(option_t *option, json_object *actions_obj, json_object *settings_obj);
static int string_compare(const void *a, const void *b);
static json_object *use_tools(json_object *parts);
static size_t write_callback(void *contents, size_t size, size_t nmemb, void *user_data);

static api_interface_t google_api_interface = {
    .get_actions = get_actions,
    .get_options = get_options,
    .get_default_host = get_default_host,
    .get_default_model = get_default_model,
    .get_embeddings = get_embeddings,
    .get_api_name = get_api_name,
    .print_model_list = print_model_list,
    .query = query
};

static option_t option_emd = {
    .name = "emd",
    .description = "Set the language model for embeddings.",
    .arg_type = option_arg_required,
    .value = NULL,
    .validate = option_emd_validate,
    .set_missing = set_missing_emd,
    .api = ai_provider
};

static option_t *options[] = {
    &option_emd,
    NULL
};

const api_interface_t *google_get_aip_interface(void) {
    debug_enter();
    debug_return &google_api_interface;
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
    const char *s = getenv("GOOGLE_HOST");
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
    json_object *json_obj = NULL;
    json_object *query_obj = NULL;
    json_object *response = NULL;
    json_object *embedding = NULL;
    json_object *values = NULL;
    const char *host = default_host;
    const char *model = default_embedding_model;
    char *endpoint = NULL;
    int result = 1;
    if (google_init()) {
        goto term;
    }
    if (json_object_object_get_ex(settings, SETTING_KEY_AI_HOST, &json_obj)) {
        host = json_object_get_string(json_obj);
    }
    if (json_object_object_get_ex(settings, SETTING_KEY_EMBEDDING_MODEL, &json_obj) && json_obj != NULL) {
        model = json_object_get_string(json_obj);
    }
    if (!json_object_object_get_ex(settings, SETTING_KEY_PROMPT, &json_obj) || json_obj == NULL) {
        fprintf(stderr, "No input given for embeddings\n");
        goto term;
    }
    if ((endpoint = get_model_endpoint(host, model, api_get_embeddings_method)) == NULL) {
        goto term;
    }
    query_obj = json_object_new_object();
    if (query_obj == NULL) {
        fprintf(stderr, "Error creating new JSON object\n");
        goto term;
    }
    json_object_object_add(query_obj, "content", new_text_content(NULL, json_object_get_string(json_obj)));
    if ((response = perform_request(query_obj, endpoint)) == NULL) {
        goto term;
    }
    if (!json_object_object_get_ex(response, "embedding", &embedding) || !json_object_object_get_ex(embedding, "values", &values) || !json_object_is_type(values, json_type_array)) {
        fprintf(stderr, "Error getting embeddings from response\n");
        goto term;
    }
    for (size_t i = 0, n = json_object_array_length(values); i < n; i++) {
        printf("%s\n", json_object_to_json_string_ext(json_object_array_get_idx(values, i), JSON_C_TO_STRING_PLAIN));
    }
    result = 0;
term:
    json_object_put(response);
    json_object_put(query_obj);
    free(endpoint);
    google_exit();
    debug_return result;
}

/**
 * @brief Build the URL for a method on a model, e.g. https://host/v1beta/models/gemini-3.5-flash:generateContent.
 * @return Newly allocated URL, or NULL on error.
 */
static char *get_model_endpoint(const char *host, const char *model, const char *method) {
    debug_enter();
    /* Model names from the model list start with "models/"; accept them either way. */
    if (strncmp(model, model_prefix, sizeof(model_prefix) - 1) == 0) {
        model += sizeof(model_prefix) - 1;
    }
    size_t endpoint_size = strlen(host) + strlen(api_models_endpoint) + 1 + strlen(model) + strlen(method) + 1;
    char *endpoint = malloc(endpoint_size);
    if (endpoint == NULL) {
        fprintf(stderr, "Error allocating memory for API endpoint\n");
        debug_return NULL;
    }
    snprintf(endpoint, endpoint_size, "%s%s/%s%s", host, api_models_endpoint, model, method);
    debug_return endpoint;
}

static option_t **get_options(void) {
    debug_enter();
    debug_return options;
}

/**
 * @brief Convert the tool definitions in the settings (OpenAI's format) to Gemini's format.
 * @return New tools array holding one functionDeclarations object, NULL if there are none or on error.
 */
static json_object *get_tools(json_object *options) {
    debug_enter();
    json_object *tools = NULL;
    if (!json_object_object_get_ex(options, SETTING_KEY_TOOLS, &tools) || !json_object_is_type(tools, json_type_array)) {
        debug_return NULL;
    }
    json_object *declarations = json_object_new_array();
    if (declarations == NULL) {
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
        json_object *declaration = json_object_new_object();
        if (json_object_object_get_ex(function, "name", &value)) {
            json_object_object_add(declaration, "name", json_object_get(value));
        }
        if (json_object_object_get_ex(function, "description", &value)) {
            json_object_object_add(declaration, "description", json_object_get(value));
        }
        if (json_object_object_get_ex(function, "parameters", &value) && value != NULL) {
            json_object_object_add(declaration, "parameters", json_object_get(value));
        }
        json_object_array_add(declarations, declaration);
    }
    json_object *tool_obj = json_object_new_object();
    json_object_object_add(tool_obj, "functionDeclarations", declarations);
    json_object *result = json_object_new_array();
    json_object_array_add(result, tool_obj);
    debug_return result;
}

static void google_exit(void) {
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

static int google_init(void) {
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

/**
 * @brief Check whether the model's parts ask for any functions to be called.
 */
static bool has_function_calls(json_object *parts) {
    debug_enter();
    for (size_t i = 0, n = json_object_array_length(parts); i < n; i++) {
        if (json_object_object_get_ex(json_object_array_get_idx(parts, i), "functionCall", NULL)) {
            debug_return true;
        }
    }
    debug_return false;
}

/**
 * @brief Create a Content object holding a single text part.
 * @param role "user", "model", or NULL for none.
 */
static json_object *new_text_content(const char *role, const char *text) {
    debug_enter();
    json_object *content = json_object_new_object();
    json_object *parts = json_object_new_array();
    json_object *part = json_object_new_object();
    json_object_object_add(part, "text", json_object_new_string(text));
    json_object_array_add(parts, part);
    if (role != NULL) {
        json_object_object_add(content, "role", json_object_new_string(role));
    }
    json_object_object_add(content, "parts", parts);
    debug_return content;
}

static int option_emd_validate(option_t *option, json_object *actions_obj, json_object *settings_obj) {
    (void)actions_obj;
    debug_enter();
    /* The provider may not be known yet (it can come later on the command line or from the context), so only reject a provider that is explicitly something else. */
    json_object *api_object = NULL;
    if (json_object_object_get_ex(settings_obj, SETTING_KEY_AI_PROVIDER, &api_object) && api_object != NULL && strcmp(json_object_get_string(api_object), ai_provider) != 0) {
        fprintf(stderr, "Error: AI provider is not %s\n", ai_provider);
        debug_return 1;
    }
    /* The context isn't loaded while options are parsed; set_missing_emd() saves this to the context. */
    json_object_object_add(settings_obj, SETTING_KEY_EMBEDDING_MODEL, json_object_new_string(option->value));
    debug_return 0;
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
    const char *token = getenv("GEMINI_API_KEY");
    if (token == NULL) {
        token = getenv("GOOGLE_API_KEY");
    }
    if (token == NULL) {
        fprintf(stderr, "Error: GEMINI_API_KEY is not set\n");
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
    if (body != NULL) {
        const char *s = json_object_to_json_string_ext(body, JSON_C_TO_STRING_PLAIN);
        debug("google request: %s\n", s);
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
    debug("google response: %.*s\n", (int)buffer.len, buffer.data != NULL ? buffer.data : "");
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
    json_object *models = NULL;
    const char **model_names = NULL;
    const char *host = default_host;
    char *endpoint = NULL;
    int result = 1;
    if (google_init()) {
        goto term;
    }
    if (json_object_object_get_ex(options, SETTING_KEY_AI_HOST, &field_obj)) {
        host = json_object_get_string(field_obj);
    }
    size_t endpoint_size = strlen(host) + strlen(api_models_endpoint) + strlen(api_listmodels_query) + 1;
    if ((endpoint = malloc(endpoint_size)) == NULL) {
        fprintf(stderr, "Error allocating memory for API endpoint\n");
        goto term;
    }
    snprintf(endpoint, endpoint_size, "%s%s%s", host, api_models_endpoint, api_listmodels_query);
    if ((response = perform_request(NULL, endpoint)) == NULL) {
        goto term;
    }
    if (!json_object_object_get_ex(response, "models", &models) || !json_object_is_type(models, json_type_array)) {
        fprintf(stderr, "Error getting models from response\n");
        goto term;
    }
    size_t model_count = json_object_array_length(models);
    model_names = malloc((model_count + 1) * sizeof(char *));
    if (model_names == NULL) {
        fprintf(stderr, "Error allocating memory for model names\n");
        goto term;
    }
    for (size_t i = 0; i < model_count; i++) {
        json_object *name = NULL;
        if (!json_object_object_get_ex(json_object_array_get_idx(models, i), "name", &name) || json_object_get_string(name) == NULL) {
            fprintf(stderr, "Error getting model name from response\n");
            goto term;
        }
        const char *s = json_object_get_string(name);
        if (strncmp(s, model_prefix, sizeof(model_prefix) - 1) == 0) {
            s += sizeof(model_prefix) - 1;
        }
        model_names[i] = s;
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
    google_exit();
    debug_return result;
}

static int query(json_object *options) {
    debug_enter();
    json_object *contents = NULL;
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
    if (google_init()) {
        goto term;
    }
    if ((contents = query_get_history()) == NULL) {
        goto term;
    }
    if (json_object_object_get_ex(options, SETTING_KEY_AI_HOST, &json_obj)) {
        host = json_object_get_string(json_obj);
    }
    if (json_object_object_get_ex(options, SETTING_KEY_AI_MODEL, &json_obj)) {
        model = json_object_get_string(json_obj);
    }
    if ((endpoint = get_model_endpoint(host, model, api_query_method)) == NULL) {
        goto term;
    }
    if (json_object_object_get_ex(options, SETTING_KEY_PROMPT, &json_obj) && json_obj != NULL) {
        prompt_str = json_object_get_string(json_obj);
        json_object_array_add(contents, new_text_content("user", prompt_str));
    }
    tools = get_tools(options);
    while (1) {
        json_object *query_obj = json_object_new_object();
        state.parts = json_object_new_array();
        if (query_obj == NULL || state.parts == NULL) {
            json_object_put(query_obj);
            fprintf(stderr, "Error creating new JSON object\n");
            goto term;
        }
        state.finish_reason[0] = '\0';
        state.block_reason[0] = '\0';
        if (json_object_object_get_ex(options, SETTING_KEY_SYSTEM_PROMPT, &json_obj) && json_obj != NULL && json_object_get_string_len(json_obj) > 0) {
            json_object_object_add(query_obj, "systemInstruction", new_text_content(NULL, json_object_get_string(json_obj)));
        }
        json_object_object_add(query_obj, "contents", json_object_get(contents));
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
        if (state.block_reason[0] != '\0') {
            fprintf(stderr, "Error: the prompt was blocked: %s\n", state.block_reason);
            goto term;
        }
        /* The last chunk carries the finish reason; without it the response was cut short. */
        if (state.finish_reason[0] == '\0') {
            output_end_line();
        fprintf(stderr, "Error: the response from %s ended before it was complete\n", host);
            goto term;
        }
        if (has_function_calls(state.parts)) {
            if (tool_rounds >= max_tool_rounds) {
                output_end_line();
                fprintf(stderr, "Error: the model asked for more than %d rounds of tool calls; set a higher limit with tlc=\n", max_tool_rounds);
                goto term;
            }
            tool_rounds++;
        }
        json_object *function_responses = use_tools(state.parts);
        if (function_responses == NULL) {
            goto term;
        }
        if (json_object_array_length(function_responses) > 0) {
            /* The model's turn goes back unchanged (it may carry thought signatures), followed by the function results. */
            json_object *model_obj = json_object_new_object();
            json_object_object_add(model_obj, "role", json_object_new_string("model"));
            json_object_object_add(model_obj, "parts", state.parts);
            state.parts = NULL;
            json_object_array_add(contents, model_obj);
            json_object *user_obj = json_object_new_object();
            json_object_object_add(user_obj, "role", json_object_new_string("user"));
            json_object_object_add(user_obj, "parts", function_responses);
            json_object_array_add(contents, user_obj);
            output_next_turn(&output);
            continue;
        }
        json_object_put(function_responses);
        if (strcmp(state.finish_reason, "MAX_TOKENS") == 0) {
            fprintf(stderr, "Warning: the response was cut off at the maximum number of tokens\n");
        } else if (strcmp(state.finish_reason, "STOP") != 0) {
            fprintf(stderr, "Warning: the response ended early: %s\n", state.finish_reason);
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
    json_object_put(state.parts);
    json_object_put(tools);
    json_object_put(contents);
    sse_free(&parser);
    output_free(&output);
    free(endpoint);
    google_exit();
    debug_return result;
}

/**
 * @brief Handle one streamed chunk: print its text and collect its parts and finish reason.
 */
static int query_event(const char *event, const char *data, void *user_data) {
    (void)event;
    query_state_t *state = (query_state_t *)user_data;
    json_object *chunk = NULL;
    json_object *value = NULL;
    json_object *candidates = NULL;
    json_object *candidate = NULL;
    json_object *content = NULL;
    json_object *parts = NULL;
    int result = 1;
    chunk = json_tokener_parse(data);
    if (!json_object_is_type(chunk, json_type_object)) {
        fprintf(stderr, "Error parsing streamed response: %s\n", data);
        goto term;
    }
    if (json_object_object_get_ex(chunk, "error", &value) && value != NULL) {
        sse_print_error(data);
        goto term;
    }
    if (json_object_object_get_ex(chunk, "promptFeedback", &value) && json_object_object_get_ex(value, "blockReason", &value) && value != NULL) {
        snprintf(state->block_reason, sizeof(state->block_reason), "%s", json_object_get_string(value));
    }
    if (!json_object_object_get_ex(chunk, "candidates", &candidates) || (candidate = json_object_array_get_idx(candidates, 0)) == NULL) {
        result = 0;
        goto term;
    }
    if (json_object_object_get_ex(candidate, "content", &content) && json_object_object_get_ex(content, "parts", &parts) && json_object_is_type(parts, json_type_array)) {
        for (size_t i = 0, n = json_object_array_length(parts); i < n; i++) {
            json_object *part = json_object_array_get_idx(parts, i);
            json_object *text = NULL;
            json_object *thought = NULL;
            /* Parts are kept as they arrived, so the model's turn can be sent back with its thought signatures. */
            json_object_array_add(state->parts, json_object_get(part));
            if (json_object_object_get_ex(part, "thought", &thought) && json_object_get_boolean(thought)) {
                continue;
            }
            if (json_object_object_get_ex(part, "text", &text) && output_text(state->output, json_object_get_string(text))) {
                goto term;
            }
        }
    }
    if (json_object_object_get_ex(candidate, "finishReason", &value) && value != NULL) {
        snprintf(state->finish_reason, sizeof(state->finish_reason), "%s", json_object_get_string(value));
    }
    result = 0;
term:
    json_object_put(chunk);
    return result;
}

/**
 * @brief Build the contents list from the conversation history in the context. The system prompt is sent separately.
 * @return New array of contents, or NULL on error.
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
        if (prompt_str != NULL && prompt_str[0] != '\0') {
            json_object_array_add(history_obj, new_text_content("user", prompt_str));
        }
        if (response_str != NULL && response_str[0] != '\0') {
            json_object_array_add(history_obj, new_text_content("model", response_str));
        }
    }
    debug_return history_obj;
}

static int set_missing_emd(option_t *option, json_object *actions_obj, json_object *settings_obj) {
    (void)option;
    (void)actions_obj;
    debug_enter();
    json_object *value = NULL;
    json_object *google_obj = context_get(ai_provider);
    const char *m = NULL;
    if (json_object_object_get_ex(settings_obj, SETTING_KEY_EMBEDDING_MODEL, &value) && value != NULL) {
        m = json_object_get_string(value);
    } else {
        if (google_obj != NULL && json_object_object_get_ex(google_obj, SETTING_KEY_EMBEDDING_MODEL, &value) && value != NULL) {
            m = json_object_get_string(value);
        }
        if (m == NULL) {
            m = default_embedding_model;
        }
        json_object_object_add(settings_obj, SETTING_KEY_EMBEDDING_MODEL, json_object_new_string(m));
    }
    debug("google embedding model is %s\n", m);
    if (google_obj != NULL) {
        /* google_obj belongs to the context, so updating it in place is enough. json_object_new_string() copies m before the old value (which m may point into) is released. */
        json_object_object_add(google_obj, SETTING_KEY_EMBEDDING_MODEL, json_object_new_string(m));
    } else {
        google_obj = json_object_new_object();
        if (google_obj == NULL) {
            fprintf(stderr, "Error creating new JSON object\n");
            debug_return 1;
        }
        json_object_object_add(google_obj, SETTING_KEY_EMBEDDING_MODEL, json_object_new_string(m));
        /* context_set() takes its own reference. */
        context_set(ai_provider, google_obj);
        json_object_put(google_obj);
    }
    debug_return 0;
}

static int string_compare(const void *a, const void *b) {
    debug_enter();
    debug_return strcmp(*(char **)a, *(char **)b);
}

/**
 * @brief Run the functionCall parts in a response.
 * @param parts The response content's parts array.
 * @return New array of functionResponse parts (empty if there were no calls), or NULL on error.
 */
static json_object *use_tools(json_object *parts) {
    debug_enter();
    json_object *results = json_object_new_array();
    if (results == NULL) {
        fprintf(stderr, "Error creating new JSON object\n");
        debug_return NULL;
    }
    for (size_t i = 0, n = json_object_array_length(parts); i < n; i++) {
        json_object *call = NULL;
        json_object *name = NULL;
        json_object *args = NULL;
        json_object *id = NULL;
        if (!json_object_object_get_ex(json_object_array_get_idx(parts, i), "functionCall", &call)) {
            continue;
        }
        if (!json_object_object_get_ex(call, "name", &name) || json_object_get_string(name) == NULL) {
            fprintf(stderr, "Error getting function call name\n");
            goto fail;
        }
        json_object_object_get_ex(call, "args", &args);
        debug("Received function call: %s\n", json_object_to_json_string_ext(call, JSON_C_TO_STRING_PLAIN));
        char *output = function_invoke(json_object_get_string(name), args);
        if (output == NULL) {
            fprintf(stderr, "Tool function returned a NULL result\n");
            goto fail;
        }
        json_object *response = json_object_new_object();
        json_object_object_add(response, "result", json_object_new_string(output));
        free(output);
        json_object *function_response = json_object_new_object();
        if (json_object_object_get_ex(call, "id", &id)) {
            json_object_object_add(function_response, "id", json_object_get(id));
        }
        json_object_object_add(function_response, "name", json_object_get(name));
        json_object_object_add(function_response, "response", response);
        json_object *part = json_object_new_object();
        json_object_object_add(part, "functionResponse", function_response);
        json_object_array_add(results, part);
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
