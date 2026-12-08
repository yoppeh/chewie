/**
 * @file openai.c
 * @author Warren Mann (warren@nonvol.io)
 * @brief Interface to OpenAI API and the providers that use the same API: x.ai, DeepSeek and OpenRouter.
 * @version 0.1.0
 * @date 2024-04-27
 * @copyright Copyright (c) 2024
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
#include "option.h"
#include "openai.h"
#include "output.h"
#include "setting.h"
#include "sse.h"

#define SETTING_KEY_EMBEDDING_MODEL    "embedding_model"

typedef size_t (*setup_curl_callback_t)(void *, size_t, size_t, void *);

static const char api_query_endpoint[] = "/v1/chat/completions";
static const char api_get_embeddings_endpoint[] = "/v1/embeddings";
static const char api_listmodels_endpoint[] = "/v1/models";
static const char auth_prefix[] = "Authorization: Bearer ";

/** @brief What differs between the providers that use OpenAI's API. */
typedef struct openai_provider_t {
    const char *name;                       // Provider name, as given with aip=.
    const char *default_host;               // Host when neither aih= nor host_env is given; the API paths (/v1/...) are appended to it.
    const char *host_env;                   // Environment variable that overrides default_host.
    const char *key_env;                    // Environment variable holding the API key.
    const char *default_model;              // Model when none is given.
    const char *default_embedding_model;    // Embedding model when none is given, NULL if the provider has no embeddings API.
} openai_provider_t;

static const openai_provider_t openai_provider = {
    .name = "openai",
    .default_host = "https://api.openai.com",
    .host_env = "OPENAI_HOST",
    .key_env = "OPENAI_API_KEY",
    .default_model = "gpt-3.5-turbo",
    .default_embedding_model = "text-embedding-ada-002"
};

static const openai_provider_t xai_provider = {
    .name = "xai",
    .default_host = "https://api.x.ai",
    .host_env = "XAI_HOST",
    .key_env = "XAI_API_KEY",
    .default_model = "grok-4.6",
    .default_embedding_model = NULL
};

static const openai_provider_t deepseek_provider = {
    .name = "deepseek",
    .default_host = "https://api.deepseek.com",
    .host_env = "DEEPSEEK_HOST",
    .key_env = "DEEPSEEK_API_KEY",
    .default_model = "deepseek-v4-flash",
    .default_embedding_model = NULL
};

static const openai_provider_t openrouter_provider = {
    .name = "openrouter",
    .default_host = "https://openrouter.ai/api",
    .host_env = "OPENROUTER_HOST",
    .key_env = "OPENROUTER_API_KEY",
    .default_model = "openrouter/auto",
    .default_embedding_model = "openai/text-embedding-3-small"
};

static const openai_provider_t *all_providers[] = {
    &openai_provider,
    &xai_provider,
    &deepseek_provider,
    &openrouter_provider,
    NULL
};

/** @brief The provider whose query, model list or embeddings request is running. */
static const openai_provider_t *provider = &openai_provider;

static CURL *curl = NULL;

static struct json_tokener *json = NULL;
static struct curl_slist *curl_headers = NULL;
static json_object *messages_obj = NULL;

/** @brief What query_event() collects from a streamed response. */
typedef struct query_state_t {
    output_t *output;           // Where the response text goes.
    json_object *tool_calls;    // Tool calls, put together from their streamed fragments.
    char finish_reason[32];     // Why the model stopped, empty until a chunk says.
    bool done;                  // The "[DONE]" event arrived.
} query_state_t;

static const openai_provider_t *find_provider(const char *name);
static const char *get_access_token(void);
static const char *get_default_host(const openai_provider_t *p);
static action_t **get_actions(void);
static int get_embeddings(json_object *settings);
static size_t get_embeddings_callback(void *contents, size_t size, size_t nmemb, void *user_data);
static char *get_endpoint(const char *host, const char *endpoint);
static void openai_exit(void);
static int openai_init(void);
static int print_model_list(json_object *options);
static size_t print_model_list_callback(void *contents, size_t size, size_t nmemb, void *user_data);
static int query(json_object *options);
static int query_event(const char *event, const char *data, void *user_data);
static int add_tool_call_delta(json_object *tool_calls, json_object *delta);
static int append_string(json_object *str_obj, const char *s);
static json_object *query_get_history(json_object *options);
static void setup_curl(json_object *json_obj, const char *endpoint, setup_curl_callback_t callback, void *user_data);
static int string_compare(const void *a, const void *b);
static int option_emd_validate(option_t *option, json_object *actions_obj, json_object *settings_obj);
static int set_missing_emd(option_t *option, json_object *actions_obj, json_object *settings_obj);
static json_object *use_tool(json_object *tool_calls);

/**
 * @brief Option that sets the embedding model, for a provider with an embeddings API. It shows up as <provider>.emd.
 */
