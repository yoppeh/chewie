/**
 * @file config.c
 * @author Warren Mann (warren@nonvol.io)
 * @brief User configuration file.
 * @version 0.1.0
 * @date 2026-12-08
 * @copyright Copyright (c) 2026
 * @details
 * Reads the user's defaults from the config file and checks every key, so a
 * misspelled key or a value of the wrong type is reported instead of being
 * silently ignored. See config.h for where the file is found.
 */

#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include <json-c/json.h>

#include "chewie.h"
#include "api.h"
#include "config.h"
#include "file.h"
#include "function.h"
#include "mcp.h"

/** @brief Where a key may appear: at the top level, in a provider's entry, or both. */
typedef enum config_scope_t {
    CONFIG_SCOPE_TOP = 1,
    CONFIG_SCOPE_PROVIDER = 2,
    CONFIG_SCOPE_BOTH = CONFIG_SCOPE_TOP | CONFIG_SCOPE_PROVIDER,
} config_scope_t;

/** @brief A key the config file may hold. */
typedef struct config_key_t {
    const char *name;
    json_type type;
    config_scope_t scope;
    bool path;  // A file path, in which a leading ~/ stands for the home directory.
} config_key_t;

static const config_key_t config_keys[] = {
    {CONFIG_KEY_PROVIDER, json_type_string, CONFIG_SCOPE_TOP, false},
    {CONFIG_KEY_MODEL, json_type_string, CONFIG_SCOPE_BOTH, false},
    {CONFIG_KEY_HOST, json_type_string, CONFIG_SCOPE_BOTH, false},
    {CONFIG_KEY_NO_KEY, json_type_boolean, CONFIG_SCOPE_BOTH, false},
    {CONFIG_KEY_CONTEXT, json_type_string, CONFIG_SCOPE_TOP, true},
    {CONFIG_KEY_SYSTEM, json_type_string, CONFIG_SCOPE_BOTH, false},
    {CONFIG_KEY_BUFFER, json_type_boolean, CONFIG_SCOPE_TOP, false},
    {CONFIG_KEY_FUNCTIONS, json_type_object, CONFIG_SCOPE_TOP, false},
    {CONFIG_KEY_TOOL_ROUNDS, json_type_int, CONFIG_SCOPE_TOP, false},
    {CONFIG_KEY_EMBEDDING_MODEL, json_type_string, CONFIG_SCOPE_BOTH, false},
    {CONFIG_KEY_PROVIDERS, json_type_object, CONFIG_SCOPE_TOP, false},
    {CONFIG_KEY_MCP, json_type_object, CONFIG_SCOPE_TOP, false},
};

static json_object *config_obj = NULL;

static char *config_filename(void);
static int check_object(const char *fn, json_object *obj, const char *provider);
static const config_key_t *find_key(const char *name);
static char *join(const char *a, const char *b);
static const char *type_name(json_type type);

int config_load(void) {
    debug_enter();
    config_free();
    char *fn = config_filename();
    if (fn == NULL) {
        /* No HOME and no CHEWIE_CONFIG, so there's no file to read. */
        debug_return(0);
    }
    int result = 1;
    char *text = NULL;
    json_object *obj = NULL;
    struct stat sb;
    if (stat(fn, &sb) != 0) {
        if (errno == ENOENT && getenv(ENV_KEY_CONFIG) == NULL) {
            debug("no config file at %s\n", fn);
            result = 0;
        } else {
            log_error(&logger, "Unable to read the config file \"%s\": %s", fn, strerror(errno));
        }
        goto term;
    }
    if (sb.st_size == 0) {
        debug("config file %s is empty\n", fn);
        result = 0;
        goto term;
    }
    text = file_read(fn);
    if (text == NULL) {
        log_error(&logger, "Unable to read the config file \"%s\"", fn);
        goto term;
    }
    enum json_tokener_error err = json_tokener_success;
    obj = json_tokener_parse_verbose(text, &err);
    if (obj == NULL || err != json_tokener_success) {
        log_error(&logger, "The config file \"%s\" isn't valid JSON: %s", fn, json_tokener_error_desc(err));
        goto term;
    }
    if (!json_object_is_type(obj, json_type_object)) {
        log_error(&logger, "The config file \"%s\" must hold a JSON object", fn);
        goto term;
    }
    if (check_object(fn, obj, NULL) != 0) {
        goto term;
    }
    config_obj = obj;
    obj = NULL;
    debug("config = %s\n", json_object_to_json_string(config_obj));
    result = 0;
term:
    json_object_put(obj);
    free(text);
    free(fn);
    debug_return(result);
}

