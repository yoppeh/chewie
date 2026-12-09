/**
 * @file mcp.c
 * @author Warren Mann (warren@nonvol.io)
 * @brief Model Context Protocol client, which gives the model the tools of MCP servers.
 * @version 0.1.0
 * @date 2026-12-08
 * @copyright Copyright (c) 2026
 * @details
 * See mcp.h. Messages are JSON-RPC 2.0. A stdio server is a child process
 * that reads one message per line on its stdin and writes one per line on its
 * stdout; what it writes on stderr is kept, so the end of it can be shown if
 * the server fails. An HTTP server gets each message in a POST, and answers
 * with JSON or with an event stream that carries the response. Requests are
 * made one at a time, and requests the server makes of chewie are answered
 * only for ping.
 */

#define _GNU_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <curl/curl.h>
#include <json-c/json.h>

#include "chewie.h"
#include "file.h"
#include "mcp.h"
#include "setting.h"

/** @brief The protocol version chewie asks for. */
#define MCP_PROTOCOL_VERSION    "2025-06-18"
/** @brief Seconds to wait for a server to start and list its tools, unless its "timeout" is longer. */
#define MCP_START_TIMEOUT       120
/** @brief How much of the end of a stdio server's stderr is kept. */
#define MCP_STDERR_TAIL         2048
/** @brief The longest tool name the providers take. */
#define MCP_TOOL_NAME_MAX       64
/** @brief The longest tool description OpenAI takes, in bytes. */
#define MCP_DESCRIPTION_MAX     1024
/** @brief JSON-RPC error code for a method that isn't supported. */
#define JSONRPC_METHOD_NOT_FOUND -32601

/** @brief A growable, NUL-terminated string. */
typedef struct buffer_t {
    char *s;
    size_t len;
    size_t cap;
} buffer_t;

/** @brief A connection to one server. */
typedef struct mcp_server_t {
    char *name;
    bool http;                  // Streamable HTTP, rather than a child process over stdio.
    bool alive;                 // Started and initialized, and hasn't failed since.
    int timeout;                // Seconds to wait for any response, or 0 to wait as long as a tool takes.
    long next_id;               // The id of the next request.
    json_object *allowed;       // The "tools" array: the only tools to give the model, or NULL for all.
    /* stdio */
    pid_t pid;
    int in_fd;                  // The server's stdin.
    int out_fd;                 // The server's stdout.
    int err_fd;                 // The server's stderr.
    buffer_t out;               // What the server has written on stdout that hasn't been read as a message yet.
    char err_tail[MCP_STDERR_TAIL + 1]; // The end of what the server has written on stderr.
    size_t err_len;
    /* HTTP */
    char *url;
    struct curl_slist *headers; // The user's headers.
    char *session_id;           // Mcp-Session-Id, once the server gives one.
    char protocol_version[32];  // The version the server agreed to.
} mcp_server_t;

/** @brief A tool given to the model. */
typedef struct mcp_tool_t {
    char *exposed;              // The name the model sees.
    char *name;                 // The server's name for it.
    char *description;
    mcp_server_t *server;
} mcp_tool_t;

static mcp_server_t **servers = NULL;
static size_t server_count = 0;
static mcp_tool_t *tools = NULL;
static size_t tool_count = 0;
static bool exit_registered = false;

static int add_tool(mcp_server_t *s, json_object *tool, json_object *settings_tools);
static int buffer_append(buffer_t *b, const char *s, size_t len);
static int check_server(const char *name, json_object *entry, const char *source);
static void drain_stderr(mcp_server_t *s);
static char *expand_env(const char *server, const char *s);
static void fail_server(mcp_server_t *s, const char *what);
static void free_server(mcp_server_t *s);
static int http_post(mcp_server_t *s, json_object *message, long id, int timeout, json_object **response);
static int initialize(mcp_server_t *s);
static int list_tools(mcp_server_t *s, json_object *settings_tools);
static json_object *make_message(long id, const char *method, json_object *params);
static long long now_ms(void);
static json_object *parse_messages(const char *body, bool event_stream);
static int request(mcp_server_t *s, const char *method, json_object *params, int timeout, json_object **result, char **error);
static char *result_text(json_object *result);
static int send_notification(mcp_server_t *s, const char *method);
static mcp_server_t *server_new(const char *name, json_object *entry);
static int stdio_read_response(mcp_server_t *s, long id, int timeout, json_object **response);
static int stdio_send(mcp_server_t *s, json_object *message);
static int stdio_start(mcp_server_t *s, json_object *entry);
static char *sanitize(const char *s);
static char *string_printf(const char *format, ...) __attribute__((format(printf, 1, 2)));
static char *utf8_truncate(const char *s, size_t max);

int mcp_servers_add(json_object *servers_obj, json_object *value, const char *source) {
    debug_enter();
    json_object *inner = NULL;
    if (!json_object_is_type(value, json_type_object)) {
        log_error(&logger, "The MCP servers in %s must be a JSON object", source);
        debug_return(1);
    }
    if (json_object_object_get_ex(value, "mcpServers", &inner)) {
        if (!json_object_is_type(inner, json_type_object)) {
            log_error(&logger, "\"mcpServers\" in %s must be an object", source);
            debug_return(1);
        }
        value = inner;
    }
    json_object_object_foreach(value, name, entry) {
        if (check_server(name, entry, source)) {
            debug_return(1);
        }
    }
    json_object_object_foreach(value, name2, entry2) {
        json_object *copy = NULL;
        if (json_object_deep_copy(entry2, &copy, NULL) != 0) {
            log_error(&logger, "Error copying the MCP server \"%s\"", name2);
            debug_return(1);
        }
        json_object_object_add(servers_obj, name2, copy);
    }
    debug_return(0);
}

int mcp_servers_add_text(json_object *servers_obj, const char *value) {
    debug_enter();
    const char *p = value;
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') {
        p++;
    }
    char *text = NULL;
    char *source = NULL;
    int result = 1;
    if (*p == '{') {
        source = strdup("--mcp");
    } else {
        text = file_read(value);
        if (text == NULL) {
            log_error(&logger, "Unable to read the MCP server file \"%s\" given with --mcp", value);
            debug_return(1);
        }
        p = text;
        source = string_printf("\"%s\"", value);
    }
    enum json_tokener_error err = json_tokener_success;
    json_object *obj = json_tokener_parse_verbose(p, &err);
    if (obj == NULL || err != json_tokener_success) {
        log_error(&logger, "The MCP servers in %s aren't valid JSON: %s", source != NULL ? source : value, json_tokener_error_desc(err));
        goto term;
    }
    result = mcp_servers_add(servers_obj, obj, source != NULL ? source : value);
term:
    json_object_put(obj);
    free(text);
    free(source);
    debug_return(result);
}