#define OPENAI_EMD_OPTION(id) \
    static option_t id##_option_emd = { \
        .name = "emd", \
        .description = "Set the language model for embeddings.", \
        .arg_type = option_arg_required, \
        .value = NULL, \
        .validate = option_emd_validate, \
        .set_missing = set_missing_emd, \
        .api = #id \
    }; \
    static option_t *id##_options[] = { &id##_option_emd, NULL };

/**
 * @brief Define the API interface for a provider. The interface functions take no provider argument, so each provider gets small wrappers that select it before calling the shared code.
 * @param id The provider's name, which is also the prefix of its id##_provider description.
 * @param options The provider's option list, or NULL.
 */
#define OPENAI_COMPATIBLE_INTERFACE(id, options) \
    static const char *id##_get_api_name(void) { return id##_provider.name; } \
    static const char *id##_get_default_host(void) { return get_default_host(&id##_provider); } \
    static const char *id##_get_default_model(void) { return strdup(id##_provider.default_model); } \
    static option_t **id##_get_options(void) { return options; } \
    static int id##_get_embeddings(json_object *settings) { provider = &id##_provider; return get_embeddings(settings); } \
    static int id##_print_model_list(json_object *settings) { provider = &id##_provider; return print_model_list(settings); } \
    static int id##_query(json_object *settings) { provider = &id##_provider; return query(settings); } \
    static api_interface_t id##_api_interface = { \
        .get_actions = get_actions, \
        .get_options = id##_get_options, \
        .get_default_host = id##_get_default_host, \
        .get_default_model = id##_get_default_model, \
        .get_embeddings = id##_get_embeddings, \
        .get_api_name = id##_get_api_name, \
        .print_model_list = id##_print_model_list, \
        .query = id##_query \
    }; \
    const api_interface_t *id##_get_aip_interface(void) { return &id##_api_interface; }

OPENAI_EMD_OPTION(openai)
OPENAI_EMD_OPTION(openrouter)

OPENAI_COMPATIBLE_INTERFACE(openai, openai_options)
OPENAI_COMPATIBLE_INTERFACE(xai, NULL)
OPENAI_COMPATIBLE_INTERFACE(deepseek, NULL)
OPENAI_COMPATIBLE_INTERFACE(openrouter, openrouter_options)

static const openai_provider_t *find_provider(const char *name) {
    debug_enter();
    for (int i = 0; all_providers[i] != NULL; i++) {
        if (strcmp(all_providers[i]->name, name) == 0) {
            debug_return all_providers[i];
        }
    }
    debug_return NULL;
}

static const char *get_access_token(void) {
    debug_enter();
    debug_return getenv(provider->key_env);
}

static action_t **get_actions(void) {
    debug_enter();
    debug_return NULL;
}

static const char *get_default_host(const openai_provider_t *p) {
    debug_enter();
    char *host = NULL;
    const char *s = getenv(p->host_env);
    if (s != NULL) {
        if (strncmp(s, "http://", sizeof("http://") - 1) != 0 && strncmp(s, "https://", sizeof("https://") - 1) != 0) {
            int l = strlen(s) + sizeof("https://");
            host = malloc(l);
            if (host != NULL) {
                strncpy(host, "https://", l);
                strncat(host, s, l);
            }
        } else {
            host = strdup(s);
        }
    } else {
        host = strdup(p->default_host);
    }
    debug_return host;
}

static int get_embeddings(json_object *settings) {
    debug_enter();
    CURLcode res;
    json_object *query_obj = NULL;
    json_object *json_obj = NULL;
    char *endpoint = NULL;
    const char *host = provider->default_host;
    int result = 1;
    if (provider->default_embedding_model == NULL) {
        fprintf(stderr, "Error: %s doesn't provide an embeddings API\n", provider->name);
        debug_return 1;
    }
    if (openai_init()) {
        goto term;
    }
    if (json_object_object_get_ex(settings, SETTING_KEY_AI_HOST, &json_obj)) {
        host = json_object_get_string(json_obj);
    }
    if ((endpoint = get_endpoint(host, api_get_embeddings_endpoint)) == NULL) {
        goto term;
    }
    query_obj = json_object_new_object();
    if (query_obj == NULL) {
        fprintf(stderr, "Error creating new JSON object\n");
        goto term;
    }
    json_object_object_add(query_obj, "input", json_object_get(json_object_object_get(settings, SETTING_KEY_PROMPT)));
    json_object_object_add(query_obj, "model", json_object_get(json_object_object_get(settings, SETTING_KEY_EMBEDDING_MODEL)));
    setup_curl(query_obj, endpoint, get_embeddings_callback, NULL);
    debug("%s get_embeddings: %s\n", provider->name, json_object_to_json_string_ext(query_obj, JSON_C_TO_STRING_PLAIN));
    res = curl_easy_perform(curl);
    if (res != CURLE_OK) {
        if (res != CURLE_WRITE_ERROR) {
            fprintf(stderr, "API request error: %s\n", curl_easy_strerror(res));
        }
        goto term;
    }
    result = 0;
term:
    /* query_obj owns the buffer curl posted from, so free it only after the request is done. */
    json_object_put(query_obj);
    free(endpoint);
    openai_exit();
    debug_return result;
}

