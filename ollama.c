/**
 * @file ollama.c
 * @author Warren Mann (warren@nonvol.io)
 * @brief Interface to Ollama API.
 * @version 0.1.0
 * @date 2024-04-27
 * @copyright Copyright (c) 2024
 */

#include <curl/curl.h>
#include <json-c/json.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "chewie.h"
#include "action.h"
#include "api.h"
#include "context.h"
#include "file.h"
#include "ollama.h"
#include "setting.h"

typedef size_t (*curl_callback_t)(char *ptr, size_t size, size_t nmemb, void *userdata);

static const char default_host[] = "http://localhost:11434";
static const char api_query_endpoint[] = "/api/generate";
static const char api_listmodels_endpoint[] = "/api/tags";
static const char api_embeddings_endpoint[] = "/api/embeddings";
static const char default_model[] = "codellama:7b-instruct";

static CURL *curl = NULL; 
static struct json_tokener *json = NULL;
static struct curl_slist *curl_headers = NULL;
static const char *prompt_str = NULL;
static int64_t timestamp = 0;
/* Set by handle_query_object() while a query response streams in. */
static bool query_done = false;
static bool query_failed = false;

static action_t **get_actions(void);
static const char *get_api_name(void);
static const char *get_default_host(void);
static const char *get_default_model(void);
static char *get_endpoint(const char *host, const char *endpoint);
static size_t list_models_callback(char *ptr, size_t size, size_t nmemb, void *userdata);
static int get_embeddings(json_object *options);
static size_t get_embeddings_callback(char *ptr, size_t size, size_t nmemb, void *userdata);
static void ollama_exit(void);
static int ollama_init(void);
static int print_model_list(json_object *options);
static int query(json_object *json_obj);
static size_t query_callback(char *ptr, size_t size, size_t nmemb, void *user_data);
static void setup_curl(json_object *query_obj, const char *endpoint, curl_callback_t callback);
static int string_compare(const void *a, const void *b);

static api_interface_t ollama_api_interface = {
    .get_actions = get_actions,
    .get_default_host = get_default_host,
    .get_default_model = get_default_model,
    .get_api_name = get_api_name,
    .get_embeddings = get_embeddings,
    .print_model_list = print_model_list,
    .query = query
};

const api_interface_t *ollama_get_aip_interface(void) {
    debug_enter();
    debug_return(&ollama_api_interface);
}

static const char *get_api_name(void) {
    debug_enter();
    debug_return("ollama");
}

static action_t **get_actions(void) {
    debug_enter();
    debug_return(NULL);
}

static const char *get_default_host(void) {
    debug_enter();
    char *host = NULL;
    char *s = getenv("OLLAMA_HOST");
    if (s != NULL) {
        int l = strlen(s) + 1;
        if (strstr(s, "://") == NULL) {
            l += strlen("http://");
            host = malloc(l);
            if (host != NULL) {
                strncpy(host, "http://", l);
                strncat(host, s, l);
            }
        } else {
            host = strdup(s);
        }
    } else {
        host = strdup(default_host);
    }
    debug_return(host);
}

static const char *get_default_model(void) {
    debug_enter();
    debug_return(strdup(default_model));
}

static char *get_endpoint(const char *host, const char *api_endpoint) {
    debug_enter();
    char *endpoint = NULL;
    long int endpoint_size = strlen(host) + strlen(api_endpoint) + 1;
    endpoint = malloc(endpoint_size);
    if (endpoint == NULL) {
        log_error(&logger, "Error allocating memory for API endpoint");
        debug_return(NULL);
    }
    strncpy(endpoint, host, endpoint_size);
    strncat(endpoint, api_endpoint, endpoint_size);
    debug_return(endpoint);
}

/**
 * @brief Print the model list, under a header naming the host, once the whole response has arrived.
 * @param userdata The host.
 */
static size_t list_models_callback(char *ptr, size_t size, size_t nmemb, void *userdata) {
    const char *host = userdata;
    debug_enter();
    size_t len = size * nmemb;
    size_t result = 0;
    const char **model_list = NULL;
    enum json_tokener_error jerr;
    json_object *json_obj = json_tokener_parse_ex(json, ptr, len);
    jerr = json_tokener_get_error(json);
    if (jerr == json_tokener_continue) {
        debug_return(len);
    }
    if (jerr != json_tokener_success) {
        log_error(&logger, "Error parsing JSON response: %s", json_tokener_error_desc(jerr));
        debug_return(0);
    }
    if (!json_object_is_type(json_obj, json_type_object)) {
        log_error(&logger, "Response doesn't appear to be a JSON object");
        goto term;
    }
    json_object *models = json_object_object_get(json_obj, "models");
    if (!json_object_is_type(models, json_type_array)) {
        log_error(&logger, "Error reading list of models");
        goto term;
    }
    size_t model_count = json_object_array_length(models);
    model_list = malloc((model_count + 1) * sizeof(char *));
    if (model_list == NULL) {
        log_error(&logger, "Error allocating memory for model list");
        goto term;
    }
    for (size_t i = 0; i < model_count; i++) {
        json_object *model = json_object_array_get_idx(models, i);
        const char *model_name = json_object_get_string(json_object_object_get(model, "name"));
        if (model_name == NULL) {
            log_error(&logger, "Couldn't get model name");
            goto term;
        }
        model_list[i] = model_name;
    }
    qsort(model_list, model_count, sizeof(char *), string_compare);
    printf("Models available at %s:\n", host);
    for (size_t i = 0; i < model_count; i++) {
        printf("    %s\n", model_list[i]);
    }
    result = len;
term:
    /* model_list points into json_obj's strings, so free json_obj last. */
    free(model_list);
    json_object_put(json_obj);
    debug_return(result);
}

