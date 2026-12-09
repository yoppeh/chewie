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

/** @brief Where a key may appear: at the top level, in a provider's entry, in an agent, or a mix of them. */
typedef enum config_scope_t {
    CONFIG_SCOPE_TOP = 1,
    CONFIG_SCOPE_PROVIDER = 2,
    CONFIG_SCOPE_AGENT = 4,
    CONFIG_SCOPE_BOTH = CONFIG_SCOPE_TOP | CONFIG_SCOPE_PROVIDER,
} config_scope_t;

/** @brief A key the config file may hold. */
typedef struct config_key_t {
    const char *name;
    json_type type;
    config_scope_t scope;
    bool path;  // A file path, in which a leading ~/ stands for the home directory and a relative path starts from the file's directory.
} config_key_t;

static const config_key_t config_keys[] = {
    {CONFIG_KEY_PROVIDER, json_type_string, CONFIG_SCOPE_TOP | CONFIG_SCOPE_AGENT, false},
    {CONFIG_KEY_MODEL, json_type_string, CONFIG_SCOPE_BOTH | CONFIG_SCOPE_AGENT, false},
    {CONFIG_KEY_HOST, json_type_string, CONFIG_SCOPE_BOTH | CONFIG_SCOPE_AGENT, false},
    {CONFIG_KEY_NO_KEY, json_type_boolean, CONFIG_SCOPE_BOTH | CONFIG_SCOPE_AGENT, false},
    {CONFIG_KEY_CONTEXT, json_type_string, CONFIG_SCOPE_TOP | CONFIG_SCOPE_AGENT, true},
    {CONFIG_KEY_SYSTEM, json_type_string, CONFIG_SCOPE_BOTH | CONFIG_SCOPE_AGENT, false},
    {CONFIG_KEY_BUFFER, json_type_boolean, CONFIG_SCOPE_TOP, false},
    {CONFIG_KEY_FUNCTIONS, json_type_object, CONFIG_SCOPE_TOP | CONFIG_SCOPE_AGENT, false},
    {CONFIG_KEY_TOOL_ROUNDS, json_type_int, CONFIG_SCOPE_TOP | CONFIG_SCOPE_AGENT, false},
    {CONFIG_KEY_EMBEDDING_MODEL, json_type_string, CONFIG_SCOPE_BOTH, false},
    {CONFIG_KEY_PROVIDERS, json_type_object, CONFIG_SCOPE_TOP, false},
    {CONFIG_KEY_MCP, json_type_object, CONFIG_SCOPE_TOP | CONFIG_SCOPE_AGENT, false},
    /* A path or an array of them, checked on its own. */
    {CONFIG_KEY_LOAD_AGENT, json_type_array, CONFIG_SCOPE_TOP, false},
    {CONFIG_KEY_AGENT_DEPTH, json_type_int, CONFIG_SCOPE_TOP, false},
    {CONFIG_KEY_DESCRIPTION, json_type_string, CONFIG_SCOPE_AGENT, false},
    {CONFIG_KEY_AGENTS, json_type_array, CONFIG_SCOPE_AGENT, false},
    {CONFIG_KEY_INHERIT, json_type_boolean, CONFIG_SCOPE_AGENT, false},
    {CONFIG_KEY_TIMEOUT, json_type_int, CONFIG_SCOPE_AGENT, false},
};

static json_object *config_obj = NULL;