int mcp_start(json_object *settings) {
    debug_enter();
    json_object *servers_obj = NULL;
    if (!json_object_object_get_ex(settings, SETTING_KEY_MCP_SERVERS, &servers_obj) || json_object_object_length(servers_obj) == 0) {
        debug_return(0);
    }
    if (!exit_registered) {
        atexit(mcp_stop);
        exit_registered = true;
    }
    /* A server that exits makes writing to it raise SIGPIPE, which would end chewie. */
    signal(SIGPIPE, SIG_IGN);
    curl_global_init(CURL_GLOBAL_DEFAULT);
    json_object *settings_tools = NULL;
    if (!json_object_object_get_ex(settings, SETTING_KEY_TOOLS, &settings_tools) || !json_object_is_type(settings_tools, json_type_array)) {
        settings_tools = json_object_new_array();
        if (settings_tools == NULL) {
            log_error(&logger, "Error creating new JSON object");
            debug_return(1);
        }
        json_object_object_add(settings, SETTING_KEY_TOOLS, settings_tools);
    }
    const size_t n = (size_t)json_object_object_length(servers_obj);
    servers = calloc(n, sizeof(*servers));
    if (servers == NULL) {
        log_error(&logger, "Error allocating memory for MCP servers");
        debug_return(1);
    }
    /* Start every stdio server and send it initialize before waiting on any, so slow starters (npx, uvx) start together. */
    json_object_object_foreach(servers_obj, name, entry) {
        json_object *disabled = NULL;
        if (json_object_object_get_ex(entry, "disabled", &disabled) && json_object_get_boolean(disabled)) {
            debug("MCP server %s is disabled\n", name);
            continue;
        }
        mcp_server_t *s = server_new(name, entry);
        if (s == NULL) {
            log_error(&logger, "Error allocating memory for MCP server \"%s\"", name);
            debug_return(1);
        }
        servers[server_count++] = s;
        if (s->http) {
            continue;
        }
        if (stdio_start(s, entry) == 0) {
            json_object *params = json_object_new_object();
            json_object *client_info = json_object_new_object();
            json_object_object_add(params, "protocolVersion", json_object_new_string(MCP_PROTOCOL_VERSION));
            json_object_object_add(params, "capabilities", json_object_new_object());
            json_object_object_add(client_info, "name", json_object_new_string("chewie"));
            char version[32];
            snprintf(version, sizeof(version), "%d.%d.%d", VERSION_MAJOR, VERSION_MINOR, VERSION_REV);
            json_object_object_add(client_info, "version", json_object_new_string(version));
            json_object_object_add(params, "clientInfo", client_info);
            json_object *message = make_message(s->next_id++, "initialize", params);
            if (stdio_send(s, message) != 0) {
                fail_server(s, "didn't take the initialize request");
            }
            json_object_put(message);
        }
    }
    for (size_t i = 0; i < server_count; i++) {
        mcp_server_t *s = servers[i];
        if (s->http || s->pid > 0) {
            if (initialize(s) == 0 && list_tools(s, settings_tools) != 0) {
                debug_return(1);
            }
        }
    }
    debug("MCP tools: %s\n", json_object_to_json_string_ext(settings_tools, JSON_C_TO_STRING_PLAIN));
    if (json_object_array_length(settings_tools) == 0) {
        json_object_object_del(settings, SETTING_KEY_TOOLS);
    }
    debug_return(0);
}

bool mcp_has_tool(const char *name) {
    if (name == NULL || strncmp(name, MCP_TOOL_PREFIX, strlen(MCP_TOOL_PREFIX)) != 0) {
        return false;
    }
    for (size_t i = 0; i < tool_count; i++) {
        if (strcmp(tools[i].exposed, name) == 0) {
            return true;
        }
    }
    return false;
}

char *mcp_call_tool(const char *name, json_object *args) {
    debug_enter();
    mcp_tool_t *tool = NULL;
    for (size_t i = 0; i < tool_count; i++) {
        if (strcmp(tools[i].exposed, name) == 0) {
            tool = &tools[i];
            break;
        }
    }
    if (tool == NULL) {
        debug_return(string_printf("Error: there is no tool named \"%s\"", name));
    }
    if (!tool->server->alive) {
        debug_return(string_printf("Error: the MCP server \"%s\" isn't running", tool->server->name));
    }
    json_object *arguments = NULL;
    if (json_object_is_type(args, json_type_object)) {
        arguments = json_object_get(args);
    } else if (json_object_is_type(args, json_type_string)) {
        /* OpenAI's API gives the arguments as a string of JSON. An empty one means none. */
        const char *text = json_object_get_string(args);
        if (text[strspn(text, " \t\r\n")] == '\0') {
            arguments = json_object_new_object();
        } else {
            arguments = json_tokener_parse(text);
            if (!json_object_is_type(arguments, json_type_object)) {
                json_object_put(arguments);
                debug_return(string_printf("Error: the arguments must be a JSON object, not %s", text));
            }
        }
    } else {
        arguments = json_object_new_object();
    }
    json_object *params = json_object_new_object();
    json_object_object_add(params, "name", json_object_new_string(tool->name));
    json_object_object_add(params, "arguments", arguments);
    json_object *result = NULL;
    char *error = NULL;
    if (request(tool->server, "tools/call", params, tool->server->timeout, &result, &error) != 0) {
        char *text = string_printf("Error: %s", error != NULL ? error : "the tool call failed");
        free(error);
        debug_return(text);
    }
    char *text = result_text(result);
    json_object_put(result);
    debug("MCP tool %s returned: %s\n", name, text);
    debug_return(text);
}

void mcp_print_tools(void) {
    debug_enter();
    if (tool_count == 0) {
        printf("No MCP tools.\n");
        debug_return();
    }
    printf("MCP tools:\n");
    for (size_t i = 0; i < tool_count; i++) {
        /* Only the first line of the description. */
        const char *d = tools[i].description != NULL ? tools[i].description : "";
        const size_t len = strcspn(d, "\n");
        printf("    %s%s%.*s\n", tools[i].exposed, len > 0 ? " - " : "", (int)len, d);
    }
    debug_return();
}

void mcp_stop(void) {
    debug_enter();
    for (size_t i = 0; i < server_count; i++) {
        free_server(servers[i]);
    }
    free(servers);
    servers = NULL;
    server_count = 0;
    for (size_t i = 0; i < tool_count; i++) {
        free(tools[i].exposed);
        free(tools[i].name);
        free(tools[i].description);
    }
    free(tools);
    tools = NULL;
    tool_count = 0;
    debug_return();
}

/**
 * @brief Check one server description.
 * @return 0 if it's fine, 1 after reporting what isn't.
 */