static void ollama_exit(void) {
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
    debug_return();
}

static int ollama_init(void) {
    debug_enter();
    CURLcode res;
    res = curl_global_init(CURL_GLOBAL_DEFAULT);
    if (res != CURLE_OK) {
        log_error(&logger, "API request error: %s", curl_easy_strerror(res));
        debug_return(1);
    }
    curl = curl_easy_init();
    if (curl == NULL) {
        log_error(&logger, "API request error: couldn't initialize curl");
        debug_return(1);
    }
    json = json_tokener_new();
    if (json == NULL) {
        log_error(&logger, "JSON parser error: couldn't initialize JSON parser");
        debug_return(1);
    }
    debug_return(0);
}

static int print_model_list(json_object *options) {
    debug_enter();
    CURLcode res;
    json_object *field_obj = NULL;
    const char *host = default_host;
    char *endpoint = NULL;
    int result = 1;
    if (ollama_init()) {
        goto term;
    }
    if (json_object_object_get_ex(options, SETTING_KEY_AI_HOST, &field_obj)) {
        host = json_object_get_string(field_obj);
    }
    if ((endpoint = get_endpoint(host, api_listmodels_endpoint)) == NULL) {
        goto term;
    }
    setup_curl(NULL, endpoint, list_models_callback);
    /* The callback prints the header with the list, so nothing is printed if the request fails. */
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, (void *)host);
    res = curl_easy_perform(curl);
    if (res != CURLE_OK) {
        if (res != CURLE_WRITE_ERROR) {
            log_error(&logger, "API request error: %s", curl_easy_strerror(res));
        }
        goto term;
    }
    result = 0;
term:
    free(endpoint);
    ollama_exit();
    debug_return(result);
}

static int query(json_object *options) {
    debug_enter();
    CURLcode res;
    char *endpoint = NULL;
    json_object *ollama_obj = NULL;
    json_object *embeddings_obj = NULL;
    json_object *field_obj = NULL;
    json_object *options_obj = NULL;
    json_object *system_prompt_obj = NULL;
    json_object *query_obj = NULL;
    const char *host = default_host;
    const char *model = default_model;
    const char *embeddings = NULL;
    const char *system_prompt = NULL;
    int result = 1;
    debug("options: %s\n", json_object_to_json_string_ext(options, JSON_C_TO_STRING_PRETTY));
    if (ollama_init()) {
        goto term;
    }
    if (json_object_object_get_ex(options, SETTING_KEY_AI_HOST, &field_obj)) {
        host = json_object_get_string(field_obj);
    }
    if (!json_object_object_get_ex(options, SETTING_KEY_PROMPT, &field_obj) || (prompt_str = json_object_get_string(field_obj)) == NULL) {
        log_error(&logger, "No prompt given");
        goto term;
    }
    if (json_object_object_get_ex(options, SETTING_KEY_AI_MODEL, &field_obj)) {
        model = json_object_get_string(field_obj);
    }
    ollama_obj = context_get("ollama");
    if (ollama_obj) {
        embeddings_obj = json_object_object_get(ollama_obj, "embeddings");
        if (embeddings_obj) {
            embeddings = json_object_get_string(embeddings_obj);
        }
    }
    query_obj = json_object_new_object();
    if (query_obj == NULL) {
        log_error(&logger, "Error constructing JSON query object");
        goto term;
    }
    options_obj = json_object_new_object();
    if (options_obj == NULL) {
        log_error(&logger, "Error constructing JSON query object");
        goto term;
    }
    json_object_object_add(options_obj, "num_ctx", json_object_new_int(4096));
    json_object_object_add(query_obj, "model", json_object_new_string(model));
    json_object_object_add(query_obj, "prompt", json_object_new_string(prompt_str));
    json_object_object_add(query_obj, "options", options_obj);
    if (embeddings != NULL && embeddings[0] == '[') {
        field_obj = json_tokener_parse(embeddings);
        if (field_obj != NULL) {
            json_object_object_add(query_obj, "context", field_obj);
        }
    }
    if (json_object_object_get_ex(options, SETTING_KEY_BUFFERED, &field_obj)) {
        int b = json_object_get_boolean(field_obj);
        json_object_object_add(query_obj, "stream", json_object_new_boolean(!b));
    }
    if ((endpoint = get_endpoint(host, api_query_endpoint)) == NULL) {
        goto term;
    }
    /* An empty system prompt is left out, as with the other providers, so the model's built-in one applies. */
    if (json_object_object_get_ex(options, SETTING_KEY_SYSTEM_PROMPT, &system_prompt_obj) && system_prompt_obj != NULL && json_object_get_string_len(system_prompt_obj) > 0) {
        system_prompt = json_object_get_string(system_prompt_obj);
        json_object_object_add(query_obj, "system", json_object_new_string(system_prompt));
    }
    debug("query() post data: %s\n", json_object_to_json_string_ext(query_obj, JSON_C_TO_STRING_PRETTY));
    setup_curl(query_obj, endpoint, query_callback);
    timestamp = time(NULL);
    query_done = false;
    query_failed = false;
    res = curl_easy_perform(curl);
    if (res != CURLE_OK) {
        if (res != CURLE_WRITE_ERROR) {
            log_error(&logger, "API request error: %s", curl_easy_strerror(res));
        }
        goto term;
    }
    fprintf(stdout, "\n");
    if (query_failed) {
        goto term;
    }
    /* Ollama sends a final object with "done": true; without it the response was cut short and nothing was saved. */
    if (!query_done) {
        log_error(&logger, "The response from %s ended before it was complete", host);
        goto term;
    }
    result = 0;
term:
    /* query_obj owns the buffer curl posted from, so free it only after the request is done. */
    json_object_put(query_obj);
    free(endpoint);
    ollama_exit();
    debug_return(result);
}