static size_t get_embeddings_callback(void *contents, size_t size, size_t nmemb, void *user_data) {
    (void)user_data;
    debug_enter();
    size_t len = size * nmemb;
    size_t result = 0;
    enum json_tokener_error jerr;
    json_object *json_obj = json_tokener_parse_ex(json, contents, len);
    jerr = json_tokener_get_error(json);
    if (jerr == json_tokener_continue) {
        debug_return len;
    }
    if (jerr != json_tokener_success) {
        fprintf(stderr, "Error parsing JSON response: %s\n", json_tokener_error_desc(jerr));
        debug_return 0;
    }
    if (!json_object_is_type(json_obj, json_type_object)) {
        fprintf(stderr, "Response doesn't appear to be a JSON object\n");
        goto term;
    }
    json_object *error_obj = json_object_object_get(json_obj, "error");
    if (error_obj != NULL) {
        json_object *message_obj = json_object_object_get(error_obj, "message");
        if (message_obj != NULL) {
            fprintf(stderr, "API error: %s\n", json_object_get_string(message_obj));
        } else {
            fprintf(stderr, "Error getting message from response\n");
        }
        goto term;
    }
    json_object *data_obj = json_object_object_get(json_obj, "data");
    if (!json_object_is_type(data_obj, json_type_array)) {
        fprintf(stderr, "Error getting embeddings from response\n");
        goto term;
    }
    for (size_t x = 0, y = json_object_array_length(data_obj); x < y; x++) {
        json_object *embedding_obj = json_object_array_get_idx(data_obj, x);
        const char *object = json_object_get_string(json_object_object_get(embedding_obj, "object"));
        if (object != NULL && strcmp(object, "embedding") == 0) {
            json_object *embedding = json_object_object_get(embedding_obj, "embedding");
            if (!json_object_is_type(embedding, json_type_array)) {
                continue;
            }
            for (size_t i = 0, j = json_object_array_length(embedding); i < j; i++) {
                json_object *v = json_object_array_get_idx(embedding, i);
                printf("%s\n", json_object_to_json_string_ext(v, JSON_C_TO_STRING_PLAIN));
            }
        }
    }
    result = len;
term:
    json_object_put(json_obj);
    debug_return result;
}

static char *get_endpoint(const char *host, const char *api_endpoint) {
    debug_enter();
    char *endpoint = NULL;
    long int endpoint_size = strlen(host) + strlen(api_endpoint) + 1;
    endpoint = malloc(endpoint_size);
    if (endpoint == NULL) {
        fprintf(stderr, "Error allocating memory for API endpoint\n");
        debug_return NULL;
    }
    strncpy(endpoint, host, endpoint_size);
    strncat(endpoint, api_endpoint, endpoint_size);
    debug_return endpoint;
}