static int check_server(const char *name, json_object *entry, const char *source) {
    if (name[0] == '\0') {
        log_error(&logger, "An MCP server in %s has an empty name", source);
        return 1;
    }
    if (!json_object_is_type(entry, json_type_object)) {
        log_error(&logger, "The MCP server \"%s\" in %s must be an object", name, source);
        return 1;
    }
    static const struct {
        const char *key;
        json_type type;
    } keys[] = {
        {"type", json_type_string},
        {"command", json_type_string},
        {"args", json_type_array},
        {"env", json_type_object},
        {"cwd", json_type_string},
        {"url", json_type_string},
        {"headers", json_type_object},
        {"disabled", json_type_boolean},
        {"tools", json_type_array},
        {"timeout", json_type_int},
    };
    json_object_object_foreach(entry, key, value) {
        size_t i = 0;
        while (i < sizeof(keys) / sizeof(keys[0]) && strcmp(keys[i].key, key) != 0) {
            i++;
        }
        if (i == sizeof(keys) / sizeof(keys[0])) {
            /* Other programs' files may carry their own settings, such as "autoApprove". */
            debug("ignoring \"%s\" in MCP server %s\n", key, name);
            continue;
        }
        if (!json_object_is_type(value, keys[i].type)) {
            log_error(&logger, "\"%s\" of the MCP server \"%s\" in %s must be %s", key, name, source, keys[i].type == json_type_string ? "a string" : keys[i].type == json_type_array ? "an array" : keys[i].type == json_type_object ? "an object" : keys[i].type == json_type_boolean ? "true or false" : "a whole number");
            return 1;
        }
        if (keys[i].type == json_type_array) {
            for (size_t j = 0, n = json_object_array_length(value); j < n; j++) {
                if (!json_object_is_type(json_object_array_get_idx(value, j), json_type_string)) {
                    log_error(&logger, "\"%s\" of the MCP server \"%s\" in %s must hold only strings", key, name, source);
                    return 1;
                }
            }
        } else if (keys[i].type == json_type_object) {
            json_object_object_foreach(value, k, v) {
                if (!json_object_is_type(v, json_type_string)) {
                    log_error(&logger, "\"%s.%s\" of the MCP server \"%s\" in %s must be a string", key, k, name, source);
                    return 1;
                }
            }
        } else if (strcmp(key, "timeout") == 0) {
            const int64_t t = json_object_get_int64(value);
            if (t < 1 || t > INT_MAX / 1000) {
                log_error(&logger, "\"timeout\" of the MCP server \"%s\" in %s must be a whole number of seconds from 1 to %d", name, source, INT_MAX / 1000);
                return 1;
            }
        }
    }
    json_object *type_obj = NULL;
    const char *type = json_object_object_get_ex(entry, "type", &type_obj) ? json_object_get_string(type_obj) : NULL;
    const bool has_url = json_object_object_get_ex(entry, "url", NULL);
    const bool has_command = json_object_object_get_ex(entry, "command", NULL);
    if (type == NULL) {
        type = has_url && !has_command ? "http" : "stdio";
    }
    if (strcmp(type, "stdio") == 0) {
        if (!has_command) {
            log_error(&logger, "The MCP server \"%s\" in %s needs a \"command\"", name, source);
            return 1;
        }
    } else if (strcmp(type, "http") == 0 || strcmp(type, "streamable-http") == 0 || strcmp(type, "streamableHttp") == 0) {
        if (!has_url) {
            log_error(&logger, "The MCP server \"%s\" in %s needs a \"url\"", name, source);
            return 1;
        }
    } else if (strcmp(type, "sse") == 0) {
        log_error(&logger, "The MCP server \"%s\" in %s uses the old SSE transport, which chewie doesn't support. Most servers also take \"type\": \"http\" at a URL ending in /mcp.", name, source);
        return 1;
    } else {
        log_error(&logger, "The MCP server \"%s\" in %s has an unknown \"type\": \"%s\" (it must be \"stdio\" or \"http\")", name, source, type);
        return 1;
    }
    return 0;
}

/** @brief Make a server from its checked description, not yet started. */
static mcp_server_t *server_new(const char *name, json_object *entry) {
    mcp_server_t *s = calloc(1, sizeof(*s));
    if (s == NULL) {
        return NULL;
    }
    s->name = strdup(name);
    s->pid = -1;
    s->in_fd = s->out_fd = s->err_fd = -1;
    s->next_id = 1;
    json_object *value = NULL;
    const char *type = json_object_object_get_ex(entry, "type", &value) ? json_object_get_string(value) : NULL;
    s->http = type != NULL ? strcmp(type, "stdio") != 0 : json_object_object_get_ex(entry, "url", NULL) && !json_object_object_get_ex(entry, "command", NULL);
    if (json_object_object_get_ex(entry, "timeout", &value)) {
        s->timeout = json_object_get_int(value);
    }
    if (json_object_object_get_ex(entry, "tools", &value)) {
        s->allowed = json_object_get(value);
    }
    if (s->http) {
        s->url = expand_env(name, json_object_get_string(json_object_object_get(entry, "url")));
        if (s->url == NULL) {
            /* expand_env() said why; the server is left out. */
            return s;
        }
        json_object *headers = NULL;
        if (json_object_object_get_ex(entry, "headers", &headers)) {
            json_object_object_foreach(headers, key, val) {
                char *v = expand_env(name, json_object_get_string(val));
                if (v == NULL) {
                    free(s->url);
                    s->url = NULL;
                    return s;
                }
                char *header = string_printf("%s: %s", key, v);
                free(v);
                if (header != NULL) {
                    s->headers = curl_slist_append(s->headers, header);
                    free(header);
                }
            }
        }
    }
    return s;
}

/**
 * @brief Start a stdio server's process.
 * @return 0 on success, 1 after reporting the failure.
 */
static int stdio_start(mcp_server_t *s, json_object *entry) {
    json_object *args = NULL;
    json_object *env = NULL;
    json_object *value = NULL;
    size_t argc = json_object_object_get_ex(entry, "args", &args) ? json_object_array_length(args) : 0;
    char **argv = calloc(argc + 2, sizeof(char *));
    char *cwd = NULL;
    char **env_names = NULL;
    char **env_values = NULL;
    size_t envc = 0;
    int in_pipe[2] = {-1, -1};
    int out_pipe[2] = {-1, -1};
    int err_pipe[2] = {-1, -1};
    int result = 1;
    if (argv == NULL) {
        log_error(&logger, "Error allocating memory for MCP server \"%s\"", s->name);
        return 1;
    }
    /* Expand ${VAR} in everything before forking, so a missing variable is reported here. */
    if ((argv[0] = expand_env(s->name, json_object_get_string(json_object_object_get(entry, "command")))) == NULL) {
        goto term;
    }
    for (size_t i = 0; i < argc; i++) {
        if ((argv[i + 1] = expand_env(s->name, json_object_get_string(json_object_array_get_idx(args, i)))) == NULL) {
            goto term;
        }
    }
    if (json_object_object_get_ex(entry, "cwd", &value) && (cwd = expand_env(s->name, json_object_get_string(value))) == NULL) {
        goto term;
    }
    if (json_object_object_get_ex(entry, "env", &env)) {
        const size_t n = (size_t)json_object_object_length(env);
        env_names = calloc(n + 1, sizeof(char *));
        env_values = calloc(n + 1, sizeof(char *));
        if (env_names == NULL || env_values == NULL) {
            log_error(&logger, "Error allocating memory for MCP server \"%s\"", s->name);
            goto term;
        }
        json_object_object_foreach(env, key, val) {
            env_names[envc] = strdup(key);
            env_values[envc] = expand_env(s->name, json_object_get_string(val));
            envc++;
            if (env_names[envc - 1] == NULL || env_values[envc - 1] == NULL) {
                goto term;
            }
        }
    }
    if (pipe(in_pipe) != 0 || pipe(out_pipe) != 0 || pipe(err_pipe) != 0) {
        log_warn(&logger, "MCP server \"%s\" wasn't started: %s", s->name, strerror(errno));
        goto term;
    }
    /* Keep these out of every other server chewie starts; dup2() clears it on the child's own stdin, stdout and stderr. */
    const int fds[] = {in_pipe[0], in_pipe[1], out_pipe[0], out_pipe[1], err_pipe[0], err_pipe[1]};
    for (size_t i = 0; i < sizeof(fds) / sizeof(fds[0]); i++) {
        fcntl(fds[i], F_SETFD, FD_CLOEXEC);
    }
    fflush(stdout);
    fflush(stderr);
    pid_t pid = fork();
    if (pid < 0) {
        log_warn(&logger, "MCP server \"%s\" wasn't started: %s", s->name, strerror(errno));
        goto term;
    }
    if (pid == 0) {
        dup2(in_pipe[0], STDIN_FILENO);
        dup2(out_pipe[1], STDOUT_FILENO);
        dup2(err_pipe[1], STDERR_FILENO);
        /* chewie ignores SIGPIPE, and an ignored signal stays ignored across exec. */
        signal(SIGPIPE, SIG_DFL);
        for (size_t i = 0; i < envc; i++) {
            setenv(env_names[i], env_values[i], 1);
        }
        if (cwd != NULL && chdir(cwd) != 0) {
            dprintf(STDERR_FILENO, "Unable to change to the directory \"%s\": %s\n", cwd, strerror(errno));
            _exit(127);
        }
        execvp(argv[0], argv);
        dprintf(STDERR_FILENO, "Unable to run \"%s\": %s\n", argv[0], strerror(errno));
        _exit(127);
    }
    debug("started MCP server %s, pid %d: %s\n", s->name, (int)pid, argv[0]);
    s->pid = pid;
    s->in_fd = in_pipe[1];
    s->out_fd = out_pipe[0];
    s->err_fd = err_pipe[0];
    in_pipe[1] = out_pipe[0] = err_pipe[0] = -1;
    fcntl(s->out_fd, F_SETFL, fcntl(s->out_fd, F_GETFL) | O_NONBLOCK);
    fcntl(s->err_fd, F_SETFL, fcntl(s->err_fd, F_GETFL) | O_NONBLOCK);
    result = 0;
term:
    for (int i = 0; i < 2; i++) {
        if (in_pipe[i] >= 0) close(in_pipe[i]);
        if (out_pipe[i] >= 0) close(out_pipe[i]);
        if (err_pipe[i] >= 0) close(err_pipe[i]);
    }
    for (size_t i = 0; i <= argc; i++) {
        free(argv[i]);
    }
    free(argv);
    free(cwd);
    for (size_t i = 0; i < envc; i++) {
        free(env_names[i]);
        free(env_values[i]);
    }
    free(env_names);
    free(env_values);
    return result;
}

