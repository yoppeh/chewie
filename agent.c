/**
 * @file agent.c
 * @author Warren Mann (warren@nonvol.io)
 * @brief Agents: named sets of settings that chewie can run as, and that a model can call as tools.
 * @version 0.1.0
 * @date 2026-12-08
 * @copyright Copyright (c) 2026
 * @details
 * See agent.h. A subagent runs as a separate chewie, found the way the
 * running one was started, so each agent keeps its own provider, model, MCP
 * servers and tools, and works with every provider. It gets the same agent
 * files, runs with --no-context, and what it prints is its answer.
 */

#define _GNU_SOURCE

#include <glob.h>
#include <limits.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

#include <json-c/json.h>

#include "chewie.h"
#include "agent.h"
#include "config.h"
#include "configure.h"
#include "file.h"
#include "function.h"
#include "setting.h"

/** @brief The longest tool name the providers take. */
#define AGENT_TOOL_NAME_MAX 64
/** @brief The longest tool description OpenAI takes, in bytes. */
#define AGENT_DESCRIPTION_MAX 1024

/** @brief Loaded agents by name, as checked by config_check_agent(). */
static json_object *agents = NULL;
/** @brief The file each agent came from, by name. */
static json_object *agent_files = NULL;
/** @brief Every agent file loaded, in order, for a subagent to load too. */
static json_object *loaded_files = NULL;
/** @brief The agents given to the model as tools, by name. */
static json_object *given = NULL;
/** @brief How deeply agents may call agents, passed on to each subagent so the whole tree keeps to it. */
static int depth_max = AGENT_DEPTH_DEFAULT;

static int add_agents(const char *fn, const char *source);
static int agent_depth(void);
static char *dir_of(const char *fn);
static char *escape_glob(const char *s);
static void free_agents(void);
static int init(void);
static char *self_path(void);
static char *string_printf(const char *format, ...) __attribute__((format(printf, 1, 2)));

int agent_load(const char *pattern, const char *source) {
    debug_enter();
    if (init()) {
        debug_return(1);
    }
    glob_t g;
    memset(&g, 0, sizeof(g));
    const int r = glob(pattern, GLOB_TILDE, NULL, &g);
    if (r == GLOB_NOMATCH || (r == 0 && g.gl_pathc == 0)) {
        log_error(&logger, "No agent file matches \"%s\", given %s", pattern, source);
        globfree(&g);
        debug_return(1);
    }
    if (r != 0) {
        log_error(&logger, "Unable to read the agent files \"%s\", given %s", pattern, source);
        globfree(&g);
        debug_return(1);
    }
    int result = 0;
    for (size_t i = 0; i < g.gl_pathc && result == 0; i++) {
        result = add_agents(g.gl_pathv[i], source);
    }
    globfree(&g);
    debug_return(result);
}

json_object *agent_get(const char *name) {
    json_object *entry = NULL;
    if (agents == NULL || name == NULL || !json_object_object_get_ex(agents, name, &entry)) {
        return NULL;
    }
    return entry;
}

json_object *agent_names(void) {
    json_object *names = json_object_new_array();
    if (names != NULL && agents != NULL) {
        json_object_object_foreach(agents, name, entry) {
            (void)entry;
            json_object_array_add(names, json_object_new_string(name));
        }
    }
    return names;
}

size_t agent_print(void) {
    debug_enter();
    if (agents == NULL || json_object_object_length(agents) == 0) {
        printf("No agents. Load them with --load-agent, or with \"load-agent\" in the config file.\n");
        debug_return(0);
    }
    printf("Agents:\n");
    json_object_object_foreach(agents, name, entry) {
        json_object *value = NULL;
        const char *d = json_object_object_get_ex(entry, CONFIG_KEY_DESCRIPTION, &value) ? json_object_get_string(value) : "";
        const size_t len = strcspn(d, "\n");
        printf("    %s%s%.*s\n", name, len > 0 ? " - " : "", (int)len, d);
        printf("        %s\n", json_object_get_string(json_object_object_get(agent_files, name)));
    }
    debug_return((size_t)json_object_object_length(agents));
}