static int handle_query_object(json_object *json_obj) {
    debug_enter();
    static FILE *tmp_response = NULL;
    static FILE *tmp_context = NULL;
    json_object *data = NULL;
    if (!json_object_is_type(json_obj, json_type_object)) {
        debug_return(0);
    }
    if (json_object_object_get_ex(json_obj, "error", &data)) {
        /* Ollama sends {"error": "..."}; OpenAI-style servers such as llama.cpp's send {"error": {"message": ...}}. */
        json_object *message = json_object_is_type(data, json_type_object) ? json_object_object_get(data, "message") : data;
        log_error(&logger, "API error: %s", json_object_get_string(message != NULL ? message : data));
        query_failed = true;
        /* Stop the transfer; query() reports the failure. */
        debug_return(1);
    }
    if (json_object_object_get_ex(json_obj, "response", &data)) {
        const char *response = json_object_get_string(data);
        if (response != NULL) {
            fprintf(stdout, "%s", response);
            fflush(stdout);
            file_append_tmp(&tmp_response, response);
        }
    }
    if (json_object_object_get_ex(json_obj, "context", &data)) {
        const char *embeddings = json_object_get_string(data);
        if (embeddings != NULL) {
            file_append_tmp(&tmp_context, embeddings);
        }
    }
    if (json_object_object_get_ex(json_obj, "done", &data) && json_object_get_boolean(data)) {
        char *response = file_read_tmp(&tmp_response);
        char *embeddings = file_read_tmp(&tmp_context);
        json_object *ollama_obj = json_object_new_object();
        if (ollama_obj == NULL) {
            log_error(&logger, "Error constructing JSON updates object");
            free(response);
            free(embeddings);
            query_failed = true;
            debug_return(1);
        }
        if (embeddings != NULL) {
            json_object *embeddings_obj = json_tokener_parse(embeddings);
            if (embeddings_obj != NULL) {
                json_object_object_add(ollama_obj, "embeddings", embeddings_obj);
            }
        }
        context_add_history(prompt_str, response != NULL ? response : "", timestamp);
        context_set("ollama", ollama_obj);
        json_object_put(ollama_obj);
        context_update();
        free(response);
        free(embeddings);
        query_done = true;
    }
    debug_return(0);
}