/**
 * @brief Finish starting a server: get its answer to initialize, which a stdio server has already been sent, or send it to an HTTP server, then tell it initialization is done.
 * @return 0 on success, 1 after reporting the failure and leaving the server out.
 */
static int initialize(mcp_server_t *s) {
    const int timeout = s->timeout > MCP_START_TIMEOUT ? s->timeout : MCP_START_TIMEOUT;
    json_object *response = NULL;
    int r = 1;
    if (s->http) {
        if (s->url == NULL) {
            return 1;
        }
        json_object *params = json_object_new_object();
        json_object *client_info = json_object_new_object();
        json_object_object_add(params, "protocolVersion", json_object_new_string(MCP_PROTOCOL_VERSION));
        json_object_object_add(params, "capabilities", json_object_new_object());
        json_object_object_add(client_info, "name", json_object_new_string("chewie"));
        char version[32];
        snprintf(version, sizeof(version), "%d.%d.%d", VERSION_MAJOR, VERSION_MINOR, VERSION_REV);
        json_object_object_add(client_info, "version", json_object_new_string(version));
        json_object_object_add(params, "clientInfo", client_info);
        const long id = s->next_id++;
        json_object *message = make_message(id, "initialize", params);
        r = http_post(s, message, id, timeout, &response);
        json_object_put(message);
        if (r != 0) {
            /* http_post() said why. */
            free(s->url);
            s->url = NULL;
            return 1;
        }
    } else {
        if (s->pid <= 0) {
            return 1;
        }
        r = stdio_read_response(s, 1, timeout, &response);
        if (r != 0) {
            fail_server(s, r == 2 ? "didn't answer in time" : "stopped while starting");
            return 1;
        }
    }
    json_object *error = NULL;
    json_object *result = NULL;
    if (json_object_object_get_ex(response, "error", &error)) {
        json_object *message = json_object_object_get(error, "message");
        log_warn(&logger, "MCP server \"%s\" wasn't started: it refused to initialize: %s", s->name, message != NULL ? json_object_get_string(message) : json_object_to_json_string(error));
        json_object_put(response);
        if (!s->http) {
            fail_server(s, NULL);
        }
        return 1;
    }
    json_object *version = NULL;
    if (json_object_object_get_ex(response, "result", &result) && json_object_object_get_ex(result, "protocolVersion", &version)) {
        snprintf(s->protocol_version, sizeof(s->protocol_version), "%s", json_object_get_string(version));
    } else {
        snprintf(s->protocol_version, sizeof(s->protocol_version), "%s", MCP_PROTOCOL_VERSION);
    }
    debug("MCP server %s initialized: %s\n", s->name, json_object_to_json_string_ext(result, JSON_C_TO_STRING_PLAIN));
    json_object_put(response);
    s->alive = true;
    if (send_notification(s, "notifications/initialized") != 0) {
        return 1;
    }
    return 0;
}

/**
 * @brief Ask a server for its tools and add them.
 * @return 0 on success, even if the server failed, which is reported; 1 if memory ran out.
 */
static int list_tools(mcp_server_t *s, json_object *settings_tools) {
    const int timeout = s->timeout > MCP_START_TIMEOUT ? s->timeout : MCP_START_TIMEOUT;
    char *cursor = NULL;
    do {
        json_object *params = json_object_new_object();
        if (cursor != NULL) {
            json_object_object_add(params, "cursor", json_object_new_string(cursor));
            free(cursor);
            cursor = NULL;
        }
        json_object *result = NULL;
        char *error = NULL;
        if (request(s, "tools/list", params, timeout, &result, &error) != 0) {
            log_warn(&logger, "MCP server \"%s\" didn't list its tools: %s", s->name, error != NULL ? error : "unknown error");
            free(error);
            return 0;
        }
        json_object *list = NULL;
        if (json_object_object_get_ex(result, "tools", &list) && json_object_is_type(list, json_type_array)) {
            for (size_t i = 0, n = json_object_array_length(list); i < n; i++) {
                if (add_tool(s, json_object_array_get_idx(list, i), settings_tools) != 0) {
                    json_object_put(result);
                    return 1;
                }
            }
        }
        json_object *next = NULL;
        if (json_object_object_get_ex(result, "nextCursor", &next) && json_object_is_type(next, json_type_string) && json_object_get_string_len(next) > 0) {
            cursor = strdup(json_object_get_string(next));
        }
        json_object_put(result);
    } while (cursor != NULL);
    return 0;
}

/**
 * @brief Add one of a server's tools, unless its "tools" setting leaves it out or the name is taken.
 * @return 0 on success, 1 if memory ran out.
 */