json_object *config_get(const char *key, const char *provider) {
    debug_enter();
    json_object *value = NULL;
    if (config_obj == NULL) {
        debug_return(NULL);
    }
    json_object *providers = NULL;
    json_object *entry = NULL;
    if (provider != NULL && json_object_object_get_ex(config_obj, CONFIG_KEY_PROVIDERS, &providers) && json_object_object_get_ex(providers, provider, &entry) && json_object_object_get_ex(entry, key, &value)) {
        debug("config %s.%s = %s\n", provider, key, json_object_to_json_string(value));
        debug_return(value);
    }
    if (json_object_object_get_ex(config_obj, key, &value)) {
        debug("config %s = %s\n", key, json_object_to_json_string(value));
        debug_return(value);
    }
    debug_return(NULL);
}

void config_free(void) {
    json_object_put(config_obj);
    config_obj = NULL;
}

/**
 * @brief The config file's name: CHEWIE_CONFIG, or chewie/chewie.json in $XDG_CONFIG_HOME or ~/.config.
 * @return An allocated string, or NULL if there is no home directory to look in.
 */
static char *config_filename(void) {
    const char *env = getenv(ENV_KEY_CONFIG);
    if (env != NULL && env[0] != '\0') {
        return strdup(env);
    }
    const char *xdg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    if (xdg != NULL && xdg[0] == '/') {
        return join(xdg, "/chewie/chewie.json");
    }
    if (home != NULL && home[0] != '\0') {
        return join(home, "/.config/chewie/chewie.json");
    }
    return NULL;
}

/** @brief Allocate a + b, or return NULL if memory runs out. */
static char *join(const char *a, const char *b) {
    const size_t la = strlen(a);
    const size_t lb = strlen(b);
    char *s = malloc(la + lb + 1);
    if (s != NULL) {
        memcpy(s, a, la);
        memcpy(s + la, b, lb + 1);
    }
    return s;
}

/**
 * @brief Check the keys in the top level of the config, or in one provider's entry, and expand ~/ in paths.
 * @param provider The provider whose entry obj is, or NULL for the top level.
 * @return 0 if every key is fine, 1 after reporting the first that isn't.
 */