static void openai_exit(void) {
    debug_enter();
    if (json != NULL) {
        json_tokener_free(json);
        json = NULL;
    }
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

static int openai_init(void) {
    debug_enter();
    CURLcode res;
    res = curl_global_init(CURL_GLOBAL_DEFAULT);
    if (res != CURLE_OK) {
        fprintf(stderr, "API request error: %s\n", curl_easy_strerror(res));
        debug_return 1;
    }
    curl = curl_easy_init();
    if (curl == NULL) {
        fprintf(stderr, "Error initializing curl\n");
        debug_return 1;
    }
    json = json_tokener_new();
    if (json == NULL) {
        fprintf(stderr, "JSON parser error: couldn't initialize JSON parser\n");
        debug_return 1;
    }
    debug_return 0;
}

static int print_model_list(json_object *options) {
    debug_enter();
    CURLcode res;
    json_object *field_obj = NULL;
    const char *host = provider->default_host;
    char *endpoint = NULL;
    int result = 1;
    if (openai_init()) {
        goto term;
    }
    if (json_object_object_get_ex(options, SETTING_KEY_AI_HOST, &field_obj)) {
        host = json_object_get_string(field_obj);
    }
    if ((endpoint = get_endpoint(host, api_listmodels_endpoint)) == NULL) {
        goto term;
    }
    setup_curl(NULL, endpoint, print_model_list_callback, NULL);
    printf("Models available at %s:\n", host);
    res = curl_easy_perform(curl);
    if (res != CURLE_OK) {
        if (res != CURLE_WRITE_ERROR) {
            fprintf(stderr, "API request error: %s\n", curl_easy_strerror(res));
        }
        goto term;
    }
    result = 0;
term:
    free(endpoint);
    openai_exit();
    debug_return result;
}

static size_t print_model_list_callback(void *contents, size_t size, size_t nmemb, void *user_data) {
    (void)user_data;
    debug_enter();
    size_t len = size * nmemb;
    size_t result = 0;
    const char **model_names = NULL;
    enum json_tokener_error jerr;
    json_object *json_obj = json_tokener_parse_ex(json, contents, len);
    jerr = json_tokener_get_error(json);
    if (jerr == json_tokener_continue) {
        debug_return len;
    }
    if (jerr != json_tokener_success) {
        fprintf(stderr, "Error parsing JSON response: %s\n", json_tokener_error_desc(jerr));
        debug_return 0;
    }
    if (!json_object_is_type(json_obj, json_type_object)) {
        fprintf(stderr, "Response doesn't appear to be a JSON object\n");
        goto term;
    }
    json_object *data_obj = json_object_object_get(json_obj, "data");
    if (!json_object_is_type(data_obj, json_type_array)) {
        fprintf(stderr, "Error getting models from response\n");
        goto term;
    }
    size_t model_count = json_object_array_length(data_obj);
    model_names = malloc((model_count + 1) * sizeof(char *));
    if (model_names == NULL) {
        fprintf(stderr, "Error allocating %zu bytes of memory for model names\n", model_count * sizeof(char *));
        goto term;
    }
    for (size_t i = 0; i < model_count; i++) {
        json_object *model = json_object_array_get_idx(data_obj, i);
        json_object *id = NULL;
        if (json_object_object_get_ex(model, "id", &id) && json_object_get_string(id) != NULL) {
            model_names[i] = json_object_get_string(id);
        } else {
            fprintf(stderr, "Error getting model id from response\n");
            goto term;
        }
    }
    qsort(model_names, model_count, sizeof(char *), string_compare);
    for (size_t i = 0; i < model_count; i++) {
        printf("    %s\n", model_names[i]);
    }
    result = len;
term:
    /* model_names points into json_obj's strings, so free json_obj last. */
    free(model_names);
    json_object_put(json_obj);
    debug_return result;
}

static int query(json_object *options) {
    debug_enter();
    json_object *query_obj = NULL;
    json_object *json_obj = NULL;
    json_object *prompt_obj = NULL;
    json_object *tool_outputs = NULL;
    json_object *user_obj = NULL;
    json_object *tools = NULL;
    query_state_t state = { 0 };
    output_t output;
    sse_parser_t parser;
    char *response = NULL;
    const char *prompt_str = NULL;
    char *endpoint = NULL;
    const char *host = provider->default_host;
    const char *model = provider->default_model;
    int result = 1;
    const int max_tool_rounds = api_get_max_tool_rounds(options);
    int tool_rounds = 0;
    output_init(&output, options);
    sse_init(&parser, NULL, NULL, NULL);
    state.output = &output;
    if (openai_init()) {
        goto term;
    }
    messages_obj = query_get_history(options);
    if (messages_obj == NULL) {
        messages_obj = json_object_new_array();
        if (messages_obj == NULL) {
            fprintf(stderr, "Error creating new JSON object\n");
            goto term;
        }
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
    if (json_object_object_get_ex(options, SETTING_KEY_PROMPT, &prompt_obj) && prompt_obj != NULL) {
        prompt_str = json_object_get_string(prompt_obj);
        user_obj = json_object_new_object();
        if (user_obj == NULL) {
            fprintf(stderr, "Error creating new JSON object\n");
            goto term;
        }
        if (json_object_object_add(user_obj, "role", json_object_new_string("user")) != 0) {
            fprintf(stderr, "Error adding role to JSON object\n");
            goto term;
        }
        if (json_object_object_add(user_obj, "content", json_object_get(prompt_obj)) != 0) {
            fprintf(stderr, "Error adding content to JSON object\n");
            goto term;
        }
        if (json_object_array_add(messages_obj, user_obj) != 0) {
            fprintf(stderr, "Error adding user message to JSON object\n");
            goto term;
        }
        user_obj = NULL; /* now owned by messages_obj */
    }
    while (1) {
        query_obj = json_object_new_object();
        state.tool_calls = json_object_new_array();
        if (query_obj == NULL || state.tool_calls == NULL) {
            fprintf(stderr, "Error creating new JSON object\n");
            goto term;
        }
        state.done = false;
        state.finish_reason[0] = '\0';
        json_object_object_add(query_obj, "model", json_object_new_string(model));
        json_object_object_add(query_obj, "messages", json_object_get(messages_obj));
        json_object_object_add(query_obj, "stream", json_object_new_boolean(true));
        if (json_object_object_get_ex(options, SETTING_KEY_TOOLS, &tools)) {
            if (tools == NULL) {
                fprintf(stderr, "Error getting tools from options\n");
                goto term;
            }
            json_object_object_add(query_obj, "tools", json_object_get(tools));
        }
        setup_curl(query_obj, endpoint, NULL, NULL);
        sse_free(&parser);
        sse_init(&parser, curl, query_event, &state);
        int r = sse_perform(&parser);
        /* query_obj owns the buffer curl posted from, so free it only after the request is done. */
        json_object_put(query_obj);
        query_obj = NULL;
        if (r != 0) {
            goto term;
        }
        /* The stream ends with "data: [DONE]" after a chunk with a finish reason; without either it was cut short. */
        if (!state.done && state.finish_reason[0] == '\0') {
            output_end_line();
        fprintf(stderr, "Error: the response from %s ended before it was complete\n", host);
            goto term;
        }
        if (json_object_array_length(state.tool_calls) > 0) {
            debug("Received tool calls: %s\n", json_object_to_json_string_ext(state.tool_calls, JSON_C_TO_STRING_PLAIN));
            if (tool_rounds >= max_tool_rounds) {
                output_end_line();
                fprintf(stderr, "Error: the model asked for more than %d rounds of tool calls; set a higher limit with tlc=\n", max_tool_rounds);
                goto term;
            }
            tool_rounds++;
            tool_outputs = use_tool(state.tool_calls);
            if (tool_outputs == NULL) {
                goto term;
            }
            /* Record the assistant's tool calls and their outputs so the model sees them in the next request. */
            json_object *new_entry = json_object_new_object();
            if (new_entry == NULL) {
                fprintf(stderr, "Error creating new JSON object\n");
                goto term;
            }
            json_object_object_add(new_entry, "role", json_object_new_string("assistant"));
            json_object_object_add(new_entry, "content", NULL);
            json_object_object_add(new_entry, "tool_calls", json_object_get(state.tool_calls));
            if (json_object_array_add(messages_obj, new_entry) != 0) {
                json_object_put(new_entry);
                fprintf(stderr, "Error adding tool calls to JSON object\n");
                goto term;
            }
            for (size_t i = 0, n = json_object_array_length(tool_outputs); i < n; i++) {
                json_object *tool_output = json_object_array_get_idx(tool_outputs, i);
                if (tool_output != NULL) {
                    json_object_array_add(messages_obj, json_object_get(tool_output));
                }
            }
            json_object_put(tool_outputs);
            tool_outputs = NULL;
            json_object_put(state.tool_calls);
            state.tool_calls = NULL;
            curl_easy_reset(curl);
            output_next_turn(&output);
            continue;
        }
        if (strcmp(state.finish_reason, "length") == 0) {
            fprintf(stderr, "Warning: the response was cut off at the maximum number of tokens\n");
        } else if (strcmp(state.finish_reason, "content_filter") == 0) {
            fprintf(stderr, "Warning: the response was cut off by the content filter\n");
        }
        break;
    }
    if ((response = output_finish(&output)) == NULL) {
        goto term;
    }
    context_add_history(prompt_str, response, time(NULL));
    context_update();
    result = 0;
term:
    json_object_put(query_obj);
    json_object_put(state.tool_calls);
    json_object_put(tool_outputs);
    json_object_put(user_obj);
    json_object_put(messages_obj);
    messages_obj = NULL;
    sse_free(&parser);
    output_free(&output);
    free(response);
    free(endpoint);
    openai_exit();
    debug_return result;
}

/**
 * @brief Append text to a JSON string.
 * @return 0 on success, 1 on failure.
 */
static int append_string(json_object *str_obj, const char *s) {
    size_t old_len = (size_t)json_object_get_string_len(str_obj);
    size_t len = strlen(s);
    char *n = malloc(old_len + len + 1);
    if (n == NULL) {
        fprintf(stderr, "Error allocating memory for tool call\n");
        return 1;
    }
    memcpy(n, json_object_get_string(str_obj), old_len);
    memcpy(n + old_len, s, len + 1);
    int result = json_object_set_string(str_obj, n) ? 0 : 1;
    free(n);
    return result;
}

/**
 * @brief Merge one streamed tool call fragment into the tool calls received so far. The first fragment of a call carries its id and name; the arguments arrive in pieces that are joined.
 * @param tool_calls Array of tool calls, in the form the API expects them back.
 * @param delta The fragment.
 * @return 0 on success, 1 on failure.
 */
static int add_tool_call_delta(json_object *tool_calls, json_object *delta) {
    json_object *index_obj = NULL;
    json_object *call = NULL;
    json_object *field = NULL;
    json_object *function = NULL;
    json_object *value = NULL;
    size_t n = json_object_array_length(tool_calls);
    size_t index = n;
    /* A fragment names the call it belongs to; one without an index is a whole new call. */
    if (json_object_object_get_ex(delta, "index", &index_obj) && index_obj != NULL) {
        int i = json_object_get_int(index_obj);
        if (i < 0 || i > 127) {
            fprintf(stderr, "Error: invalid tool call index %d\n", i);
            return 1;
        }
        index = (size_t)i;
    }
    while (n <= index) {
        json_object *new_call = json_object_new_object();
        json_object *new_function = json_object_new_object();
        if (new_call == NULL || new_function == NULL) {
            json_object_put(new_call);
            json_object_put(new_function);
            fprintf(stderr, "Error creating new JSON object\n");
            return 1;
        }
        json_object_object_add(new_call, "id", json_object_new_string(""));
        json_object_object_add(new_call, "type", json_object_new_string("function"));
        json_object_object_add(new_function, "name", json_object_new_string(""));
        json_object_object_add(new_function, "arguments", json_object_new_string(""));
        json_object_object_add(new_call, "function", new_function);
        json_object_array_add(tool_calls, new_call);
        n++;
    }
    call = json_object_array_get_idx(tool_calls, index);
    if (json_object_object_get_ex(delta, "id", &value) && value != NULL && json_object_get_string_len(value) > 0) {
        json_object_object_get_ex(call, "id", &field);
        json_object_set_string(field, json_object_get_string(value));
    }
    if (json_object_object_get_ex(delta, "type", &value) && value != NULL && json_object_get_string_len(value) > 0) {
        json_object_object_get_ex(call, "type", &field);
        json_object_set_string(field, json_object_get_string(value));
    }
    if (!json_object_object_get_ex(delta, "function", &function) || function == NULL) {
        return 0;
    }
    if (json_object_object_get_ex(function, "name", &value) && value != NULL && json_object_get_string_len(value) > 0) {
        json_object_object_get_ex(json_object_object_get(call, "function"), "name", &field);
        json_object_set_string(field, json_object_get_string(value));
    }
    if (json_object_object_get_ex(function, "arguments", &value) && value != NULL) {
        json_object_object_get_ex(json_object_object_get(call, "function"), "arguments", &field);
        /* Arguments are usually a string of JSON, but some servers send an object. */
        const char *s = json_object_is_type(value, json_type_string) ? json_object_get_string(value) : json_object_to_json_string_ext(value, JSON_C_TO_STRING_PLAIN);
        if (append_string(field, s)) {
            return 1;
        }
    }
    return 0;
}

/**
 * @brief Handle one streamed chunk: print its text and collect its tool calls and finish reason.
 */
static int query_event(const char *event, const char *data, void *user_data) {
    (void)event;
    query_state_t *state = (query_state_t *)user_data;
    json_object *chunk = NULL;
    json_object *choices = NULL;
    json_object *choice = NULL;
    json_object *delta = NULL;
    json_object *value = NULL;
    int result = 1;
    if (strcmp(data, "[DONE]") == 0) {
        state->done = true;
        return 0;
    }
    chunk = json_tokener_parse(data);
    if (!json_object_is_type(chunk, json_type_object)) {
        fprintf(stderr, "Error parsing streamed response: %s\n", data);
        goto term;
    }
    /* OpenRouter reports errors that happen after the stream starts as a chunk with an error field. */
    if (json_object_object_get_ex(chunk, "error", &value) && value != NULL) {
        sse_print_error(data);
        goto term;
    }
    /* A chunk with no choices, such as one carrying only usage, has nothing to show. */
    if (!json_object_object_get_ex(chunk, "choices", &choices) || !json_object_is_type(choices, json_type_array) || (choice = json_object_array_get_idx(choices, 0)) == NULL) {
        result = 0;
        goto term;
    }
    if (json_object_object_get_ex(choice, "delta", &delta) && delta != NULL) {
        if (json_object_object_get_ex(delta, "content", &value) && value != NULL && output_text(state->output, json_object_get_string(value))) {
            goto term;
        }
        if (json_object_object_get_ex(delta, "tool_calls", &value) && json_object_is_type(value, json_type_array)) {
            for (size_t i = 0, n = json_object_array_length(value); i < n; i++) {
                if (add_tool_call_delta(state->tool_calls, json_object_array_get_idx(value, i))) {
                    goto term;
                }
            }
        }
    }
    if (json_object_object_get_ex(choice, "finish_reason", &value) && value != NULL) {
        snprintf(state->finish_reason, sizeof(state->finish_reason), "%s", json_object_get_string(value));
    }
    result = 0;
term:
    json_object_put(chunk);
    return result;
}

static json_object *query_get_history(json_object *options) {
    debug_enter();
    json_object *history_obj = NULL;
    json_object *system_prompt_obj = NULL;
    json_object *context_history_obj = NULL;
    json_object *new_entry;
    int context_history_count = 0;
    /* The context was already loaded (and possibly reset or updated) by
       configure(), so don't reload it from disk here. */
    history_obj = json_object_new_array();
    if (history_obj == NULL) {
        fprintf(stderr, "Error creating new JSON object\n");
        debug_return NULL;
    }
    if (json_object_object_get_ex(options, SETTING_KEY_SYSTEM_PROMPT, &system_prompt_obj) &&
        system_prompt_obj != NULL && json_object_get_string_len(system_prompt_obj) > 0) {
        new_entry = json_object_new_object();
        if (new_entry == NULL) {
            fprintf(stderr, "Error creating new JSON object\n");
            debug_return NULL;
        }
        json_object_object_add(new_entry, "role", json_object_new_string("system"));
        json_object_object_add(new_entry, "content", json_object_get(system_prompt_obj));
        json_object_array_add(history_obj, new_entry);
    }
    context_history_obj = context_get_history();
    if (context_history_obj == NULL) {
        debug_return history_obj;
    }
    context_history_count = json_object_array_length(context_history_obj);
    for (int i = 0; i < context_history_count; i++) {
        json_object *entry = json_object_array_get_idx(context_history_obj, i);
        if (entry == NULL) {
            continue;
        }
        const char *prompt_str = context_get_history_prompt(entry);
        const char *response_str = context_get_history_response(entry);
        if (prompt_str != NULL) {
            new_entry = json_object_new_object();
            if (new_entry == NULL) {
                fprintf(stderr, "Error creating new JSON object\n");
                debug_return NULL;
            }
            json_object_object_add(new_entry, "role", json_object_new_string("user"));
            json_object_object_add(new_entry, "content", json_object_new_string(prompt_str));
            json_object_array_add(history_obj, new_entry);
        }
        if (response_str != NULL) {
            new_entry = json_object_new_object();
            if (new_entry == NULL) {
                fprintf(stderr, "Error creating new JSON object\n");
                debug_return NULL;
            }
            json_object_object_add(new_entry, "role", json_object_new_string("assistant"));
            json_object_object_add(new_entry, "content", json_object_new_string(response_str));
            json_object_array_add(history_obj, new_entry);
        }
    }
    debug_return history_obj;
}

/**
 * @brief Set up a request.
 * @param callback The write callback, or NULL when the caller sets it, as sse_perform() does.
 * @param user_data Passed to callback.
 */
static void setup_curl(json_object *query_obj, const char *endpoint, setup_curl_callback_t callback, void *user_data) {
    debug_enter();
    const char *token = get_access_token();
    if (token == NULL) {
        fprintf(stderr, "Error: %s is not set\n", provider->key_env);
        exit(1);
    }
    size_t auth_header_size = sizeof(auth_prefix) + strlen(token);
    char *auth_header = malloc(auth_header_size);
    if (auth_header == NULL) {
        fprintf(stderr, "Error allocating %zu bytes of memory for auth header\n", auth_header_size);
        exit(1);
    }
    snprintf(auth_header, auth_header_size, "%s%s", auth_prefix, token);
    /* curl keeps using the header list until the next request, so the previous list is freed here (or in openai_exit) rather than right away. */
    if (curl_headers != NULL) {
        curl_slist_free_all(curl_headers);
        curl_headers = NULL;
    }
    curl_headers = curl_slist_append(NULL, auth_header);
    free(auth_header);
    if (query_obj) {
        const char *s = json_object_to_json_string_ext(query_obj, JSON_C_TO_STRING_PLAIN);
        curl_headers = curl_slist_append(curl_headers, "Content-Type: application/json");
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, s);
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, (long)strlen(s));
        curl_easy_setopt(curl, CURLOPT_POST, 1L);
    }
    curl_easy_setopt(curl, CURLOPT_URL, endpoint);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, curl_headers);
    if (callback != NULL) {
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, callback);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, user_data);
    }
    debug_return;
}