static int add_tool(mcp_server_t *s, json_object *tool, json_object *settings_tools) {
    json_object *value = NULL;
    if (!json_object_object_get_ex(tool, "name", &value) || !json_object_is_type(value, json_type_string)) {
        debug("MCP server %s listed a tool without a name\n", s->name);
        return 0;
    }
    const char *name = json_object_get_string(value);
    if (s->allowed != NULL) {
        bool found = false;
        for (size_t i = 0, n = json_object_array_length(s->allowed); i < n && !found; i++) {
            found = strcmp(json_object_get_string(json_object_array_get_idx(s->allowed, i)), name) == 0;
        }
        if (!found) {
            debug("MCP tool %s of %s isn't in its \"tools\"\n", name, s->name);
            return 0;
        }
    }
    char *server_part = sanitize(s->name);
    char *tool_part = sanitize(name);
    char *exposed = server_part != NULL && tool_part != NULL ? string_printf(MCP_TOOL_PREFIX "%s__%s", server_part, tool_part) : NULL;
    free(server_part);
    free(tool_part);
    if (exposed == NULL) {
        log_error(&logger, "Error allocating memory for an MCP tool");
        return 1;
    }
    if (strlen(exposed) > MCP_TOOL_NAME_MAX) {
        exposed[MCP_TOOL_NAME_MAX] = '\0';
    }
    /* The name may be taken by another tool, after the names are cut down to what the providers take. */
    for (size_t i = 0, n = json_object_array_length(settings_tools); i < n; i++) {
        json_object *function = NULL;
        json_object *other = json_object_array_get_idx(settings_tools, i);
        if (!json_object_object_get_ex(other, "function", &function)) {
            function = other;
        }
        const char *other_name = json_object_get_string(json_object_object_get(function, "name"));
        if (other_name != NULL && strcmp(other_name, exposed) == 0) {
            log_warn(&logger, "Leaving out the tool \"%s\" of the MCP server \"%s\", since another tool has the name %s", name, s->name, exposed);
            free(exposed);
            return 0;
        }
    }
    const char *description = NULL;
    if (json_object_object_get_ex(tool, "description", &value) && json_object_is_type(value, json_type_string)) {
        description = json_object_get_string(value);
    } else if (json_object_object_get_ex(tool, "title", &value) && json_object_is_type(value, json_type_string)) {
        description = json_object_get_string(value);
    }
    json_object *schema = NULL;
    if (json_object_object_get_ex(tool, "inputSchema", &value) && json_object_is_type(value, json_type_object)) {
        if (json_object_deep_copy(value, &schema, NULL) != 0) {
            schema = NULL;
        }
    }
    if (schema == NULL) {
        schema = json_object_new_object();
        json_object_object_add(schema, "type", json_object_new_string("object"));
    }
    /* OpenAI refuses an object schema without properties. */
    if (!json_object_object_get_ex(schema, "properties", NULL)) {
        json_object_object_add(schema, "properties", json_object_new_object());
    }
    mcp_tool_t *grown = realloc(tools, (tool_count + 1) * sizeof(*tools));
    if (grown == NULL) {
        free(exposed);
        json_object_put(schema);
        log_error(&logger, "Error allocating memory for an MCP tool");
        return 1;
    }
    tools = grown;
    mcp_tool_t *t = &tools[tool_count++];
    t->exposed = exposed;
    t->name = strdup(name);
    t->description = description != NULL ? utf8_truncate(description, MCP_DESCRIPTION_MAX) : NULL;
    t->server = s;
    json_object *function = json_object_new_object();
    json_object_object_add(function, "name", json_object_new_string(exposed));
    json_object_object_add(function, "description", json_object_new_string(t->description != NULL ? t->description : ""));
    json_object_object_add(function, "parameters", schema);
    json_object *entry = json_object_new_object();
    json_object_object_add(entry, "type", json_object_new_string("function"));
    json_object_object_add(entry, "function", function);
    json_object_array_add(settings_tools, entry);
    debug("added MCP tool %s\n", exposed);
    return 0;
}

/**
 * @brief Send a request and wait for its result.
 * @param params The request's params, which this takes over.
 * @param timeout Seconds to wait, or 0 to wait as long as it takes.
 * @param result Set to the result, which the caller releases, on success.
 * @param error Set to an allocated description of the failure, on failure, which the caller frees. It may be left NULL.
 * @return 0 on success, 1 on failure.
 */
static int request(mcp_server_t *s, const char *method, json_object *params, int timeout, json_object **result, char **error) {
    *result = NULL;
    *error = NULL;
    const long id = s->next_id++;
    json_object *message = make_message(id, method, params);
    json_object *response = NULL;
    if (message == NULL) {
        *error = strdup("out of memory");
        return 1;
    }
    int r = 0;
    if (s->http) {
        r = http_post(s, message, id, timeout, &response);
        if (r != 0) {
            *error = string_printf("the MCP server \"%s\" didn't answer properly; see the message above", s->name);
        }
    } else {
        r = stdio_send(s, message);
        if (r == 0) {
            r = stdio_read_response(s, id, timeout, &response);
            if (r == 2) {
                *error = string_printf("the MCP server \"%s\" didn't answer within %d seconds", s->name, timeout);
            }
        }
        if (r != 0 && r != 2) {
            fail_server(s, "stopped");
            *error = string_printf("the MCP server \"%s\" stopped", s->name);
        }
    }
    json_object_put(message);
    if (r != 0) {
        return 1;
    }
    json_object *value = NULL;
    if (json_object_object_get_ex(response, "error", &value)) {
        json_object *msg = json_object_object_get(value, "message");
        *error = strdup(msg != NULL ? json_object_get_string(msg) : json_object_to_json_string(value));
        json_object_put(response);
        return 1;
    }
    if (!json_object_object_get_ex(response, "result", &value)) {
        *error = string_printf("the MCP server \"%s\" answered without a result", s->name);
        json_object_put(response);
        return 1;
    }
    *result = json_object_get(value);
    json_object_put(response);
    return 0;
}

/**
 * @brief Send a notification, which has no response.
 * @return 0 on success, 1 after reporting the failure.
 */
static int send_notification(mcp_server_t *s, const char *method) {
    json_object *message = make_message(0, method, NULL);
    int r = 0;
    if (s->http) {
        r = http_post(s, message, 0, MCP_START_TIMEOUT, NULL);
        if (r != 0) {
            s->alive = false;
        }
    } else if (stdio_send(s, message) != 0) {
        fail_server(s, "stopped");
        r = 1;
    }
    json_object_put(message);
    return r;
}

/**
 * @brief Make a JSON-RPC message.
 * @param id The request's id, or 0 for a notification.
 * @param params The params, which this takes over, or NULL for none.
 */
static json_object *make_message(long id, const char *method, json_object *params) {
    json_object *message = json_object_new_object();
    if (message == NULL) {
        json_object_put(params);
        return NULL;
    }
    json_object_object_add(message, "jsonrpc", json_object_new_string("2.0"));
    if (id != 0) {
        json_object_object_add(message, "id", json_object_new_int64(id));
    }
    json_object_object_add(message, "method", json_object_new_string(method));
    if (params != NULL) {
        json_object_object_add(message, "params", params);
    }
    return message;
}

/**
 * @brief Write a message to a stdio server, as one line.
 * @return 0 on success, 1 if the server can't take it.
 */
static int stdio_send(mcp_server_t *s, json_object *message) {
    if (s->in_fd < 0) {
        return 1;
    }
    const char *text = json_object_to_json_string_ext(message, JSON_C_TO_STRING_PLAIN | JSON_C_TO_STRING_NOSLASHESCAPE);
    debug("to MCP server %s: %s\n", s->name, text);
    const size_t len = strlen(text);
    char *line = malloc(len + 2);
    if (line == NULL) {
        return 1;
    }
    memcpy(line, text, len);
    line[len] = '\n';
    line[len + 1] = '\0';
    size_t done = 0;
    int result = 0;
    while (done < len + 1) {
        /* Keep reading stderr while writing, so a server that logs a lot can't block on it and stop reading. */
        struct pollfd fds[2] = {{.fd = s->in_fd, .events = POLLOUT}, {.fd = s->err_fd, .events = POLLIN}};
        if (poll(fds, s->err_fd >= 0 ? 2 : 1, -1) < 0) {
            if (errno == EINTR) {
                continue;
            }
            result = 1;
            break;
        }
        if (fds[1].revents != 0) {
            drain_stderr(s);
        }
        if (fds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) {
            result = 1;
            break;
        }
        if (fds[0].revents & POLLOUT) {
            ssize_t w = write(s->in_fd, line + done, len + 1 - done);
            if (w < 0) {
                if (errno == EINTR || errno == EAGAIN) {
                    continue;
                }
                result = 1;
                break;
            }
            done += (size_t)w;
        }
    }
    free(line);
    return result;
}