int agent_start(json_object *settings) {
    debug_enter();
    json_object *names = NULL;
    if (!json_object_object_get_ex(settings, SETTING_KEY_AGENTS, &names) || json_object_array_length(names) == 0) {
        debug_return(0);
    }
    json_object *value = NULL;
    if (json_object_object_get_ex(settings, SETTING_KEY_AGENT_DEPTH, &value)) {
        depth_max = json_object_get_int(value);
    }
    const int depth = agent_depth();
    if (depth >= depth_max) {
        if (depth > 0) {
            log_warn(&logger, "Agents are nested %d deep, the most --agent-depth allows, so this one isn't given agents to call", depth);
        }
        debug_return(0);
    }
    if (init()) {
        debug_return(1);
    }
    json_object *tools = NULL;
    if (!json_object_object_get_ex(settings, SETTING_KEY_TOOLS, &tools) || !json_object_is_type(tools, json_type_array)) {
        tools = json_object_new_array();
        if (tools == NULL) {
            log_error(&logger, "Error creating new JSON object");
            debug_return(1);
        }
        json_object_object_add(settings, SETTING_KEY_TOOLS, tools);
    }
    for (size_t i = 0, n = json_object_array_length(names); i < n; i++) {
        const char *name = json_object_get_string(json_object_array_get_idx(names, i));
        json_object *entry = agent_get(name);
        if (entry == NULL || json_object_object_get_ex(given, name, NULL)) {
            continue;
        }
        const char *description = json_object_object_get_ex(entry, CONFIG_KEY_DESCRIPTION, &value) ? json_object_get_string(value) : "";
        if (description[0] == '\0') {
            description = "An agent: another model, with tools of its own, that does a task and answers.";
        }
        size_t len = strlen(description);
        if (len > AGENT_DESCRIPTION_MAX) {
            /* Cut at the start of a UTF-8 character. */
            len = AGENT_DESCRIPTION_MAX;
            while (len > 0 && ((unsigned char)description[len] & 0xC0) == 0x80) {
                len--;
            }
        }
        char *tool_name = string_printf("%s%s", AGENT_TOOL_PREFIX, name);
        json_object *task = json_object_new_object();
        json_object_object_add(task, "type", json_object_new_string("string"));
        json_object_object_add(task, "description", json_object_new_string("The task, with everything the agent needs to know to do it. The agent sees nothing else of this conversation."));
        json_object *properties = json_object_new_object();
        json_object_object_add(properties, "task", task);
        json_object *required = json_object_new_array();
        json_object_array_add(required, json_object_new_string("task"));
        json_object *schema = json_object_new_object();
        json_object_object_add(schema, "type", json_object_new_string("object"));
        json_object_object_add(schema, "properties", properties);
        json_object_object_add(schema, "required", required);
        json_object *function = json_object_new_object();
        json_object_object_add(function, "name", json_object_new_string(tool_name != NULL ? tool_name : ""));
        json_object_object_add(function, "description", json_object_new_string_len(description, (int)len));
        json_object_object_add(function, "parameters", schema);
        json_object *tool = json_object_new_object();
        json_object_object_add(tool, "type", json_object_new_string("function"));
        json_object_object_add(tool, "function", function);
        json_object_array_add(tools, tool);
        json_object_object_add(given, name, json_object_new_boolean(true));
        debug("added agent %s\n", name);
        free(tool_name);
    }
    debug_return(0);
}

size_t agent_print_tools(void) {
    debug_enter();
    if (given == NULL || json_object_object_length(given) == 0) {
        debug_return(0);
    }
    printf("Agents:\n");
    json_object_object_foreach(given, name, flag) {
        (void)flag;
        json_object *value = NULL;
        const char *d = json_object_object_get_ex(agent_get(name), CONFIG_KEY_DESCRIPTION, &value) ? json_object_get_string(value) : "";
        const size_t len = strcspn(d, "\n");
        printf("    %s%s%s%.*s\n", AGENT_TOOL_PREFIX, name, len > 0 ? " - " : "", (int)len, d);
    }
    debug_return((size_t)json_object_object_length(given));
}

bool agent_has_tool(const char *name) {
    const size_t n = strlen(AGENT_TOOL_PREFIX);
    return name != NULL && given != NULL && strncmp(name, AGENT_TOOL_PREFIX, n) == 0 && json_object_object_get_ex(given, name + n, NULL);
}

