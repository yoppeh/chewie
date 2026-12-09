/**
 * @file function.c
 * @author Warren Mann (warren@nonvol.io)
 * @brief Functions: commands the model can run as tools.
 * @version 0.1.0
 * @date 2024-05-25
 * @copyright Copyright (c) 2024
 * @details
 * See function.h. A command is run directly with execvp(), never through a
 * shell, so a value the model gives can't add arguments or commands of its
 * own; it can only fill in the arguments the function's description sets up.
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
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <json-c/json.h>

#include "chewie.h"
#include "agent.h"
#include "file.h"
#include "function.h"
#include "mcp.h"
#include "setting.h"

/** @brief Seconds a function may run when its description doesn't give a "timeout". */
#define FUNCTION_TIMEOUT_DEFAULT    60
/** @brief The most a function's output may be before the rest is left out, in bytes. */
#define FUNCTION_OUTPUT_MAX         (256 * 1024)
/** @brief How much of the end of a function's stderr is kept to explain a failure. */
#define FUNCTION_STDERR_TAIL        2048
/** @brief The longest tool name the providers take. */
#define FUNCTION_NAME_MAX           64
/** @brief The longest tool description OpenAI takes, in bytes. */
#define FUNCTION_DESCRIPTION_MAX    1024

/** @brief A growable, NUL-terminated string. */
typedef struct buffer_t {
    char *s;
    size_t len;
    size_t cap;
} buffer_t;

/** @brief Functions given to the model, by name, as they were described. */
static json_object *functions = NULL;

static int append(buffer_t *b, const char *s, size_t len);
static int check_function(const char *name, json_object *entry, const char *source);
static char *expand_home(const char *s);
static char *fill_placeholders(const char *arg, json_object *params, json_object *args, bool *omit, char **missing);
static void free_functions(void);
static long long now_ms(void);
static char *run(const char *kind, const char *name, json_object *entry, json_object *args);
static char *string_printf(const char *format, ...) __attribute__((format(printf, 1, 2)));
static char *value_text(json_object *value);

int function_add(json_object *functions_obj, json_object *value, const char *source) {
    debug_enter();
    if (!json_object_is_type(value, json_type_object)) {
        log_error(&logger, "The functions in %s must be a JSON object", source);
        debug_return(1);
    }
    json_object_object_foreach(value, name, entry) {
        if (check_function(name, entry, source)) {
            debug_return(1);
        }
    }
    json_object_object_foreach(value, name2, entry2) {
        json_object *copy = NULL;
        if (json_object_deep_copy(entry2, &copy, NULL) != 0) {
            log_error(&logger, "Error copying the function \"%s\"", name2);
            debug_return(1);
        }
        json_object_object_add(functions_obj, name2, copy);
    }
    debug_return(0);
}

int function_add_text(json_object *functions_obj, const char *value) {
    debug_enter();
    const char *p = value + strspn(value, " \t\r\n");
    char *text = NULL;
    char *source = NULL;
    int result = 1;
    if (*p == '{') {
        source = strdup("--function");
    } else {
        text = file_read(value);
        if (text == NULL) {
            log_error(&logger, "Unable to read the function file \"%s\" given with --function", value);
            debug_return(1);
        }
        p = text;
        source = string_printf("\"%s\"", value);
    }
    enum json_tokener_error err = json_tokener_success;
    json_object *obj = json_tokener_parse_verbose(p, &err);
    if (obj == NULL || err != json_tokener_success) {
        log_error(&logger, "The functions in %s aren't valid JSON: %s", source != NULL ? source : value, json_tokener_error_desc(err));
        goto term;
    }
    result = function_add(functions_obj, obj, source != NULL ? source : value);
term:
    json_object_put(obj);
    free(text);
    free(source);
    debug_return(result);
}