/**
 * @brief Read messages from a stdio server until the response to a request comes, answering the server's own requests and passing over its notifications.
 * @param timeout Seconds to wait, or 0 to wait as long as it takes.
 * @param response Set to the response, which the caller releases, on success.
 * @return 0 on success, 1 if the server stopped or wrote something that isn't JSON-RPC, 2 on a timeout.
 */
static int stdio_read_response(mcp_server_t *s, long id, int timeout, json_object **response) {
    *response = NULL;
    const long long deadline = timeout > 0 ? now_ms() + (long long)timeout * 1000 : 0;
    while (1) {
        char *nl = s->out.s != NULL ? memchr(s->out.s, '\n', s->out.len) : NULL;
        if (nl != NULL) {
            *nl = '\0';
            const size_t line_len = (size_t)(nl - s->out.s);
            json_object *message = NULL;
            /* Servers aren't meant to write anything else on stdout, but some print a banner; skip lines that aren't JSON objects. */
            if (line_len > 0 && s->out.s[line_len - 1] == '\r') {
                s->out.s[line_len - 1] = '\0';
            }
            debug("from MCP server %s: %s\n", s->name, s->out.s);
            message = json_tokener_parse(s->out.s);
            memmove(s->out.s, nl + 1, s->out.len - line_len - 1);
            s->out.len -= line_len + 1;
            s->out.s[s->out.len] = '\0';
            if (!json_object_is_type(message, json_type_object)) {
                json_object_put(message);
                continue;
            }
            json_object *msg_id = NULL;
            json_object *method = NULL;
            const bool has_id = json_object_object_get_ex(message, "id", &msg_id) && msg_id != NULL;
            if (json_object_object_get_ex(message, "method", &method)) {
                if (has_id) {
                    /* A request from the server. chewie offers no capabilities, so only ping is answered. */
                    json_object *reply = json_object_new_object();
                    json_object_object_add(reply, "jsonrpc", json_object_new_string("2.0"));
                    json_object_object_add(reply, "id", json_object_get(msg_id));
                    if (strcmp(json_object_get_string(method), "ping") == 0) {
                        json_object_object_add(reply, "result", json_object_new_object());
                    } else {
                        json_object *error = json_object_new_object();
                        json_object_object_add(error, "code", json_object_new_int(JSONRPC_METHOD_NOT_FOUND));
                        json_object_object_add(error, "message", json_object_new_string("chewie doesn't support this method"));
                        json_object_object_add(reply, "error", error);
                    }
                    stdio_send(s, reply);
                    json_object_put(reply);
                }
                json_object_put(message);
                continue;
            }
            if (has_id && json_object_get_int64(msg_id) == id) {
                *response = message;
                return 0;
            }
            json_object_put(message);
            continue;
        }
        int wait = -1;
        if (deadline > 0) {
            const long long left = deadline - now_ms();
            if (left <= 0) {
                return 2;
            }
            wait = left > INT_MAX ? INT_MAX : (int)left;
        }
        struct pollfd fds[2] = {{.fd = s->out_fd, .events = POLLIN}, {.fd = s->err_fd, .events = POLLIN}};
        const int r = poll(fds, s->err_fd >= 0 ? 2 : 1, wait);
        if (r < 0) {
            if (errno == EINTR) {
                continue;
            }
            return 1;
        }
        if (fds[1].revents != 0) {
            drain_stderr(s);
        }
        if (fds[0].revents != 0) {
            char chunk[65536];
            ssize_t n = read(s->out_fd, chunk, sizeof(chunk));
            if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) {
                drain_stderr(s);
                return 1;
            }
            if (n > 0 && buffer_append(&s->out, chunk, (size_t)n) != 0) {
                return 1;
            }
        }
    }
}

/** @brief Read what a stdio server has written on stderr, keeping the end of it. */
static void drain_stderr(mcp_server_t *s) {
    char chunk[4096];
    while (s->err_fd >= 0) {
        ssize_t n = read(s->err_fd, chunk, sizeof(chunk));
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            if (n == 0) {
                close(s->err_fd);
                s->err_fd = -1;
            }
            return;
        }
        debug("stderr of MCP server %s: %.*s\n", s->name, (int)n, chunk);
        if ((size_t)n >= MCP_STDERR_TAIL) {
            memcpy(s->err_tail, chunk + n - MCP_STDERR_TAIL, MCP_STDERR_TAIL);
            s->err_len = MCP_STDERR_TAIL;
        } else {
            if (s->err_len + (size_t)n > MCP_STDERR_TAIL) {
                const size_t drop = s->err_len + (size_t)n - MCP_STDERR_TAIL;
                memmove(s->err_tail, s->err_tail + drop, s->err_len - drop);
                s->err_len -= drop;
            }
            memcpy(s->err_tail + s->err_len, chunk, (size_t)n);
            s->err_len += (size_t)n;
        }
        s->err_tail[s->err_len] = '\0';
    }
}

/**
 * @brief Report that a stdio server failed, with the end of its stderr, and stop it.
 * @param what What went wrong, or NULL if that has been reported already.
 */
static void fail_server(mcp_server_t *s, const char *what) {
    drain_stderr(s);
    if (what != NULL) {
        /* The last few lines of stderr usually say why. */
        const char *tail = s->err_tail;
        size_t len = s->err_len;
        while (len > 0 && (tail[len - 1] == '\n' || tail[len - 1] == '\r' || tail[len - 1] == ' ')) {
            len--;
        }
        if (len > 0) {
            log_warn(&logger, "MCP server \"%s\" %s. It said:\n%.*s", s->name, what, (int)len, tail);
        } else {
            log_warn(&logger, "MCP server \"%s\" %s", s->name, what);
        }
    }
    s->alive = false;
    if (s->in_fd >= 0) {
        close(s->in_fd);
        s->in_fd = -1;
    }
}

/** @brief Collects an HTTP response's body. */
static size_t http_write(void *contents, size_t size, size_t nmemb, void *user_data) {
    return buffer_append((buffer_t *)user_data, contents, size * nmemb) == 0 ? size * nmemb : 0;
}

/** @brief Picks Mcp-Session-Id out of an HTTP response's headers. */
static size_t http_header(char *line, size_t size, size_t nitems, void *user_data) {
    mcp_server_t *s = user_data;
    const size_t len = size * nitems;
    static const char name[] = "mcp-session-id:";
    if (len > sizeof(name) - 1 && strncasecmp(line, name, sizeof(name) - 1) == 0) {
        const char *v = line + sizeof(name) - 1;
        size_t vlen = len - (sizeof(name) - 1);
        while (vlen > 0 && (*v == ' ' || *v == '\t')) {
            v++;
            vlen--;
        }
        while (vlen > 0 && (v[vlen - 1] == '\r' || v[vlen - 1] == '\n' || v[vlen - 1] == ' ')) {
            vlen--;
        }
        free(s->session_id);
        s->session_id = strndup(v, vlen);
    }
    return len;
}