static size_t query_callback(char *ptr, size_t size, size_t nmemb, void *userdata) {
    (void)userdata;
    debug_enter();
    size_t len = size * nmemb;
    size_t offset = 0;
    /* A single chunk can contain several newline-delimited JSON objects
       (or end partway through one), so keep parsing until it's consumed. */
    while (offset < len) {
        json_object *json_obj = json_tokener_parse_ex(json, ptr + offset, (int)(len - offset));
        enum json_tokener_error jerr = json_tokener_get_error(json);
        if (jerr == json_tokener_continue) {
            break;
        }
        if (jerr != json_tokener_success) {
            log_error(&logger, "Error parsing JSON response: %s", json_tokener_error_desc(jerr));
            debug_return(0);
        }
        offset += json_tokener_get_parse_end(json);
        json_tokener_reset(json);
        int r = handle_query_object(json_obj);
        json_object_put(json_obj);
        if (r != 0) {
            debug_return(0);
        }
        while (offset < len && (ptr[offset] == '\n' || ptr[offset] == '\r' || ptr[offset] == ' ')) {
            offset++;
        }
    }
    debug_return(len);
}

static int get_embeddings(json_object *settings) {
    debug_enter();
    CURLcode res;
    char *endpoint = NULL;
    json_object *field_obj = NULL;
    json_object *query_obj = NULL;
    const char *host = default_host;
    const char *model = default_model;
    int result = 1;
    if (ollama_init()) {
        goto term;
    } 
    if (json_object_object_get_ex(settings, SETTING_KEY_AI_HOST, &field_obj)) {
        host = json_object_get_string(field_obj);
    }
    if (!json_object_object_get_ex(settings, SETTING_KEY_PROMPT, &field_obj) || (prompt_str = json_object_get_string(field_obj)) == NULL) {
        log_error(&logger, "No input given for embeddings");
        goto term;
    }
    if (json_object_object_get_ex(settings, SETTING_KEY_AI_MODEL, &field_obj)) {
        model = json_object_get_string(field_obj);
    }
    query_obj = json_object_new_object();
    if (query_obj == NULL) {
        log_error(&logger, "Error constructing JSON query object");
        goto term;
    }
    json_object_object_add(query_obj, "model", json_object_new_string(model));
    json_object_object_add(query_obj, "prompt", json_object_new_string(prompt_str));
    if ((endpoint = get_endpoint(host, api_embeddings_endpoint)) == NULL) {
        goto term;
    }
    debug("get_embeddings() post data: %s\n", json_object_to_json_string_ext(query_obj, JSON_C_TO_STRING_PRETTY));
    setup_curl(query_obj, endpoint, get_embeddings_callback);
    timestamp = time(NULL);
    res = curl_easy_perform(curl);
    if (res != CURLE_OK) {
        if (res != CURLE_WRITE_ERROR) {
            log_error(&logger, "API request error: %s", curl_easy_strerror(res));
        }
        goto term;
    }
    fprintf(stdout, "\n");
    result = 0;
term:
    /* query_obj owns the buffer curl posted from, so free it only after the request is done. */
    json_object_put(query_obj);
    free(endpoint);
    ollama_exit();
    debug_return(result);
}

static size_t get_embeddings_callback(char *ptr, size_t size, size_t nmemb, void *userdata) {
    (void)userdata;
    debug_enter();
    size_t len = size * nmemb;
    size_t result = 0;
    enum json_tokener_error jerr;
    json_object *json_obj = json_tokener_parse_ex(json, ptr, len);
    jerr = json_tokener_get_error(json);
    if (jerr == json_tokener_continue) {
        debug_return(len);
    }
    if (jerr != json_tokener_success) {
        log_error(&logger, "Error parsing JSON response: %s", json_tokener_error_desc(jerr));
        debug_return(0);
    }
    json_object *error = json_object_object_get(json_obj, "error");
    if (error != NULL) {
        log_error(&logger, "API error: %s", json_object_get_string(error));
        goto term;
    }
    json_object *embeddings = json_object_object_get(json_obj, "embedding");
    if (!json_object_is_type(embeddings, json_type_array)) {
        result = len;
        goto term;
    }
    for (size_t i = 0, j = json_object_array_length(embeddings); i < j; i++) {
        const char *embedding_str = json_object_get_string(json_object_array_get_idx(embeddings, i));
        if (embedding_str == NULL) {
            log_error(&logger, "Error reading embedding");
            goto term;
        }
        fprintf(stdout, "%s\n", embedding_str);
    }
    result = len;
term:
    json_object_put(json_obj);
    debug_return(result);
}

static void setup_curl(json_object *query_obj, const char *endpoint, curl_callback_t callback) {
    debug_enter();
    if (query_obj) {
        const char *s = json_object_to_json_string_ext(query_obj, JSON_C_TO_STRING_PLAIN);
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, s);
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, (long)strlen(s));
        curl_easy_setopt(curl, CURLOPT_POST, 1L);
        if (curl_headers == NULL) {
            curl_headers = curl_slist_append(NULL, "Content-Type: application/json");
        }
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, curl_headers);
    }
    curl_easy_setopt(curl, CURLOPT_URL, endpoint);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, callback);
    debug_return();
}

static int string_compare(const void *a, const void *b) {
    debug_enter();
    debug_return(strcmp(*(char **)a, *(char **)b));
}