int function_start(json_object *settings) {
    debug_enter();
    json_object *given = NULL;
    if (!json_object_object_get_ex(settings, SETTING_KEY_FUNCTIONS, &given) || json_object_object_length(given) == 0) {
        debug_return(0);
    }
    if (functions == NULL) {
        atexit(free_functions);
    }
    json_object_put(functions);
    functions = json_object_get(given);
    /* A command that exits without reading its stdin makes writing to it raise SIGPIPE, which would end chewie. */
    signal(SIGPIPE, SIG_IGN);
    json_object *tools = NULL;
    if (!json_object_object_get_ex(settings, SETTING_KEY_TOOLS, &tools) || !json_object_is_type(tools, json_type_array)) {
        tools = json_object_new_array();
        if (tools == NULL) {
            log_error(&logger, "Error creating new JSON object");
            debug_return(1);
        }
        json_object_object_add(settings, SETTING_KEY_TOOLS, tools);
    }
    json_object_object_foreach(functions, name, entry) {
        json_object *value = NULL;
        /* The short form of the parameters becomes a JSON Schema: each parameter's own keys, less "required", which moves to the list of required ones. */
        json_object *properties = json_object_new_object();
        json_object *required = json_object_new_array();
        json_object *params = NULL;
        if (json_object_object_get_ex(entry, "parameters", &params)) {
            json_object_object_foreach(params, pname, pentry) {
                json_object *property = json_object_new_object();
                bool is_required = true;
                json_object_object_foreach(pentry, key, pvalue) {
                    if (strcmp(key, "required") == 0) {
                        is_required = json_object_get_boolean(pvalue);
                    } else {
                        json_object_object_add(property, key, json_object_get(pvalue));
                    }
                }
                if (!json_object_object_get_ex(property, "type", NULL)) {
                    json_object_object_add(property, "type", json_object_new_string("string"));
                }
                json_object_object_add(properties, pname, property);
                if (is_required) {
                    json_object_array_add(required, json_object_new_string(pname));
                }
            }
        }
        json_object *schema = json_object_new_object();
        json_object_object_add(schema, "type", json_object_new_string("object"));
        json_object_object_add(schema, "properties", properties);
        if (json_object_array_length(required) > 0) {
            json_object_object_add(schema, "required", required);
        } else {
            json_object_put(required);
        }
        const char *description = json_object_object_get_ex(entry, "description", &value) ? json_object_get_string(value) : "";
        size_t len = strlen(description);
        if (len > FUNCTION_DESCRIPTION_MAX) {
            /* Cut at the start of a UTF-8 character. */
            len = FUNCTION_DESCRIPTION_MAX;
            while (len > 0 && ((unsigned char)description[len] & 0xC0) == 0x80) {
                len--;
            }
        }
        json_object *function = json_object_new_object();
        json_object_object_add(function, "name", json_object_new_string(name));
        json_object_object_add(function, "description", json_object_new_string_len(description, (int)len));
        json_object_object_add(function, "parameters", schema);
        json_object *tool = json_object_new_object();
        json_object_object_add(tool, "type", json_object_new_string("function"));
        json_object_object_add(tool, "function", function);
        json_object_array_add(tools, tool);
        debug("added function %s\n", name);
    }
    debug_return(0);
}

char *function_invoke(const char *name, json_object *args) {
    debug_enter();
    json_object *entry = NULL;
    if (name != NULL && functions != NULL && json_object_object_get_ex(functions, name, &entry)) {
        debug_return(run("function", name, entry, args));
    }
    if (mcp_has_tool(name)) {
        debug_return(mcp_call_tool(name, args));
    }
    if (agent_has_tool(name)) {
        debug_return(agent_call(name, args));
    }
    /* The model asked for a tool it wasn't given. Say so, rather than ending the query. */
    debug_return(string_printf("Error: there is no tool named %s", name != NULL ? name : "(none)"));
}

char *function_run(const char *kind, const char *name, json_object *entry, json_object *args) {
    debug_enter();
    debug_return(run(kind, name, entry, args));
}

size_t function_print(void) {
    debug_enter();
    if (functions == NULL || json_object_object_length(functions) == 0) {
        debug_return(0);
    }
    printf("Functions:\n");
    json_object_object_foreach(functions, name, entry) {
        json_object *value = NULL;
        const char *d = json_object_object_get_ex(entry, "description", &value) ? json_object_get_string(value) : "";
        const size_t len = strcspn(d, "\n");
        printf("    %s%s%.*s\n", name, len > 0 ? " - " : "", (int)len, d);
    }
    debug_return((size_t)json_object_object_length(functions));
}