/**
 * @brief POST a message to an HTTP server.
 * @param id The request's id, or 0 for a notification, whose answer is ignored.
 * @param timeout Seconds to wait, or 0 to wait as long as it takes.
 * @param response For a request, set to the response, which the caller releases.
 * @return 0 on success, 1 after reporting the failure.
 */
static int http_post(mcp_server_t *s, json_object *message, long id, int timeout, json_object **response) {
    if (response != NULL) {
        *response = NULL;
    }
    CURL *curl = curl_easy_init();
    if (curl == NULL) {
        log_warn(&logger, "Unable to reach the MCP server \"%s\": curl didn't start", s->name);
        return 1;
    }
    struct curl_slist *headers = NULL;
    headers = curl_slist_append(headers, "Content-Type: application/json");
    headers = curl_slist_append(headers, "Accept: application/json, text/event-stream");
    char *h = NULL;
    if (s->session_id != NULL && (h = string_printf("Mcp-Session-Id: %s", s->session_id)) != NULL) {
        headers = curl_slist_append(headers, h);
        free(h);
    }
    if (s->protocol_version[0] != '\0' && (h = string_printf("MCP-Protocol-Version: %s", s->protocol_version)) != NULL) {
        headers = curl_slist_append(headers, h);
        free(h);
    }
    for (struct curl_slist *u = s->headers; u != NULL; u = u->next) {
        headers = curl_slist_append(headers, u->data);
    }
    const char *body = json_object_to_json_string_ext(message, JSON_C_TO_STRING_PLAIN | JSON_C_TO_STRING_NOSLASHESCAPE);
    debug("to MCP server %s: %s\n", s->name, body);
    buffer_t reply = {0};
    curl_easy_setopt(curl, CURLOPT_URL, s->url);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, http_write);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &reply);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, http_header);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, s);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    if (timeout > 0) {
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, (long)timeout);
    }
    int result = 1;
    CURLcode res = curl_easy_perform(curl);
    long status = 0;
    char *content_type = NULL;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    curl_easy_getinfo(curl, CURLINFO_CONTENT_TYPE, &content_type);
    debug("from MCP server %s (HTTP %ld, %s): %s\n", s->name, status, content_type != NULL ? content_type : "no content type", reply.s != NULL ? reply.s : "");
    if (res != CURLE_OK) {
        log_warn(&logger, "Unable to reach the MCP server \"%s\" at %s: %s", s->name, s->url, curl_easy_strerror(res));
        goto term;
    }
    if (status == 401 || status == 403) {
        log_warn(&logger, "The MCP server \"%s\" refused chewie (HTTP %ld). It may need a token in \"headers\", such as \"Authorization\": \"Bearer ${TOKEN}\"; chewie can't sign in with OAuth.", s->name, status);
        goto term;
    }
    if (status < 200 || status >= 300) {
        log_warn(&logger, "The MCP server \"%s\" answered with HTTP %ld%s%.*s", s->name, status, reply.s != NULL ? ": " : "", 500, reply.s != NULL ? reply.s : "");
        goto term;
    }
    if (id == 0 || response == NULL) {
        result = 0;
        goto term;
    }
    const bool event_stream = content_type != NULL && strncasecmp(content_type, "text/event-stream", 17) == 0;
    json_object *messages = parse_messages(reply.s != NULL ? reply.s : "", event_stream);
    for (size_t i = 0, n = json_object_array_length(messages); i < n; i++) {
        json_object *m = json_object_array_get_idx(messages, i);
        json_object *msg_id = NULL;
        if (!json_object_object_get_ex(m, "method", NULL) && json_object_object_get_ex(m, "id", &msg_id) && msg_id != NULL && json_object_get_int64(msg_id) == id) {
            *response = json_object_get(m);
            break;
        }
    }
    json_object_put(messages);
    if (*response == NULL) {
        log_warn(&logger, "The MCP server \"%s\" didn't answer the request", s->name);
        goto term;
    }
    result = 0;
term:
    free(reply.s);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
    return result;
}

/**
 * @brief Get the JSON-RPC messages in an HTTP response body: one message or an array of them, or an event stream whose events each carry one.
 * @return New array of messages, possibly empty.
 */
static json_object *parse_messages(const char *body, bool event_stream) {
    json_object *messages = json_object_new_array();
    if (!event_stream) {
        json_object *obj = json_tokener_parse(body);
        if (json_object_is_type(obj, json_type_array)) {
            for (size_t i = 0, n = json_object_array_length(obj); i < n; i++) {
                json_object_array_add(messages, json_object_get(json_object_array_get_idx(obj, i)));
            }
            json_object_put(obj);
        } else if (json_object_is_type(obj, json_type_object)) {
            json_object_array_add(messages, obj);
        } else {
            json_object_put(obj);
        }
        return messages;
    }
    /* Each event's data lines are joined with newlines; a blank line ends the event. */
    buffer_t data = {0};
    const char *p = body;
    while (1) {
        const char *end = p + strcspn(p, "\n");
        size_t len = (size_t)(end - p);
        if (len > 0 && p[len - 1] == '\r') {
            len--;
        }
        if (len == 0) {
            if (data.len > 0) {
                json_object *obj = json_tokener_parse(data.s);
                if (json_object_is_type(obj, json_type_object)) {
                    json_object_array_add(messages, obj);
                } else {
                    json_object_put(obj);
                }
                data.len = 0;
                data.s[0] = '\0';
            }
        } else if (len >= 5 && strncmp(p, "data:", 5) == 0) {
            const char *v = p + 5;
            size_t vlen = len - 5;
            if (vlen > 0 && *v == ' ') {
                v++;
                vlen--;
            }
            if (data.len > 0) {
                buffer_append(&data, "\n", 1);
            }
            buffer_append(&data, v, vlen);
        }
        if (*end == '\0') {
            break;
        }
        p = end + 1;
    }
    if (data.len > 0) {
        json_object *obj = json_tokener_parse(data.s);
        if (json_object_is_type(obj, json_type_object)) {
            json_object_array_add(messages, obj);
        } else {
            json_object_put(obj);
        }
    }
    free(data.s);
    return messages;
}

/**
 * @brief Turn a tools/call result into text for the model.
 * @return Allocated text, or NULL if memory runs out.
 */