static char *config_filename(void);
static int check_object(const char *where, json_object *obj, const char *provider, config_scope_t scope, const char *base_dir);
static char *dir_of(const char *fn);
static const config_key_t *find_key(const char *name);
static char *join(const char *a, const char *b);
static char *resolve_path(const char *s, const char *base_dir);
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
    char *where = join("the config file ", fn);
    char *base_dir = dir_of(fn);
    const int checked = where != NULL && base_dir != NULL ? check_object(where, obj, NULL, CONFIG_SCOPE_TOP, base_dir) : 1;
    free(where);
    free(base_dir);
    if (checked != 0) {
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

int config_check_agent(const char *where, json_object *entry, const char *base_dir) {
    debug_enter();
    debug_return(check_object(where, entry, NULL, CONFIG_SCOPE_AGENT, base_dir));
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
 * @brief Check the keys in the top level of the config, in one provider's entry or in an agent; expand paths; and read a system prompt given as a file.
 * @param where What obj is, such as "the config file \"...\"", for error messages.
 * @param provider The provider whose entry obj is, or NULL.
 * @param scope Which of the three obj is.
 * @param base_dir The directory of the file obj came from, which relative paths start from.
 * @return 0 if every key is fine, 1 after reporting the first that isn't.
 */
static int check_object(const char *where, json_object *obj, const char *provider, config_scope_t scope, const char *base_dir) {
    debug_enter();
    const api_interface_t *iface = provider == NULL ? NULL : api_get_aip_interface(api_name_to_id(provider));
    json_object *agent_provider = NULL;
    if (scope == CONFIG_SCOPE_AGENT && json_object_object_get_ex(obj, CONFIG_KEY_PROVIDER, &agent_provider) && json_object_is_type(agent_provider, json_type_string)) {
        const api_id_t id = api_name_to_id(json_object_get_string(agent_provider));
        iface = id == api_id_none ? NULL : api_get_aip_interface(id);
    }
    const char *prefix = provider != NULL ? provider : "";
    const char *dot = provider != NULL ? "." : "";
    json_object_object_foreach(obj, key, value) {
        const config_key_t *k = find_key(key);
        if (k == NULL || !(k->scope & scope)) {
            if (k != NULL && scope == CONFIG_SCOPE_PROVIDER) {
                log_error(&logger, "Setting \"%s\" can't be given for a provider (\"%s\") in %s", key, provider, where);
            } else if (k != NULL && scope == CONFIG_SCOPE_AGENT) {
                log_error(&logger, "Setting \"%s\" can't be given for an agent, in %s", key, where);
            } else if (k != NULL) {
                log_error(&logger, "Setting \"%s\" can only be given for an agent, in %s", key, where);
            } else {
                log_error(&logger, "Unknown setting \"%s%s%s\" in %s", prefix, dot, key, where);
            }
            debug_return(1);
        }
        if (strcmp(key, CONFIG_KEY_LOAD_AGENT) == 0) {
            /* A path or a list of them, each made absolute here so it doesn't depend on the current directory. */
            json_object *list = json_object_new_array();
            if (list == NULL) {
                debug_return(1);
            }
            const bool one = json_object_is_type(value, json_type_string);
            const size_t n = one ? 1 : json_object_is_type(value, json_type_array) ? json_object_array_length(value) : 0;
            bool ok = one || json_object_is_type(value, json_type_array);
            for (size_t i = 0; i < n && ok; i++) {
                json_object *item = one ? value : json_object_array_get_idx(value, i);
                ok = json_object_is_type(item, json_type_string) && json_object_get_string_len(item) > 0;
                char *path = ok ? resolve_path(json_object_get_string(item), base_dir) : NULL;
                if (path != NULL) {
                    json_object_array_add(list, json_object_new_string(path));
                    free(path);
                }
            }
            if (!ok) {
                json_object_put(list);
                log_error(&logger, "Setting \"%s\" in %s must be a path or an array of paths", key, where);
                debug_return(1);
            }
            json_object_object_add(obj, key, list);
            continue;
        }
        if (!json_object_is_type(value, k->type)) {
            log_error(&logger, "Setting \"%s%s%s\" in %s must be %s", prefix, dot, key, where, type_name(k->type));
            debug_return(1);
        }
        if (strcmp(key, CONFIG_KEY_PROVIDER) == 0) {
            const char *name = json_object_get_string(value);
            const api_id_t id = api_name_to_id(name);
            if (id == api_id_none || strcmp(api_get_aip_interface(id)->get_api_name(), name) != 0) {
                log_error(&logger, "Invalid AI provider \"%s\" in %s. Use --list-providers to list them.", name, where);
                debug_return(1);
            }
        } else if (strcmp(key, CONFIG_KEY_TOOL_ROUNDS) == 0 || strcmp(key, CONFIG_KEY_TIMEOUT) == 0) {
            const int64_t n = json_object_get_int64(value);
            const int64_t max = strcmp(key, CONFIG_KEY_TIMEOUT) == 0 ? INT_MAX / 1000 : INT_MAX;
            if (n < 1 || n > max) {
                log_error(&logger, "Setting \"%s\" in %s must be a whole number from 1 to %lld", key, where, (long long)max);
                debug_return(1);
            }
        } else if (strcmp(key, CONFIG_KEY_AGENT_DEPTH) == 0) {
            const int64_t n = json_object_get_int64(value);
            if (n < 0 || n > INT_MAX) {
                log_error(&logger, "Setting \"%s\" in %s must be a whole number from 0 to %d", key, where, INT_MAX);
                debug_return(1);
            }
        } else if (strcmp(key, CONFIG_KEY_NO_KEY) == 0 && iface != NULL && !iface->no_key) {
            log_error(&logger, "%s doesn't take \"%s\", in %s", iface->get_api_name(), key, where);
            debug_return(1);
        } else if (strcmp(key, CONFIG_KEY_EMBEDDING_MODEL) == 0 && iface != NULL && iface->configure == NULL) {
            log_error(&logger, "%s doesn't take an embedding model, in %s", provider, where);
            debug_return(1);
        } else if (strcmp(key, CONFIG_KEY_AGENTS) == 0) {
            for (size_t i = 0, n = json_object_array_length(value); i < n; i++) {
                if (!json_object_is_type(json_object_array_get_idx(value, i), json_type_string)) {
                    log_error(&logger, "Setting \"%s\" in %s must be an array of agent names", key, where);
                    debug_return(1);
                }
            }
        } else if (strcmp(key, CONFIG_KEY_SYSTEM) == 0) {
            /* A path, starting with ~/, /, ./ or ../ and on one line, names a file holding the prompt. Anything else is the prompt. */
            const char *s = json_object_get_string(value);
            const bool is_path = strchr(s, '\n') == NULL && (strncmp(s, "~/", 2) == 0 || s[0] == '/' || strncmp(s, "./", 2) == 0 || strncmp(s, "../", 3) == 0);
            if (is_path) {
                char *path = resolve_path(s, base_dir);
                char *text = path != NULL ? file_read(path) : NULL;
                if (text == NULL) {
                    log_error(&logger, "Unable to read the system prompt file \"%s\" given in %s", path != NULL ? path : s, where);
                    free(path);
                    debug_return(1);
                }
                debug("system prompt read from %s\n", path);
                json_object_object_add(obj, key, json_object_new_string(text));
                free(text);
                free(path);
            }
        } else if (strcmp(key, CONFIG_KEY_MCP) == 0 || strcmp(key, CONFIG_KEY_FUNCTIONS) == 0) {
            /* Check them now, so a mistake is reported even on a run that doesn't use them. */
            json_object *scratch = json_object_new_object();
            const int r = scratch != NULL ? (strcmp(key, CONFIG_KEY_MCP) == 0 ? mcp_servers_add(scratch, value, where) : function_add(scratch, value, where)) : 1;
            json_object_put(scratch);
            if (r != 0) {
                debug_return(1);
            }
        } else if (strcmp(key, CONFIG_KEY_PROVIDERS) == 0) {
            json_object_object_foreach(value, name, entry) {
                const api_id_t id = api_name_to_id(name);
                if (id == api_id_none || strcmp(api_get_aip_interface(id)->get_api_name(), name) != 0) {
                    log_error(&logger, "Invalid AI provider \"%s\" under \"%s\" in %s. Use --list-providers to list them.", name, key, where);
                    debug_return(1);
                }
                if (!json_object_is_type(entry, json_type_object)) {
                    log_error(&logger, "Setting \"%s.%s\" in %s must be an object", key, name, where);
                    debug_return(1);
                }
                if (check_object(where, entry, name, CONFIG_SCOPE_PROVIDER, base_dir) != 0) {
                    debug_return(1);
                }
            }
        }
        if (k->path) {
            char *path = resolve_path(json_object_get_string(value), base_dir);
            if (path == NULL) {
                log_error(&logger, "Unable to expand \"%s\" in %s", json_object_get_string(value), where);
                debug_return(1);
            }
            json_object_object_add(obj, key, json_object_new_string(path));
            free(path);
        }
    }
    debug_return(0);
}

/** @brief The directory part of a file name, or "." if it has none. */
static char *dir_of(const char *fn) {
    const char *slash = strrchr(fn, '/');
    if (slash == NULL) {
        return strdup(".");
    }
    if (slash == fn) {
        return strdup("/");
    }
    return strndup(fn, (size_t)(slash - fn));
}

/** @brief Copy a path, with a leading ~/ standing for the home directory and a relative path starting from base_dir. NULL if memory runs out or there's no home directory. */
static char *resolve_path(const char *s, const char *base_dir) {
    if (s[0] == '~' && s[1] == '/') {
        const char *home = getenv("HOME");
        return home != NULL ? join(home, s + 1) : NULL;
    }
    if (s[0] == '/' || s[0] == '\0' || base_dir == NULL) {
        return strdup(s);
    }
    const char *rest = strncmp(s, "./", 2) == 0 ? s + 2 : s;
    char *dir = join(base_dir, "/");
    char *path = dir != NULL ? join(dir, rest) : NULL;
    free(dir);
    return path;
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
        case json_type_array:
            return "an array";
        case json_type_string:
            return "a string";
        default:
            return "something else";
    }
}