static int string_compare(const void *a, const void *b) {
    debug_enter();
    debug_return strcmp(*(char **)a, *(char **)b);
}

static int option_emd_validate(option_t *option, json_object *actions_obj, json_object *settings_obj) {
    (void)actions_obj;
    debug_enter();
    /* The provider may not be known yet (it can come later on the command line or from the context), so only reject a provider that is explicitly something else. */
    json_object *api_object = NULL;
    if (json_object_object_get_ex(settings_obj, SETTING_KEY_AI_PROVIDER, &api_object) && api_object != NULL && strcmp(json_object_get_string(api_object), option->api) != 0) {
        fprintf(stderr, "Error: AI provider is not %s\n", option->api);
        debug_return 1;
    }
    /* The context isn't loaded while options are parsed; set_missing_emd() saves this to the context. */
    json_object_object_add(settings_obj, SETTING_KEY_EMBEDDING_MODEL, json_object_new_string(option->value));
    debug_return 0;
}

static int set_missing_emd(option_t *option, json_object *actions_obj, json_object *settings_obj) {
    (void)actions_obj;
    debug_enter();
    json_object *value = NULL;
    /* The option is named after its provider, and the provider's settings are saved in the context under that name. */
    const openai_provider_t *p = find_provider(option->api);
    json_object *openai_obj = context_get(option->api);
    const char *m = NULL;
    if (p == NULL) {
        fprintf(stderr, "Error: unknown AI provider %s\n", option->api);
        debug_return 1;
    }
    if (json_object_object_get_ex(settings_obj, SETTING_KEY_EMBEDDING_MODEL, &value) && value != NULL) {
        m = json_object_get_string(value);
        debug("%s embedding model is set to %s\n", p->name, m);
    } else {
        if (openai_obj != NULL && json_object_object_get_ex(openai_obj, SETTING_KEY_EMBEDDING_MODEL, &value) && value != NULL) {
            m = json_object_get_string(value);
        }
        if (m == NULL) {
            m = p->default_embedding_model;
        }
        debug("model in context file is %s\n", m);
        json_object_object_add(settings_obj, SETTING_KEY_EMBEDDING_MODEL, json_object_new_string(m));
    }
    if (openai_obj != NULL) {
        /* openai_obj belongs to the context, so updating it in place is enough. json_object_new_string() copies m before the old value (which m may point into) is released. */
        json_object_object_add(openai_obj, SETTING_KEY_EMBEDDING_MODEL, json_object_new_string(m));
    } else {
        openai_obj = json_object_new_object();
        if (openai_obj == NULL) {
            fprintf(stderr, "Error creating new JSON object\n");
            debug_return 1;
        }
        json_object_object_add(openai_obj, SETTING_KEY_EMBEDDING_MODEL, json_object_new_string(m));
        /* context_set() takes its own reference. */
        context_set(option->api, openai_obj);
        json_object_put(openai_obj);
    }
    debug("wrote %s to context file\n", json_object_to_json_string_ext(context_get(option->api), JSON_C_TO_STRING_PRETTY));
    debug_return 0;
}