static int check_object(const char *fn, json_object *obj, const char *provider) {
    debug_enter();
    const config_scope_t scope = provider == NULL ? CONFIG_SCOPE_TOP : CONFIG_SCOPE_PROVIDER;
    const api_interface_t *iface = provider == NULL ? NULL : api_get_aip_interface(api_name_to_id(provider));
    json_object_object_foreach(obj, key, value) {
        const config_key_t *k = find_key(key);
        if (k == NULL || !(k->scope & scope)) {
            if (provider == NULL) {
                log_error(&logger, "Unknown setting \"%s\" in the config file \"%s\"", key, fn);
            } else {
                log_error(&logger, "Setting \"%s\" can't be given for a provider (\"%s\") in the config file \"%s\"", key, provider, fn);
            }
            debug_return(1);
        }
        if (!json_object_is_type(value, k->type)) {
            log_error(&logger, "Setting \"%s%s%s\" in the config file \"%s\" must be %s", provider != NULL ? provider : "", provider != NULL ? "." : "", key, fn, type_name(k->type));
            debug_return(1);
        }
        if (strcmp(key, CONFIG_KEY_PROVIDER) == 0) {
            const char *name = json_object_get_string(value);
            const api_id_t id = api_name_to_id(name);
            if (id == api_id_none || strcmp(api_get_aip_interface(id)->get_api_name(), name) != 0) {
                log_error(&logger, "Invalid AI provider \"%s\" in the config file \"%s\". Use --list-providers to list them.", name, fn);
                debug_return(1);
            }
        } else if (strcmp(key, CONFIG_KEY_TOOL_ROUNDS) == 0) {
            const int64_t n = json_object_get_int64(value);
            if (n < 1 || n > INT_MAX) {
                log_error(&logger, "Setting \"%s\" in the config file \"%s\" must be a whole number from 1 to %d", key, fn, INT_MAX);
                debug_return(1);
            }
        } else if (strcmp(key, CONFIG_KEY_NO_KEY) == 0 && iface != NULL && !iface->no_key) {
            log_error(&logger, "%s doesn't take \"%s\", in the config file \"%s\"", provider, key, fn);
            debug_return(1);
        } else if (strcmp(key, CONFIG_KEY_EMBEDDING_MODEL) == 0 && iface != NULL && iface->configure == NULL) {
            log_error(&logger, "%s doesn't take an embedding model, in the config file \"%s\"", provider, fn);
            debug_return(1);
        } else if (strcmp(key, CONFIG_KEY_MCP) == 0 || strcmp(key, CONFIG_KEY_FUNCTIONS) == 0) {
            /* Check them now, so a mistake is reported even on a run that doesn't use them. */
            json_object *scratch = json_object_new_object();
            char *source = join("the config file ", fn);
            const int r = scratch != NULL && source != NULL ? (strcmp(key, CONFIG_KEY_MCP) == 0 ? mcp_servers_add(scratch, value, source) : function_add(scratch, value, source)) : 1;
            json_object_put(scratch);
            free(source);
            if (r != 0) {
                debug_return(1);
            }
        } else if (strcmp(key, CONFIG_KEY_PROVIDERS) == 0) {
            json_object_object_foreach(value, name, entry) {
                const api_id_t id = api_name_to_id(name);
                if (id == api_id_none || strcmp(api_get_aip_interface(id)->get_api_name(), name) != 0) {
                    log_error(&logger, "Invalid AI provider \"%s\" under \"%s\" in the config file \"%s\". Use --list-providers to list them.", name, key, fn);
                    debug_return(1);
                }
                if (!json_object_is_type(entry, json_type_object)) {
                    log_error(&logger, "Setting \"%s.%s\" in the config file \"%s\" must be an object", key, name, fn);
                    debug_return(1);
                }
                if (check_object(fn, entry, name) != 0) {
                    debug_return(1);
                }
            }
        }
        const char *s = k->path ? json_object_get_string(value) : NULL;
        if (s != NULL && s[0] == '~' && s[1] == '/') {
            const char *home = getenv("HOME");
            char *expanded = home != NULL ? join(home, s + 1) : NULL;
            if (expanded == NULL) {
                log_error(&logger, "Unable to expand \"%s\" in the config file \"%s\"", s, fn);
                debug_return(1);
            }
            json_object_object_add(obj, key, json_object_new_string(expanded));
            free(expanded);
        }
    }
    debug_return(0);
}

static const config_key_t *find_key(const char *name) {
    for (size_t i = 0; i < sizeof(config_keys) / sizeof(config_keys[0]); i++) {
        if (strcmp(config_keys[i].name, name) == 0) {
            return &config_keys[i];
        }
    }
    return NULL;
}

static const char *type_name(json_type type) {
    switch (type) {
        case json_type_boolean:
            return "true or false";
        case json_type_int:
            return "a whole number";
        case json_type_object:
            return "an object";
        case json_type_string:
            return "a string";
        default:
            return "something else";
    }
}