/**
 * @brief Check one function description.
 * @return 0 if it's fine, 1 after reporting what isn't.
 */
static int check_function(const char *name, json_object *entry, const char *source) {
    const size_t name_len = strlen(name);
    if (name_len == 0 || name_len > FUNCTION_NAME_MAX || strspn(name, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") != name_len) {
        log_error(&logger, "The function name \"%s\" in %s must be 1 to %d letters, digits, _ and -", name, source, FUNCTION_NAME_MAX);
        return 1;
    }
    if (strncmp(name, MCP_TOOL_PREFIX, strlen(MCP_TOOL_PREFIX)) == 0 || strncmp(name, AGENT_TOOL_PREFIX, strlen(AGENT_TOOL_PREFIX)) == 0) {
        log_error(&logger, "The function name \"%s\" in %s can't start with %s or %s, which are kept for MCP tools and agents", name, source, MCP_TOOL_PREFIX, AGENT_TOOL_PREFIX);
        return 1;
    }
    if (!json_object_is_type(entry, json_type_object)) {
        log_error(&logger, "The function \"%s\" in %s must be an object", name, source);
        return 1;
    }
    static const struct {
        const char *key;
        json_type type;
        const char *type_name;
    } keys[] = {
        {"description", json_type_string, "a string"},
        {"parameters", json_type_object, "an object"},
        {"command", json_type_string, "a string"},
        {"args", json_type_array, "an array of strings"},
        {"env", json_type_object, "an object of strings"},
        {"cwd", json_type_string, "a string"},
        {"timeout", json_type_int, "a whole number"},
    };
    json_object_object_foreach(entry, key, value) {
        size_t i = 0;
        while (i < sizeof(keys) / sizeof(keys[0]) && strcmp(keys[i].key, key) != 0) {
            i++;
        }
        if (i == sizeof(keys) / sizeof(keys[0])) {
            log_error(&logger, "Unknown setting \"%s\" in the function \"%s\" in %s", key, name, source);
            return 1;
        }
        bool ok = json_object_is_type(value, keys[i].type);
        if (ok && strcmp(key, "args") == 0) {
            for (size_t j = 0, n = json_object_array_length(value); j < n && ok; j++) {
                ok = json_object_is_type(json_object_array_get_idx(value, j), json_type_string);
            }
        } else if (ok && strcmp(key, "env") == 0) {
            json_object_object_foreach(value, k, v) {
                (void)k;
                ok = ok && json_object_is_type(v, json_type_string);
            }
        } else if (ok && strcmp(key, "timeout") == 0) {
            const int64_t t = json_object_get_int64(value);
            ok = t >= 1 && t <= INT_MAX / 1000;
        }
        if (!ok) {
            log_error(&logger, "\"%s\" of the function \"%s\" in %s must be %s%s", key, name, source, keys[i].type_name, strcmp(key, "timeout") == 0 ? " of seconds, from 1 on" : "");
            return 1;
        }
        if (strcmp(key, "parameters") == 0) {
            json_object_object_foreach(value, pname, pentry) {
                if (!json_object_is_type(pentry, json_type_object)) {
                    log_error(&logger, "The parameter \"%s\" of the function \"%s\" in %s must be an object, such as {\"type\": \"string\", \"description\": \"...\"}", pname, name, source);
                    return 1;
                }
                json_object *v = NULL;
                if ((json_object_object_get_ex(pentry, "type", &v) && !json_object_is_type(v, json_type_string)) || (json_object_object_get_ex(pentry, "description", &v) && !json_object_is_type(v, json_type_string)) || (json_object_object_get_ex(pentry, "required", &v) && !json_object_is_type(v, json_type_boolean))) {
                    log_error(&logger, "In the parameter \"%s\" of the function \"%s\" in %s, \"type\" and \"description\" must be strings and \"required\" true or false", pname, name, source);
                    return 1;
                }
            }
        }
    }
    if (!json_object_object_get_ex(entry, "command", NULL)) {
        log_error(&logger, "The function \"%s\" in %s needs a \"command\"", name, source);
        return 1;
    }
    return 0;
}

/**
 * @brief Run a function's command for one call.
 * @param kind What it is, "function" or "agent", for messages.
 * @return Allocated text for the model.
 */
static char *run(const char *kind, const char *name, json_object *entry, json_object *args) {
    json_object *arguments = NULL;
    json_object *params = NULL;
    json_object *value = NULL;
    char **argv = NULL;
    size_t argc = 0;
    char *missing = NULL;
    char *cwd = NULL;
    char *result = NULL;
    buffer_t out = {0};
    buffer_t err = {0};
    bool cut = false;
    int in_pipe[2] = {-1, -1};
    int out_pipe[2] = {-1, -1};
    int err_pipe[2] = {-1, -1};
    pid_t pid = -1;
    /* OpenAI's API gives the arguments as a string of JSON; the others as an object. */
    if (json_object_is_type(args, json_type_object)) {
        arguments = json_object_get(args);
    } else if (json_object_is_type(args, json_type_string) && json_object_get_string(args)[strspn(json_object_get_string(args), " \t\r\n")] != '\0') {
        arguments = json_tokener_parse(json_object_get_string(args));
        if (!json_object_is_type(arguments, json_type_object)) {
            result = string_printf("Error: the arguments must be a JSON object, not %s", json_object_get_string(args));
            goto term;
        }
    } else {
        arguments = json_object_new_object();
    }
    json_object_object_get_ex(entry, "parameters", &params);
    json_object *list = NULL;
    const size_t n = json_object_object_get_ex(entry, "args", &list) ? json_object_array_length(list) : 0;
    argv = calloc(n + 2, sizeof(char *));
    if (argv == NULL || (argv[argc++] = expand_home(json_object_get_string(json_object_object_get(entry, "command")))) == NULL) {
        goto term;
    }
    for (size_t i = 0; i < n; i++) {
        bool omit = false;
        char *arg = fill_placeholders(json_object_get_string(json_object_array_get_idx(list, i)), params, arguments, &omit, &missing);
        if (missing != NULL) {
            result = string_printf("Error: the %s %s needs the parameter %s", kind, name, missing);
            goto term;
        }
        if (arg == NULL) {
            goto term;
        }
        if (omit) {
            /* An optional parameter the model left out takes the whole argument it's in with it. */
            free(arg);
            continue;
        }
        argv[argc++] = arg;
    }
    if (json_object_object_get_ex(entry, "cwd", &value) && (cwd = expand_home(json_object_get_string(value))) == NULL) {
        goto term;
    }
    const int timeout = json_object_object_get_ex(entry, "timeout", &value) ? json_object_get_int(value) : FUNCTION_TIMEOUT_DEFAULT;
    const char *input = json_object_to_json_string_ext(arguments, JSON_C_TO_STRING_PLAIN | JSON_C_TO_STRING_NOSLASHESCAPE);
    debug("running %s %s: %s, stdin %s\n", kind, name, argv[0], input);
    if (pipe(in_pipe) != 0 || pipe(out_pipe) != 0 || pipe(err_pipe) != 0) {
        result = string_printf("Error: the %s %s couldn't be run: %s", kind, name, strerror(errno));
        goto term;
    }
    const int fds[] = {in_pipe[0], in_pipe[1], out_pipe[0], out_pipe[1], err_pipe[0], err_pipe[1]};
    for (size_t i = 0; i < sizeof(fds) / sizeof(fds[0]); i++) {
        fcntl(fds[i], F_SETFD, FD_CLOEXEC);
    }
    fflush(stdout);
    fflush(stderr);
    pid = fork();
    if (pid < 0) {
        result = string_printf("Error: the %s %s couldn't be run: %s", kind, name, strerror(errno));
        goto term;
    }
    if (pid == 0) {
        dup2(in_pipe[0], STDIN_FILENO);
        dup2(out_pipe[1], STDOUT_FILENO);
        dup2(err_pipe[1], STDERR_FILENO);
        /* chewie ignores SIGPIPE, and an ignored signal stays ignored across exec. */
        signal(SIGPIPE, SIG_DFL);
        json_object *env = NULL;
        if (json_object_object_get_ex(entry, "env", &env)) {
            json_object_object_foreach(env, key, val) {
                setenv(key, json_object_get_string(val), 1);
            }
        }
        if (cwd != NULL && chdir(cwd) != 0) {
            dprintf(STDERR_FILENO, "Unable to change to the directory \"%s\": %s\n", cwd, strerror(errno));
            _exit(127);
        }
        execvp(argv[0], argv);
        dprintf(STDERR_FILENO, "Unable to run \"%s\": %s\n", argv[0], strerror(errno));
        _exit(127);
    }
    close(in_pipe[0]);
    close(out_pipe[1]);
    close(err_pipe[1]);
    in_pipe[0] = out_pipe[1] = err_pipe[1] = -1;
    fcntl(in_pipe[1], F_SETFL, fcntl(in_pipe[1], F_GETFL) | O_NONBLOCK);
    /* Feed stdin and read stdout and stderr together, so a command that prints a lot before reading can't block. */
    const long long deadline = now_ms() + (long long)timeout * 1000;
    size_t written = 0;
    const size_t input_len = strlen(input);
    bool timed_out = false;
    if (input_len == 0) {
        close(in_pipe[1]);
        in_pipe[1] = -1;
    }
    while (out_pipe[0] >= 0 || err_pipe[0] >= 0) {
        const long long left = deadline - now_ms();
        if (left <= 0) {
            timed_out = true;
            break;
        }
        struct pollfd pfds[3] = {{.fd = out_pipe[0], .events = POLLIN}, {.fd = err_pipe[0], .events = POLLIN}, {.fd = in_pipe[1], .events = POLLOUT}};
        if (poll(pfds, 3, left > INT_MAX ? INT_MAX : (int)left) < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (pfds[2].revents != 0) {
            ssize_t w = write(in_pipe[1], input + written, input_len - written);
            if (w > 0) {
                written += (size_t)w;
            }
            /* Once it's all written, or the command stopped reading, close stdin so the command sees the end. */
            if (written == input_len || (w < 0 && errno != EAGAIN && errno != EINTR) || (pfds[2].revents & (POLLERR | POLLHUP))) {
                close(in_pipe[1]);
                in_pipe[1] = -1;
            }
        }
        for (int i = 0; i < 2; i++) {
            int *fd = i == 0 ? &out_pipe[0] : &err_pipe[0];
            if (pfds[i].revents == 0) {
                continue;
            }
            char chunk[16384];
            ssize_t r = read(*fd, chunk, sizeof(chunk));
            if (r < 0 && (errno == EINTR || errno == EAGAIN)) {
                continue;
            }
            if (r <= 0) {
                close(*fd);
                *fd = -1;
                continue;
            }
            if (i == 0) {
                if (out.len + (size_t)r > FUNCTION_OUTPUT_MAX) {
                    cut = true;
                    r = (ssize_t)(FUNCTION_OUTPUT_MAX - out.len);
                }
                if (r > 0 && append(&out, chunk, (size_t)r) != 0) {
                    goto term;
                }
            } else {
                if (append(&err, chunk, (size_t)r) != 0) {
                    goto term;
                }
                if (err.len > FUNCTION_STDERR_TAIL) {
                    memmove(err.s, err.s + err.len - FUNCTION_STDERR_TAIL, FUNCTION_STDERR_TAIL + 1);
                    err.len = FUNCTION_STDERR_TAIL;
                }
            }
        }
    }
    int status = 0;
    if (timed_out) {
        kill(pid, SIGKILL);
    }
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    pid = -1;
    /* stderr usually says why a command failed; trailing blank lines say nothing. */
    while (err.len > 0 && (err.s[err.len - 1] == '\n' || err.s[err.len - 1] == '\r' || err.s[err.len - 1] == ' ')) {
        err.s[--err.len] = '\0';
    }
    if (timed_out) {
        result = string_printf("Error: the %s %s didn't finish within %d seconds, so it was stopped%s%s", kind, name, timeout, err.len > 0 ? ". It said:\n" : "", err.len > 0 ? err.s : "");
    } else if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        char how[64];
        if (WIFEXITED(status)) {
            snprintf(how, sizeof(how), "exited with status %d", WEXITSTATUS(status));
        } else {
            snprintf(how, sizeof(how), "was stopped by signal %d", WIFSIGNALED(status) ? WTERMSIG(status) : 0);
        }
        result = string_printf("Error: the %s %s %s%s%s%s%s", kind, name, how, err.len > 0 ? ". It said:\n" : "", err.len > 0 ? err.s : "", out.len > 0 ? "\nIts output:\n" : "", out.len > 0 ? out.s : "");
    } else if (out.len == 0) {
        result = string_printf("(the %s printed nothing)", kind);
    } else {
        if (cut) {
            static const char note[] = "\n[the rest of the output was left out]";
            append(&out, note, sizeof(note) - 1);
        }
        result = out.s;
        out.s = NULL;
    }
    debug("%s %s returned: %s\n", kind, name, result);
term:
    if (pid > 0) {
        kill(pid, SIGKILL);
        waitpid(pid, NULL, 0);
    }
    for (int i = 0; i < 2; i++) {
        if (in_pipe[i] >= 0) close(in_pipe[i]);
        if (out_pipe[i] >= 0) close(out_pipe[i]);
        if (err_pipe[i] >= 0) close(err_pipe[i]);
    }
    if (argv != NULL) {
        for (size_t i = 0; i < argc; i++) {
            free(argv[i]);
        }
        free(argv);
    }
    free(missing);
    free(cwd);
    free(out.s);
    free(err.s);
    json_object_put(arguments);
    if (result == NULL) {
        result = string_printf("Error: the %s %s couldn't be run", kind, name);
    }
    return result;
}

/**
 * @brief Replace each {name} in an argument, where name is one of the parameters, with the model's value for it. Other braces are left alone.
 * @param omit Set if a parameter in the argument is optional and wasn't given, so the argument is left out.
 * @param missing Set to the allocated name of a required parameter that wasn't given.
 * @return The allocated argument, or NULL if memory ran out or a parameter is missing.
 */
static char *fill_placeholders(const char *arg, json_object *params, json_object *args, bool *omit, char **missing) {
    buffer_t b = {0};
    append(&b, "", 0);
    while (*arg != '\0') {
        const char *open = strchr(arg, '{');
        const char *close = open != NULL ? strchr(open + 1, '}') : NULL;
        if (open == NULL || close == NULL) {
            append(&b, arg, strlen(arg));
            break;
        }
        char *name = strndup(open + 1, (size_t)(close - open - 1));
        json_object *param = NULL;
        if (name == NULL) {
            free(b.s);
            return NULL;
        }
        if (params == NULL || !json_object_object_get_ex(params, name, &param)) {
            /* Not a parameter, such as the braces of an awk program: keep it as it is. */
            append(&b, arg, (size_t)(open - arg) + 1);
            arg = open + 1;
            free(name);
            continue;
        }
        append(&b, arg, (size_t)(open - arg));
        json_object *value = NULL;
        if (!json_object_object_get_ex(args, name, &value) || value == NULL) {
            json_object *required = NULL;
            if (json_object_object_get_ex(param, "required", &required) && !json_object_get_boolean(required)) {
                *omit = true;
                free(name);
            } else {
                *missing = name;
                free(b.s);
                return NULL;
            }
        } else {
            char *text = value_text(value);
            if (text != NULL) {
                append(&b, text, strlen(text));
                free(text);
            }
            free(name);
        }
        arg = close + 1;
    }
    return b.s;
}

/** @brief A value as an argument: a string as it is, anything else as JSON. */
static char *value_text(json_object *value) {
    if (json_object_is_type(value, json_type_string)) {
        return strdup(json_object_get_string(value));
    }
    return strdup(json_object_to_json_string_ext(value, JSON_C_TO_STRING_PLAIN | JSON_C_TO_STRING_NOSLASHESCAPE));
}

/** @brief Copy a path, with a leading ~/ standing for the home directory. */
static char *expand_home(const char *s) {
    const char *home = getenv("HOME");
    if (s != NULL && s[0] == '~' && s[1] == '/' && home != NULL) {
        return string_printf("%s%s", home, s + 1);
    }
    return strdup(s != NULL ? s : "");
}

static void free_functions(void) {
    json_object_put(functions);
    functions = NULL;
}

static int append(buffer_t *b, const char *s, size_t len) {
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