static json_object *use_tool(json_object *tool_calls) {
    debug_enter();
    json_object *results = NULL;
    if (!json_object_is_type(tool_calls, json_type_array)) {
        fprintf(stderr, "Error: tool calls are not an array\n");
        goto fail;
    }
    results = json_object_new_array();
    if (results == NULL) {
        fprintf(stderr, "Error creating new JSON object\n");
        goto fail;
    }
    for (size_t i = 0, n = json_object_array_length(tool_calls); i < n; i++) {
        json_object *tool = json_object_array_get_idx(tool_calls, i);
        json_object *tool_id = NULL;
        json_object *tool_type = NULL;
        json_object *tool_function = NULL;
        json_object *name = NULL;
        json_object *arguments = NULL;
        if (json_object_object_get_ex(tool, "type", &tool_type) && strcmp(json_object_get_string(tool_type), "function") != 0) {
            fprintf(stderr, "Error unrecognized tool type: %s\n", json_object_get_string(tool_type));
            goto fail;
        }
        if (!json_object_object_get_ex(tool, "id", &tool_id) || json_object_get_string(tool_id) == NULL) {
            fprintf(stderr, "Error getting tool call id\n");
            goto fail;
        }
        if (!json_object_object_get_ex(tool, "function", &tool_function)) {
            fprintf(stderr, "Error getting tool function\n");
            goto fail;
        }
        if (!json_object_object_get_ex(tool_function, "name", &name) || json_object_get_string(name) == NULL) {
            fprintf(stderr, "Error getting tool function name\n");
            goto fail;
        }
        if (!json_object_object_get_ex(tool_function, "arguments", &arguments)) {
            fprintf(stderr, "Error getting tool function arguments\n");
            goto fail;
        }
        char *output = function_invoke(json_object_get_string(name), arguments);
        if (output == NULL) {
            fprintf(stderr, "Tool function returned a NULL result\n");
            goto fail;
        }
        /* A new object for each call: tool_id belongs to tool_calls, so it's added with its own reference. */
        json_object *result = json_object_new_object();
        if (result == NULL) {
            free(output);
            fprintf(stderr, "Error creating new JSON object\n");
            goto fail;
        }
        json_object_object_add(result, "role", json_object_new_string("tool"));
        json_object_object_add(result, "tool_call_id", json_object_get(tool_id));
        json_object_object_add(result, "content", json_object_new_string(output));
        free(output);
        if (json_object_array_add(results, result) != 0) {
            json_object_put(result);
            fprintf(stderr, "Error adding tool result to JSON object\n");
            goto fail;
        }
    }
    debug_return results;
fail:
    json_object_put(results);
    debug_return NULL;
}