char *agent_call(const char *name, json_object *args) {
    debug_enter();
    const char *agent_name = name + strlen(AGENT_TOOL_PREFIX);
    json_object *arguments = NULL;
    json_object *entry = NULL;
    char *self = NULL;
    char *result = NULL;
    /* OpenAI's API gives the arguments as a string of JSON; the others as an object. */
    if (json_object_is_type(args, json_type_object)) {
        arguments = json_object_get(args);
    } else if (json_object_is_type(args, json_type_string)) {
        arguments = json_tokener_parse(json_object_get_string(args));
    }
    json_object *task = NULL;
    if (!json_object_is_type(arguments, json_type_object) || !json_object_object_get_ex(arguments, "task", &task) || !json_object_is_type(task, json_type_string) || json_object_get_string_len(task) == 0) {
        result = string_printf("Error: give the agent %s its task, as {\"task\": \"...\"}", agent_name);
        goto term;
    }
    self = self_path();
    entry = json_object_new_object();
    json_object *argv = json_object_new_array();
    json_object *env = json_object_new_object();
    if (self == NULL || entry == NULL || argv == NULL || env == NULL) {
        json_object_put(argv);
        json_object_put(env);
        goto term;
    }
    json_object_object_add(entry, "command", json_object_new_string(self));
    json_object_array_add(argv, json_object_new_string("--no-context"));
    json_object_array_add(argv, json_object_new_string("--buffer"));
    /* Every agent file, so the agent can call the agents it names. */
    for (size_t i = 0, n = json_object_array_length(loaded_files); i < n; i++) {
        char *escaped = escape_glob(json_object_get_string(json_object_array_get_idx(loaded_files, i)));
        char *arg = escaped != NULL ? string_printf("--load-agent=%s", escaped) : NULL;
        if (arg != NULL) {
            json_object_array_add(argv, json_object_new_string(arg));
        }
        free(arg);
        free(escaped);
    }
    char *arg = string_printf("--agent-depth=%d", depth_max);
    json_object_array_add(argv, json_object_new_string(arg != NULL ? arg : ""));
    free(arg);
    arg = string_printf("--agent=%s", agent_name);
    json_object_array_add(argv, json_object_new_string(arg != NULL ? arg : ""));
    free(arg);
    arg = string_printf("--query=%s", json_object_get_string(task));
    json_object_array_add(argv, json_object_new_string(arg != NULL ? arg : ""));
    free(arg);
    json_object_object_add(entry, "args", argv);
    char depth[16];
    snprintf(depth, sizeof(depth), "%d", agent_depth() + 1);
    json_object_object_add(env, ENV_KEY_AGENT_DEPTH, json_object_new_string(depth));
    json_object_object_add(entry, "env", env);
    json_object *timeout = NULL;
    const int seconds = json_object_object_get_ex(agent_get(agent_name), CONFIG_KEY_TIMEOUT, &timeout) ? json_object_get_int(timeout) : AGENT_TIMEOUT_DEFAULT;
    json_object_object_add(entry, "timeout", json_object_new_int(seconds));
    debug("calling agent %s: %s\n", agent_name, json_object_to_json_string(entry));
    result = function_run("agent", name, entry, NULL);
    /* The answer ends with the newline chewie prints after it. */
    for (size_t len = result != NULL ? strlen(result) : 0; len > 0 && (result[len - 1] == '\n' || result[len - 1] == '\r'); len--) {
        result[len - 1] = '\0';
    }
term:
    json_object_put(arguments);
    json_object_put(entry);
    free(self);
    debug_return(result);
}

/**
 * @brief Read one agent file and add its agents.
 * @return 0 on success, 1 after reporting a mistake in it.
 */