static char *result_text(json_object *result) {
    buffer_t b = {0};
    json_object *value = NULL;
    const bool is_error = json_object_object_get_ex(result, "isError", &value) && json_object_get_boolean(value);
    if (is_error) {
        buffer_append(&b, "Error: ", 7);
    }
    json_object *content = NULL;
    size_t parts = 0;
    if (json_object_object_get_ex(result, "content", &content) && json_object_is_type(content, json_type_array)) {
        for (size_t i = 0, n = json_object_array_length(content); i < n; i++) {
            json_object *item = json_object_array_get_idx(content, i);
            const char *type = json_object_get_string(json_object_object_get(item, "type"));
            char *text = NULL;
            if (type == NULL) {
                continue;
            }
            if (strcmp(type, "text") == 0) {
                const char *t = json_object_get_string(json_object_object_get(item, "text"));
                text = strdup(t != NULL ? t : "");
            } else if (strcmp(type, "image") == 0 || strcmp(type, "audio") == 0) {
                const char *mime = json_object_get_string(json_object_object_get(item, "mimeType"));
                text = string_printf("[%s%s%s%s left out: chewie passes only text to the model]", strcmp(type, "image") == 0 ? "an image" : "audio", mime != NULL ? " (" : "", mime != NULL ? mime : "", mime != NULL ? ")" : "");
            } else if (strcmp(type, "resource") == 0) {
                json_object *resource = json_object_object_get(item, "resource");
                const char *t = json_object_get_string(json_object_object_get(resource, "text"));
                const char *uri = json_object_get_string(json_object_object_get(resource, "uri"));
                text = t != NULL ? strdup(t) : string_printf("[a binary resource%s%s left out]", uri != NULL ? ": " : "", uri != NULL ? uri : "");
            } else if (strcmp(type, "resource_link") == 0) {
                const char *uri = json_object_get_string(json_object_object_get(item, "uri"));
                const char *name = json_object_get_string(json_object_object_get(item, "name"));
                text = string_printf("[resource link: %s%s%s]", uri != NULL ? uri : "", name != NULL ? " " : "", name != NULL ? name : "");
            } else {
                continue;
            }
            if (text == NULL) {
                free(b.s);
                return NULL;
            }
            if (parts++ > 0) {
                buffer_append(&b, "\n", 1);
            }
            buffer_append(&b, text, strlen(text));
            free(text);
        }
    }
    /* A tool that returns only structured content still gets it to the model. */
    if (parts == 0 && json_object_object_get_ex(result, "structuredContent", &value) && value != NULL) {
        const char *t = json_object_to_json_string_ext(value, JSON_C_TO_STRING_PLAIN | JSON_C_TO_STRING_NOSLASHESCAPE);
        buffer_append(&b, t, strlen(t));
        parts++;
    }
    if (parts == 0) {
        const char *t = is_error ? "the tool failed without saying why" : "(the tool returned nothing)";
        buffer_append(&b, t, strlen(t));
    }
    if (b.s == NULL) {
        return strdup("");
    }
    return b.s;
}

/** @brief Stop a server and free it. */
static void free_server(mcp_server_t *s) {
    if (s == NULL) {
        return;
    }
    if (s->http) {
        /* Let the server end the session, if it keeps one. */
        if (s->alive && s->session_id != NULL && s->url != NULL) {
            CURL *curl = curl_easy_init();
            if (curl != NULL) {
                struct curl_slist *headers = NULL;
                char *h = string_printf("Mcp-Session-Id: %s", s->session_id);
                if (h != NULL) {
                    headers = curl_slist_append(headers, h);
                    free(h);
                }
                for (struct curl_slist *u = s->headers; u != NULL; u = u->next) {
                    headers = curl_slist_append(headers, u->data);
                }
                curl_easy_setopt(curl, CURLOPT_URL, s->url);
                curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, "DELETE");
                curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
                curl_easy_setopt(curl, CURLOPT_TIMEOUT, 5L);
                curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
                curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, http_write);
                buffer_t ignored = {0};
                curl_easy_setopt(curl, CURLOPT_WRITEDATA, &ignored);
                curl_easy_perform(curl);
                free(ignored.s);
                curl_slist_free_all(headers);
                curl_easy_cleanup(curl);
            }
        }
    } else if (s->pid > 0) {
        /* Closing stdin asks the server to exit; give it a moment, then SIGTERM, then SIGKILL. */
        if (s->in_fd >= 0) {
            close(s->in_fd);
            s->in_fd = -1;
        }
        const int signals[] = {0, SIGTERM, SIGKILL};
        for (size_t i = 0; i < sizeof(signals) / sizeof(signals[0]); i++) {
            if (signals[i] != 0) {
                kill(s->pid, signals[i]);
            }
            const long long deadline = now_ms() + 1000;
            pid_t r = 0;
            while ((r = waitpid(s->pid, NULL, WNOHANG)) == 0 && now_ms() < deadline) {
                drain_stderr(s);
                struct timespec ts = {.tv_sec = 0, .tv_nsec = 10 * 1000 * 1000};
                nanosleep(&ts, NULL);
            }
            if (r != 0) {
                break;
            }
        }
        debug("stopped MCP server %s\n", s->name);
    }
    if (s->out_fd >= 0) {
        close(s->out_fd);
    }
    if (s->err_fd >= 0) {
        close(s->err_fd);
    }
    free(s->out.s);
    free(s->url);
    curl_slist_free_all(s->headers);
    free(s->session_id);
    json_object_put(s->allowed);
    free(s->name);
    free(s);
}

/**
 * @brief Replace ${VAR} with the variable's value, and ${VAR:-default} with the value or, if it's unset or empty, the default.
 * @param server The server, for the error message.
 * @return Allocated string, or NULL after reporting a variable that isn't set and has no default.
 */
static char *expand_env(const char *server, const char *s) {
    buffer_t b = {0};
    if (s == NULL) {
        s = "";
    }
    buffer_append(&b, "", 0);
    while (*s != '\0') {
        const char *start = strstr(s, "${");
        const char *end = start != NULL ? strchr(start + 2, '}') : NULL;
        if (start == NULL || end == NULL) {
            buffer_append(&b, s, strlen(s));
            break;
        }
        buffer_append(&b, s, (size_t)(start - s));
        const char *inner = start + 2;
        const char *sep = strstr(inner, ":-");
        if (sep != NULL && sep > end) {
            sep = NULL;
        }
        char *name = strndup(inner, (size_t)((sep != NULL ? sep : end) - inner));
        const char *value = name != NULL ? getenv(name) : NULL;
        if (value != NULL && value[0] == '\0' && sep != NULL) {
            value = NULL;
        }
        if (value != NULL) {
            buffer_append(&b, value, strlen(value));
        } else if (sep != NULL) {
            buffer_append(&b, sep + 2, (size_t)(end - sep - 2));
        } else {
            log_warn(&logger, "MCP server \"%s\" wasn't started: the environment variable %s isn't set", server, name != NULL ? name : "");
            free(name);
            free(b.s);
            return NULL;
        }
        free(name);
        s = end + 1;
    }
    return b.s;
}

/** @brief Make a name fit for a tool name, which may hold only letters, digits, _ and -. */
static char *sanitize(const char *s) {
    char *r = strdup(s);
    if (r == NULL) {
        return NULL;
    }
    for (char *p = r; *p != '\0'; p++) {
        const char c = *p;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) {
            *p = '_';
        }
    }
    return r;
}

/** @brief Copy at most max bytes of s, without splitting a UTF-8 character. */
static char *utf8_truncate(const char *s, size_t max) {
    size_t len = strlen(s);
    if (len > max) {
        len = max;
        /* Back up over continuation bytes to the start of the character that doesn't fit. */
        while (len > 0 && ((unsigned char)s[len] & 0xC0) == 0x80) {
            len--;
        }
    }
    return strndup(s, len);
}

static int buffer_append(buffer_t *b, const char *s, size_t len) {
    if (b->len + len + 1 > b->cap) {
        size_t cap = b->cap > 0 ? b->cap : 256;
        while (cap < b->len + len + 1) {
            cap *= 2;
        }
        char *n = realloc(b->s, cap);
        if (n == NULL) {
            log_error(&logger, "Error allocating memory");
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

static long long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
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