static int add_agents(const char *fn, const char *source) {
    debug_enter();
    char *path = realpath(fn, NULL);
    char *base_dir = NULL;
    char *text = NULL;
    json_object *obj = NULL;
    int result = 1;
    if (path == NULL) {
        log_error(&logger, "Unable to read the agent file \"%s\", given %s", fn, source);
        goto term;
    }
    text = file_read(path);
    if (text == NULL) {
        log_error(&logger, "Unable to read the agent file \"%s\", given %s", path, source);
        goto term;
    }
    enum json_tokener_error err = json_tokener_success;
    obj = json_tokener_parse_verbose(text, &err);
    if (obj == NULL || err != json_tokener_success) {
        log_error(&logger, "The agent file \"%s\" isn't valid JSON: %s", path, json_tokener_error_desc(err));
        goto term;
    }
    if (!json_object_is_type(obj, json_type_object)) {
        log_error(&logger, "The agent file \"%s\" must hold a JSON object of agents by name", path);
        goto term;
    }
    base_dir = dir_of(path);
    if (base_dir == NULL) {
        goto term;
    }
    const size_t max = AGENT_TOOL_NAME_MAX - strlen(AGENT_TOOL_PREFIX);
    json_object_object_foreach(obj, name, entry) {
        const size_t len = strlen(name);
        if (len == 0 || len > max || strspn(name, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") != len) {
            log_error(&logger, "The agent name \"%s\" in \"%s\" must be 1 to %zu letters, digits, _ and -", name, path, max);
            goto term;
        }
        if (!json_object_is_type(entry, json_type_object)) {
            log_error(&logger, "The agent \"%s\" in \"%s\" must be an object", name, path);
            goto term;
        }
        char *where = string_printf("the agent \"%s\" in \"%s\"", name, path);
        if (where == NULL) {
            goto term;
        }
        const int bad = config_check_agent(where, entry, base_dir);
        free(where);
        if (bad) {
            goto term;
        }
        json_object_object_add(agents, name, json_object_get(entry));
        json_object_object_add(agent_files, name, json_object_new_string(path));
        debug("loaded agent %s from %s\n", name, path);
    }
    bool seen = false;
    for (size_t i = 0, n = json_object_array_length(loaded_files); i < n && !seen; i++) {
        seen = strcmp(json_object_get_string(json_object_array_get_idx(loaded_files, i)), path) == 0;
    }
    if (!seen) {
        json_object_array_add(loaded_files, json_object_new_string(path));
    }
    result = 0;
term:
    json_object_put(obj);
    free(text);
    free(base_dir);
    free(path);
    debug_return(result);
}

/** @brief How deeply this chewie is nested as a subagent: 0 when it isn't one. */
static int agent_depth(void) {
    const char *s = getenv(ENV_KEY_AGENT_DEPTH);
    const int depth = s != NULL ? atoi(s) : 0;
    return depth > 0 ? depth : 0;
}

/** @brief The directory part of an absolute file name. */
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

/** @brief Copy a file name with the characters glob() treats specially escaped, so it matches only itself. */
static char *escape_glob(const char *s) {
    char *out = malloc(strlen(s) * 2 + 1);
    if (out == NULL) {
        return NULL;
    }
    char *p = out;
    for (; *s != '\0'; s++) {
        if (strchr("*?[]\\", *s) != NULL) {
            *p++ = '\\';
        }
        *p++ = *s;
    }
    *p = '\0';
    return out;
}

/** @brief Set up the agent objects the first time they're needed. */
static int init(void) {
    if (agents != NULL) {
        return 0;
    }
    agents = json_object_new_object();
    agent_files = json_object_new_object();
    loaded_files = json_object_new_array();
    given = json_object_new_object();
    if (agents == NULL || agent_files == NULL || loaded_files == NULL || given == NULL) {
        log_error(&logger, "Error creating new JSON object");
        free_agents();
        return 1;
    }
    atexit(free_agents);
    return 0;
}

static void free_agents(void) {
    json_object_put(agents);
    json_object_put(agent_files);
    json_object_put(loaded_files);
    json_object_put(given);
    agents = agent_files = loaded_files = given = NULL;
}

/** @brief The path of the running chewie, so a subagent runs the same one. */
static char *self_path(void) {
    char buf[PATH_MAX];
#ifdef __APPLE__
    uint32_t size = sizeof(buf);
    if (_NSGetExecutablePath(buf, &size) == 0) {
        char *path = realpath(buf, NULL);
        if (path != NULL) {
            return path;
        }
    }
#else
    const ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n > 0) {
        buf[n] = '\0';
        return strdup(buf);
    }
#endif
    /* Run it the way it was run; execvp() looks a bare name up in PATH. */
    return strdup(program_name != NULL ? program_name : "chewie");
}

static char *string_printf(const char *format, ...) {
    va_list ap;
    va_start(ap, format);
    char *s = NULL;
    if (vasprintf(&s, format, ap) < 0) {
        s = NULL;
    }
    va_end(ap);
    return s;
}
