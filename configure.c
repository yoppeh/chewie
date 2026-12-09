/**
 * @file configure.c
 * @author Warren Mann (warren@nonvol.io)
 * @brief Configure environment and setup actions.
 * @version 0.1.0
 * @date 2024-04-27
 * @copyright Copyright (c) 2024
 * @details
 * Configure according to command line arguments and environment. Uses
 * copt to parse command line arguments and json-c to store the results in
 * a JSON object. That object is then sent to the action processor to execute
 * any actions specified, such as dumping the query. The object is then passed
 * on to the API interface to be used to send the proper query to the API.
 *
 * Every option has a long form, such as --model, and the common ones also
 * have a short form, such as -m. A short form is listed in the option table
 * right before its long form, with no description, so the help text can
 * show them on one line.
 */

#define _GNU_SOURCE

#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <json-c/json_object.h>

#include "chewie.h"
#include "action.h"
#include "agent.h"
#include "api.h"
#include "config.h"
#include "configure.h"
#include "context.h"
#include "file.h"
#include "function.h"
#include "mcp.h"
#include "setting.h"
#include "copt.h"

const char *list_argument = "?";
const char *program_name = NULL;

/** @brief What the option callbacks get as their ctx. */
typedef struct option_ctx_t {
    json_object *actions_obj;
    json_object *settings_obj;
} option_ctx_t;

static int apply_agent(json_object *actions_obj, json_object *settings_obj);
static int load_agents(json_object *actions_obj, json_object *settings_obj);
static int set_missing_aih(json_object *actions_obj, json_object *settings_obj);
static int set_missing_buf(json_object *actions_obj, json_object *settings_obj);
static int set_missing_aip(json_object *actions_obj, json_object *settings_obj);
static int set_missing_ctx(json_object *actions_obj, json_object *settings_obj);
static int set_missing_nok(json_object *actions_obj, json_object *settings_obj);
static int set_missing_tools(json_object *actions_obj, json_object *settings_obj);
static int set_missing_mdl(json_object *actions_obj, json_object *settings_obj);
static int set_missing_qry(json_object *actions_obj, json_object *settings_obj);
static int set_missing_sys(json_object *actions_obj, json_object *settings_obj);
static int set_missing_tlr(json_object *actions_obj, json_object *settings_obj);
static int set_missing_adp(json_object *actions_obj, json_object *settings_obj);
static const char *settings_provider(json_object *settings_obj);
static int option_agent_validate(copt_t *option, void *ctx);
static int option_agent_depth_validate(copt_t *option, void *ctx);
static int option_buffer_validate(copt_t *option, void *ctx);
static int option_context_validate(copt_t *option, void *ctx);
static int option_embedding_model_validate(copt_t *option, void *ctx);
static int option_embeddings_validate(copt_t *option, void *ctx);
static int option_function_validate(copt_t *option, void *ctx);
static int option_help_validate(copt_t *option, void *ctx);
static int option_history_validate(copt_t *option, void *ctx);
static int option_host_validate(copt_t *option, void *ctx);
static int option_list_agents_validate(copt_t *option, void *ctx);
static int option_list_models_validate(copt_t *option, void *ctx);
static int option_load_agent_validate(copt_t *option, void *ctx);
static int option_list_providers_validate(copt_t *option, void *ctx);
static int option_list_tools_validate(copt_t *option, void *ctx);
static int option_mcp_validate(copt_t *option, void *ctx);
static int option_model_validate(copt_t *option, void *ctx);
static int option_no_context_validate(copt_t *option, void *ctx);
static int option_no_key_validate(copt_t *option, void *ctx);
static int option_provider_validate(copt_t *option, void *ctx);
static int option_query_validate(copt_t *option, void *ctx);
static int option_reset_validate(copt_t *option, void *ctx);
static int option_system_validate(copt_t *option, void *ctx);
static int option_tool_rounds_validate(copt_t *option, void *ctx);
static int option_update_validate(copt_t *option, void *ctx);
static int option_version_validate(copt_t *option, void *ctx);

/** @brief Defines an option with only a long form. */
#define LONG_OPTION(id, long_name, arg_type, desc) \
    static copt_t option_##id = {.option = long_name, .description = desc, .type = arg_type, .validate = option_##id##_validate};

/** @brief Defines an option with a short and a long form. The short form has no description, which marks it as an alias for the help text. */
#define SHORT_LONG_OPTION(id, short_name, long_name, arg_type, desc) \
    static copt_t option_##id##_short = {.option = short_name, .type = arg_type, .validate = option_##id##_validate}; \
    LONG_OPTION(id, long_name, arg_type, desc)

SHORT_LONG_OPTION(provider, "-p", "--provider", COPT_ARG_REQUIRED, "Set the AI provider. Use --list-providers to list them.")
SHORT_LONG_OPTION(model, "-m", "--model", COPT_ARG_REQUIRED, "Set the language model. Use --list-models to list them.")
LONG_OPTION(host, "--host", COPT_ARG_REQUIRED, "Set the AI provider's host URL.")
LONG_OPTION(no_key, "--no-key", COPT_ARG_NONE, "Send requests without a key, for a server that doesn't need one, such as llama.cpp's (openai, xai, deepseek and openrouter). It's kept with the host until --host is given without it.")
SHORT_LONG_OPTION(context, "-c", "--context", COPT_ARG_REQUIRED, "Set the context file path/name.")
LONG_OPTION(no_context, "--no-context", COPT_ARG_NONE, "Don't read or save a context file: the query starts a new conversation, and nothing is saved.")
SHORT_LONG_OPTION(system, "-s", "--system", COPT_ARG_REQUIRED, "Set the system prompt.")
SHORT_LONG_OPTION(query, "-q", "--query", COPT_ARG_OPTIONAL, "Set the query, given as --query=text; without one, it is read from stdin.")
SHORT_LONG_OPTION(reset, "-r", "--reset", COPT_ARG_NONE, "Reset the context file.")
SHORT_LONG_OPTION(update, "-u", "--update", COPT_ARG_NONE, "Update the context file and exit.")
LONG_OPTION(history, "--history", COPT_ARG_NONE, "Print the query/response history.")
SHORT_LONG_OPTION(buffer, "-b", "--buffer", COPT_ARG_NONE, "Buffer the response instead of printing it as it comes in.")
SHORT_LONG_OPTION(function, "-f", "--function", COPT_ARG_REQUIRED, "Give the model commands to run as tools, described in JSON or in a file. Can be given more than once; --function=\"\" leaves out the config file's functions.")
SHORT_LONG_OPTION(tool_rounds, "-t", "--tool-rounds", COPT_ARG_REQUIRED, "Set the maximum number of rounds of tool calls in one query (default 20).")
SHORT_LONG_OPTION(embeddings, "-e", "--embeddings", COPT_ARG_OPTIONAL, "Generate embeddings for the input text, given as --embeddings=text or read from stdin.")
LONG_OPTION(embedding_model, "--embedding-model", COPT_ARG_REQUIRED, "Set the language model for embeddings (openai, openrouter, copilot and google).")
LONG_OPTION(mcp, "--mcp", COPT_ARG_REQUIRED, "Give the model the tools of MCP servers, described in JSON or in a file such as .mcp.json. Can be given more than once; --mcp=\"\" leaves out the config file's servers.")
LONG_OPTION(load_agent, "--load-agent", COPT_ARG_REQUIRED, "Load agents from a file, or from the files a pattern such as ~/agents/*.json matches. Can be given more than once; --load-agent=\"\" leaves out the config file's.")
SHORT_LONG_OPTION(agent, "-a", "--agent", COPT_ARG_REQUIRED, "Run as one of the loaded agents, with its settings in place of the config file's, the context's and the environment's. Use --list-agents to list them.")
LONG_OPTION(agent_depth, "--agent-depth", COPT_ARG_REQUIRED, "Set how deeply agents may call agents (default 4). 0 gives the model no agents to call.")
LONG_OPTION(list_agents, "--list-agents", COPT_ARG_NONE, "List the loaded agents.")
LONG_OPTION(list_tools, "--list-tools", COPT_ARG_NONE, "List the tools given to the model: functions, MCP servers' tools and agents.")
LONG_OPTION(list_providers, "--list-providers", COPT_ARG_NONE, "List the available AI providers.")
LONG_OPTION(list_models, "--list-models", COPT_ARG_NONE, "List the available language models.")
SHORT_LONG_OPTION(help, "-h", "--help", COPT_ARG_NONE, "Print this help message.")
SHORT_LONG_OPTION(version, "-v", "--version", COPT_ARG_NONE, "Print the version.")

/* Each short form comes right before its long form; see the file comment. */
COPT_OPTIONS static copt_t *options[] = {
    &option_provider_short, &option_provider,
    &option_model_short, &option_model,
    &option_host,
    &option_no_key,
    &option_context_short, &option_context,
    &option_no_context,
    &option_system_short, &option_system,
    &option_query_short, &option_query,
    &option_reset_short, &option_reset,
    &option_update_short, &option_update,
    &option_history,
    &option_buffer_short, &option_buffer,
    &option_function_short, &option_function,
    &option_tool_rounds_short, &option_tool_rounds,
    &option_embeddings_short, &option_embeddings,
    &option_embedding_model,
    &option_mcp,
    &option_load_agent,
    &option_agent_short, &option_agent,
    &option_agent_depth,
    &option_list_providers,
    &option_list_models,
    &option_list_tools,
    &option_list_agents,
    &option_help_short, &option_help,
    &option_version_short, &option_version,
};

static int parse_args(json_object *actions_obj, json_object *settings_obj, int ac, char **av);

int configure(json_object *actions_obj, json_object *settings_obj, int ac, char **av) {
    debug_enter();
    program_name = av[0];
    if (parse_args(actions_obj, settings_obj, ac, av) != 0) {
        debug("configure() parse_args() failed\n");
        debug_return(1);
    }
    if (config_load()) {
        debug_return(1);
    }
    /* The agent's settings go in before the others are settled, so they win over the context's, the environment's and the config file's. */
    if (load_agents(actions_obj, settings_obj) || apply_agent(actions_obj, settings_obj)) {
        debug_return(1);
    }
    if (set_missing_ctx(actions_obj, settings_obj)) {
        debug("configure() set_missing_ctx() failed\n");
        debug_return(1);
    }
    /* The provider comes first, since the host and model defaults depend on it. */
    if (set_missing_aip(actions_obj, settings_obj) || set_missing_nok(actions_obj, settings_obj) || set_missing_aih(actions_obj, settings_obj) || set_missing_mdl(actions_obj, settings_obj) || set_missing_qry(actions_obj, settings_obj) || set_missing_sys(actions_obj, settings_obj) || set_missing_buf(actions_obj, settings_obj) || set_missing_tlr(actions_obj, settings_obj) || set_missing_adp(actions_obj, settings_obj) || set_missing_tools(actions_obj, settings_obj)) {
        debug_return(1);
    }
    const char *provider = json_object_get_string(json_object_object_get(settings_obj, SETTING_KEY_AI_PROVIDER));
    const api_interface_t *provider_interface = api_get_aip_interface(api_name_to_id(provider));
    if (provider_interface == NULL) {
        log_error(&logger, "Invalid AI provider: \"%s\"", provider != NULL ? provider : "");
        debug_return(1);
    }
    if (!provider_interface->no_key && json_object_get_boolean(json_object_object_get(settings_obj, SETTING_KEY_NO_KEY))) {
        log_error(&logger, "%s doesn't take --no-key", provider);
        debug_return(1);
    }
    if (provider_interface->configure == NULL && json_object_object_get_ex(settings_obj, SETTING_KEY_EMBEDDING_MODEL, NULL)) {
        log_error(&logger, "%s doesn't take an embedding model", provider);
        debug_return(1);
    }
    if (provider_interface->configure != NULL && provider_interface->configure(actions_obj, settings_obj) != 0) {
        debug_return(1);
    }
    debug("actions_obj = %s\n", json_object_to_json_string(actions_obj));
    if (context_set_ai_host(json_object_get_string(json_object_object_get(settings_obj, SETTING_KEY_AI_HOST)))) {
        debug_return(1);
    }
    if (context_set_ai_provider(json_object_get_string(json_object_object_get(settings_obj, SETTING_KEY_AI_PROVIDER)))) {
        debug_return(1);
    }
    if (context_set_model(json_object_get_string(json_object_object_get(settings_obj, SETTING_KEY_AI_MODEL)))) {
        debug_return(1);
    }
    debug("settings_obj = %s\n", json_object_to_json_string(settings_obj));
#ifdef DEBUG
    debug("configure() all options:\n"); debug_indent_inc();
    json_object_object_foreach(actions_obj, key, val) {
        debug("%s = \"%s\"\n", key, json_object_get_string(val));
    }
    debug_indent_dec();
#endif
    config_free();
    debug_return(0);
}

void configure_show_help(void) {
    debug_enter();
    printf("Usage: %s [options]\n", program_name);
    printf("The query is read from stdin unless --query=text is given.\n");
    printf("Options:\n");
    /* Build each option's left column, "-m, --model=VALUE", and line the descriptions up after the longest. */
    size_t n = copt_count();
    size_t width = 0;
    for (size_t i = 0; i < n; i++) {
        const copt_t *o = copt_get(i);
        if (o->option == NULL || o->description == NULL) {
            continue;
        }
        size_t w = 4 + strlen(o->option) + (o->type == COPT_ARG_REQUIRED ? 6 : o->type == COPT_ARG_OPTIONAL ? 8 : 0);
        if (w > width) {
            width = w;
        }
    }
    const copt_t *short_form = NULL;
    for (size_t i = 0; i < n; i++) {
        const copt_t *o = copt_get(i);
        if (o->option == NULL) {
            continue;
        }
        if (o->description == NULL) {
            short_form = o;
            continue;
        }
        char left[128];
        snprintf(left, sizeof(left), "%s%s%s%s", short_form != NULL ? short_form->option : "  ", short_form != NULL ? ", " : "  ", o->option, o->type == COPT_ARG_REQUIRED ? "=VALUE" : o->type == COPT_ARG_OPTIONAL ? "[=VALUE]" : "");
        printf("  %-*s  %s\n", (int)width, left, o->description);
        short_form = NULL;
    }
    printf("An option that takes a VALUE can be given as --model=name or --model name, and -m=name, -m name or -mname. An optional [=VALUE] must follow an =, as in --query=text.\n");
    printf("Defaults for these can be set in ~/.config/chewie/chewie.json.\n");
    debug_return();
}

/**
 * @brief Parse the command line into the actions and settings, reporting any error.
 * @return 0 on success, 1 on error.
 */
static int parse_args(json_object *actions_obj, json_object *settings_obj, int ac, char **av) {
    debug_enter();
    option_ctx_t ctx = {.actions_obj = actions_obj, .settings_obj = settings_obj};
    int index = 0;
    copt_t *option = NULL;
    copt_error_t err = copt_parse(ac, av, &ctx, &index, &option);
    switch (err) {
        case COPT_OK:
            break;
        case COPT_NO_MATCH:
            log_error(&logger, "Unrecognized option \"%s\". Use --help to list the options.", av[index]);
            debug_return(1);
        case COPT_MISSING_ARGUMENT:
            log_error(&logger, "Option \"%s\" requires a value", option->option);
            debug_return(1);
        case COPT_UNEXPECTED_ARGUMENT:
            log_error(&logger, "Option \"%s\" doesn't take a value", option->option);
            debug_return(1);
        case COPT_STOPPED:
            /* The callback has already reported the problem. */
            debug_return(1);
        default:
            log_error(&logger, "Error parsing the command line");
            debug_return(1);
    }
    if (index < ac) {
        log_error(&logger, "Unexpected argument \"%s\". An optional value must follow an =, as in --query=text.", av[index]);
        debug_return(1);
    }
    debug_return(0);
}

/**
 * @brief Settle --no-key, which is kept in the context with the host: given, it's saved; a host given without it clears it; otherwise the saved one applies, or else the config file's.
 * Runs before set_missing_aih(), while a host in settings_obj can only have come from --host.
 */
static int set_missing_nok(json_object *actions_obj, json_object *settings_obj) {
    (void)actions_obj;
    debug_enter();
    const bool given = json_object_object_get_ex(settings_obj, SETTING_KEY_NO_KEY, NULL);
    if (given || json_object_object_get_ex(settings_obj, SETTING_KEY_AI_HOST, NULL)) {
        json_object *value = json_object_new_boolean(given);
        context_set(SETTING_KEY_NO_KEY, value);
        json_object_put(value);
    } else if (context_get(SETTING_KEY_NO_KEY) != NULL) {
        if (json_object_get_boolean(context_get(SETTING_KEY_NO_KEY))) {
            debug("--no-key from the context\n");
            json_object_object_add(settings_obj, SETTING_KEY_NO_KEY, json_object_new_boolean(true));
        }
    } else {
        /* Only for a provider that takes it, so a top-level "no-key" in the config doesn't break the others. */
        const char *provider = settings_provider(settings_obj);
        const api_interface_t *provider_interface = api_get_aip_interface(api_name_to_id(provider));
        if (provider_interface != NULL && provider_interface->no_key && json_object_get_boolean(config_get(CONFIG_KEY_NO_KEY, provider))) {
            debug("--no-key from the config file\n");
            json_object_object_add(settings_obj, SETTING_KEY_NO_KEY, json_object_new_boolean(true));
        }
    }
    debug_return(0);
}

static int set_missing_aih(json_object *actions_obj, json_object *settings_obj) {
    (void)actions_obj;
    debug_enter();
    json_object *value;
    if (json_object_object_get_ex(settings_obj, SETTING_KEY_AI_HOST, &value)) {
        context_set_ai_host(json_object_get_string(value));
        debug("host set on command line to %s\n", json_object_get_string(value));
        debug_return(0);
    }
    char *host = NULL;
    const char *h = context_get_ai_host();
    if (h == NULL) {
        h = getenv(ENV_KEY_AI_HOST);
    }
    if (h == NULL) {
        h = json_object_get_string(config_get(CONFIG_KEY_HOST, settings_provider(settings_obj)));
    }
    if (h != NULL) {
        host = strdup(h);
        int l = strlen(host);
        if (l > 1) {
            l--;
            if (host[l] == '/') {
                host[l] = 0;
            }
        }
    } else {
        if (json_object_object_get_ex(settings_obj, SETTING_KEY_AI_PROVIDER, &value)) {
            api_id_t id = api_name_to_id(json_object_get_string(value));
            if (id == api_id_none) {
                log_error(&logger, "Invalid api name in environment variable \"%s\": \"%s\"", ENV_KEY_AI_PROVIDER, json_object_get_string(value));
                debug_return(1);
            }
            const api_interface_t *api_interface = api_get_aip_interface(id);
            host = (char *)api_interface->get_default_host();
        }
    }
    if (host != NULL) {
        debug("setting host to %s\n", host);
        json_object_object_add(settings_obj, SETTING_KEY_AI_HOST, json_object_new_string(host));
        free(host);
    } else {
        log_error(&logger, "Error setting an API backend host");
        debug_return(1);
    }
    context_set_ai_host(json_object_get_string(json_object_object_get(settings_obj, SETTING_KEY_AI_HOST)));
    debug_return(0);
}

static int set_missing_aip(json_object *actions_obj, json_object *settings_obj) {
    (void)actions_obj;
    debug_enter();
    json_object *value;
    if (json_object_object_get_ex(settings_obj, SETTING_KEY_AI_PROVIDER, &value)) {
        debug("provider set on command line to %s\n", json_object_get_string(value));
        const char *prev = context_get_ai_provider();
        if (prev != NULL && api_name_to_id(prev) != api_name_to_id(json_object_get_string(value))) {
            debug("provider changed from %s, discarding saved host and model\n", prev);
            context_clear_provider_settings();
        }
        context_set_ai_provider(json_object_get_string(value));
        debug_return(0);
    }
    api_id_t id = api_id_default;
    const char *a = context_get_ai_provider();
    if (a == NULL) {
        a = getenv(ENV_KEY_AI_PROVIDER);
    }
    if (a == NULL) {
        /* config_load() has checked that it's a valid provider. */
        a = json_object_get_string(config_get(CONFIG_KEY_PROVIDER, NULL));
    }
    if (a != NULL) {
        id = api_name_to_id(a);
        if (id == api_id_none) {
            log_error(&logger, "Invalid api name in environment variable \"%s\": \"%s\"", ENV_KEY_AI_PROVIDER, a);
            debug_return(1);
        }
    }
    const api_interface_t *api_interface = api_get_aip_interface(id);
    char *api_name = (char *)api_interface->get_api_name();
    debug("setting provider to %s\n", api_name);
    json_object_object_add(settings_obj, SETTING_KEY_AI_PROVIDER, json_object_new_string(api_name));
    context_set_ai_provider(api_name);
    debug_return(0);
}

static int set_missing_ctx(json_object *actions_obj, json_object *settings_obj) {
    debug_enter();
    char *context_fn = NULL;
    json_object *value;
    int result = 1;
    if (json_object_object_get_ex(settings_obj, SETTING_KEY_NO_CONTEXT, NULL)) {
        if (json_object_object_get_ex(settings_obj, SETTING_KEY_CONTEXT_FILENAME, NULL) || json_object_object_get_ex(actions_obj, ACTION_KEY_RESET_CONTEXT, NULL) || json_object_object_get_ex(actions_obj, ACTION_KEY_UPDATE_CONTEXT, NULL) || json_object_object_get_ex(actions_obj, ACTION_KEY_DUMP_QUERY_HISTORY, NULL)) {
            log_error(&logger, "--no-context can't be given with --context, --reset, --update or --history");
            debug_return(1);
        }
        /* A context with no file: nothing is read, and context_update() saves nothing. */
        debug("no context file\n");
        context_new(NULL);
        debug_return(0);
    }
    if (json_object_object_get_ex(settings_obj, SETTING_KEY_CONTEXT_FILENAME, &value)) {
        debug("context filename set on command line to %s\n", json_object_get_string(value));
        context_fn = strdup(json_object_get_string(value));
        result = 0;
        goto term;
    }
    if (getenv(ENV_KEY_CONTEXT_FILENAME) != NULL) {
        context_fn = strdup(getenv(ENV_KEY_CONTEXT_FILENAME));
        if (context_fn == NULL)
            debug("context filename not set in env\n");
        if (context_fn != NULL) {
            debug("setting context filename to %s from environment variable %s\n", context_fn, ENV_KEY_CONTEXT_FILENAME);
            json_object_object_add(settings_obj, SETTING_KEY_CONTEXT_FILENAME, json_object_new_string(context_fn));
            result = 0;
            goto term;
        }
    }
    const char *c = json_object_get_string(config_get(CONFIG_KEY_CONTEXT, NULL));
    if (c != NULL) {
        debug("setting context filename to %s from the config file\n", c);
        context_fn = strdup(c);
        json_object_object_add(settings_obj, SETTING_KEY_CONTEXT_FILENAME, json_object_new_string(c));
        result = 0;
        goto term;
    }
    const char *d = (char *)context_dir_default;
    const char *h = getenv("HOME");
    if (h == NULL) {
        log_error(&logger, "HOME is not set; use --context or %s to set the context file", ENV_KEY_CONTEXT_FILENAME);
        debug_return(1);
    }
    int l = strlen(h);
    l++;
    l += strlen(d);
    l++;
    l += strlen(context_fn_default);
    l++;
    context_fn = malloc(l);
    if (context_fn == NULL) {
        log_error(&logger, "Error setting context file path/name");
        debug_return(1);
    }
    strcpy(context_fn, h);
    strcat(context_fn, d);
    if (file_create_path(context_fn) != 0) {
        log_error(&logger, "Error creating default path %s for context file", context_fn);
        goto term;
    }
    strcat(context_fn, "/");
    strcat(context_fn, context_fn_default);
    debug("setting context filename to %s\n", context_fn);
    json_object_object_add(settings_obj, SETTING_KEY_CONTEXT_FILENAME, json_object_new_string(context_fn));
    result = 0;
term:
    if (json_object_object_get_ex(settings_obj, SETTING_KEY_AGENT, NULL)) {
        /* An agent's settings come from its agent file, so its context keeps only the conversation. */
        context_history_only();
    }
    if (json_object_object_get_ex(actions_obj, ACTION_KEY_RESET_CONTEXT, NULL)) {
        /* Reset without reading the old file, so --reset works even on one that can't be read. */
        debug("resetting context\n");
        context_new(context_fn);
    } else if (context_load(context_fn) != 0) {
        result = 1;
    }
    if (context_fn != NULL) {
        free(context_fn);
    }
    debug_return(result);
}

static int set_missing_mdl(json_object *actions_obj, json_object *settings_obj) {
    (void)actions_obj;
    debug_enter();
    json_object *value;
    const api_interface_t *api_interface = NULL;
    char *default_model = NULL;
    if (json_object_object_get_ex(settings_obj, SETTING_KEY_AI_MODEL, &value)) {
        debug("model is set to %s\n", json_object_get_string(value));
        debug_return(0);
    }
    const char *m = context_get_model();
    debug("model in context file is %s\n", m);
    if (m == NULL) {
        m = getenv(ENV_KEY_MODEL);
        if (m == NULL) {
            m = json_object_get_string(config_get(CONFIG_KEY_MODEL, settings_provider(settings_obj)));
        }
        if (m == NULL) {
            api_id_t id = api_id_default;
            if (json_object_object_get_ex(settings_obj, SETTING_KEY_AI_PROVIDER, &value)) {
                id = api_name_to_id(json_object_get_string(value));
                if (id == api_id_none) {
                    id = api_id_default;
                }
            }
            api_interface = api_get_aip_interface(id);
            /* get_default_model() returns an allocated copy. */
            default_model = (char *)api_interface->get_default_model();
            m = default_model;
        }
    }
    if (m == NULL) {
        log_error(&logger, "Error setting a language model");
        debug_return(1);
    }
    /* m may point into the context's current model string; both calls copy it before anything replaces that string. */
    json_object_object_add(settings_obj, SETTING_KEY_AI_MODEL, json_object_new_string(m));
    context_set_model(m);
    free(default_model);
    debug_return(0);
}

static int set_missing_qry(json_object *actions_obj, json_object *settings_obj) {
    debug_enter();
    json_object *value;
    if (json_object_object_get_ex(settings_obj, SETTING_KEY_PROMPT, &value)) {
        debug_return(0);
    }
    if (json_object_object_get_ex(actions_obj, ACTION_KEY_DUMP_QUERY_HISTORY, &value)) {
        debug_return(0);
    }
    if (json_object_object_get_ex(actions_obj, ACTION_KEY_GET_EMBEDDINGS, &value)) {
        debug_return(0);
    }
    if (json_object_object_get_ex(actions_obj, ACTION_KEY_LIST_MODELS, &value)) {
        debug_return(0);
    }
    if (json_object_object_get_ex(actions_obj, ACTION_KEY_LIST_TOOLS, &value)) {
        debug_return(0);
    }
    if (json_object_object_get_ex(actions_obj, ACTION_KEY_LIST_AGENTS, &value)) {
        debug_return(0);
    }
    json_object_object_add(actions_obj, ACTION_KEY_QUERY, NULL);
    debug_return(0);
}

static int set_missing_sys(json_object *actions_obj, json_object *settings_obj) {
    (void)actions_obj;
    debug_enter();
    json_object *value;
    if (json_object_object_get_ex(settings_obj, SETTING_KEY_SYSTEM_PROMPT, &value)) {
        context_set_system_prompt(json_object_get_string(value));
        debug_return(0);
    }
    if (context_get(SETTING_KEY_SYSTEM_PROMPT) == NULL) {
        /* None saved in the context, not even an empty one from --system="", so the config file's applies. It isn't saved, so a change to the config file takes effect. */
        const char *c = json_object_get_string(config_get(CONFIG_KEY_SYSTEM, settings_provider(settings_obj)));
        if (c != NULL && c[0] != '\0') {
            json_object_object_add(settings_obj, SETTING_KEY_SYSTEM_PROMPT, json_object_new_string(c));
        }
        debug_return(0);
    }
    const char *s = context_get_system_prompt();
    if (s == NULL) {
         debug_return(0);
    }
    json_object_object_add(settings_obj, SETTING_KEY_SYSTEM_PROMPT, json_object_new_string(s));
    free((void *)s);
    debug_return(0);
}

/** @brief Take --buffer from the config file when it isn't given. */
static int set_missing_buf(json_object *actions_obj, json_object *settings_obj) {
    (void)actions_obj;
    debug_enter();
    if (!json_object_object_get_ex(settings_obj, SETTING_KEY_BUFFERED, NULL) && json_object_get_boolean(config_get(CONFIG_KEY_BUFFER, NULL))) {
        json_object_object_add(settings_obj, SETTING_KEY_BUFFERED, json_object_new_boolean(true));
    }
    debug_return(0);
}

/** @brief Take --tool-rounds from the config file when it isn't given. */
static int set_missing_tlr(json_object *actions_obj, json_object *settings_obj) {
    (void)actions_obj;
    debug_enter();
    json_object *value = config_get(CONFIG_KEY_TOOL_ROUNDS, NULL);
    if (!json_object_object_get_ex(settings_obj, SETTING_KEY_MAX_TOOL_ROUNDS, NULL) && value != NULL) {
        /* config_load() has checked that it's from 1 to INT_MAX. */
        json_object_object_add(settings_obj, SETTING_KEY_MAX_TOOL_ROUNDS, json_object_new_int(json_object_get_int(value)));
    }
    debug_return(0);
}

/** @brief Take --agent-depth from the config file when it isn't given. */
static int set_missing_adp(json_object *actions_obj, json_object *settings_obj) {
    (void)actions_obj;
    debug_enter();
    json_object *value = config_get(CONFIG_KEY_AGENT_DEPTH, NULL);
    if (!json_object_object_get_ex(settings_obj, SETTING_KEY_AGENT_DEPTH, NULL) && value != NULL) {
        /* config_load() has checked that it's from 0 to INT_MAX. */
        json_object_object_add(settings_obj, SETTING_KEY_AGENT_DEPTH, json_object_new_int(json_object_get_int(value)));
    }
    debug_return(0);
}

/** @brief Keys under which --function and --mcp collect what they give while the command line is parsed. */
#define SETTING_KEY_FUNCTIONS_GIVEN "functions-given"
#define SETTING_KEY_MCP_GIVEN "mcp-given"
/** @brief Set when --function="" or --mcp="" leaves out the config file's. */
#define SETTING_KEY_FUNCTIONS_NONE "functions-none"
#define SETTING_KEY_MCP_NONE "mcp-none"

/** @brief Checks a set of functions or MCP servers and adds them to an object, as function_add() and mcp_servers_add() do. */
typedef int (*add_func_t)(json_object *to, json_object *value, const char *source);
/** @brief Reads --function's or --mcp's value and adds what it gives, as function_add_text() and mcp_servers_add_text() do. */
typedef int (*add_text_func_t)(json_object *to, const char *value);

/**
 * @brief Settle the functions or the MCP servers: the config file's, unless the option was given as "" or the agent doesn't inherit them, then the agent's, then those given with the option, each replacing any of the same name.
 * They aren't saved in the context, so they apply only to this run.
 * @param agent The agent being run, or NULL.
 */
static int settle_named(json_object *settings_obj, const char *setting_key, const char *given_key, const char *none_key, const char *config_key, add_func_t add, json_object *agent) {
    json_object *all = json_object_new_object();
    json_object *given = NULL;
    if (all == NULL) {
        log_error(&logger, "Error creating new JSON object");
        return 1;
    }
    json_object *inherit = NULL;
    const bool inherits = agent == NULL || !json_object_object_get_ex(agent, CONFIG_KEY_INHERIT, &inherit) || json_object_get_boolean(inherit);
    json_object *from_config = config_get(config_key, NULL);
    if (from_config != NULL && inherits && !json_object_object_get_ex(settings_obj, none_key, NULL)) {
        /* config_load() has checked them. */
        if (add(all, from_config, "the config file")) {
            json_object_put(all);
            return 1;
        }
    }
    json_object *from_agent = NULL;
    if (agent != NULL && json_object_object_get_ex(agent, config_key, &from_agent)) {
        /* agent_load() has checked them. */
        if (add(all, from_agent, "the agent")) {
            json_object_put(all);
            return 1;
        }
    }
    if (json_object_object_get_ex(settings_obj, given_key, &given)) {
        json_object_object_foreach(given, name, entry) {
            json_object_object_add(all, name, json_object_get(entry));
        }
    }
    json_object_object_del(settings_obj, given_key);
    json_object_object_del(settings_obj, none_key);
    debug("%s: %s\n", setting_key, json_object_to_json_string(all));
    json_object_object_add(settings_obj, setting_key, all);
    return 0;
}

/** @brief Settle the functions, the MCP servers and the agents the model may call: the running agent's "agents", or else every loaded agent. */
static int set_missing_tools(json_object *actions_obj, json_object *settings_obj) {
    (void)actions_obj;
    debug_enter();
    const char *agent_name = json_object_get_string(json_object_object_get(settings_obj, SETTING_KEY_AGENT));
    json_object *agent = agent_get(agent_name);
    if (settle_named(settings_obj, SETTING_KEY_FUNCTIONS, SETTING_KEY_FUNCTIONS_GIVEN, SETTING_KEY_FUNCTIONS_NONE, CONFIG_KEY_FUNCTIONS, function_add, agent) || settle_named(settings_obj, SETTING_KEY_MCP_SERVERS, SETTING_KEY_MCP_GIVEN, SETTING_KEY_MCP_NONE, CONFIG_KEY_MCP, mcp_servers_add, agent)) {
        debug_return(1);
    }
    json_object *names = NULL;
    if (agent == NULL) {
        names = agent_names();
    } else {
        names = json_object_new_array();
        json_object *list = NULL;
        if (names != NULL && json_object_object_get_ex(agent, CONFIG_KEY_AGENTS, &list)) {
            for (size_t i = 0, n = json_object_array_length(list); i < n; i++) {
                const char *name = json_object_get_string(json_object_array_get_idx(list, i));
                if (agent_get(name) == NULL) {
                    log_error(&logger, "The agent \"%s\" calls the agent \"%s\", which isn't loaded. Load it with --load-agent.", agent_name, name);
                    json_object_put(names);
                    debug_return(1);
                }
                json_object_array_add(names, json_object_new_string(name));
            }
        }
    }
    if (names == NULL) {
        log_error(&logger, "Error creating new JSON object");
        debug_return(1);
    }
    json_object_object_add(settings_obj, SETTING_KEY_AGENTS, names);
    debug_return(0);
}

/** @brief Key under which --load-agent collects the paths given while the command line is parsed. */
#define SETTING_KEY_LOAD_AGENT_GIVEN "load-agent-given"
/** @brief Set when --load-agent="" leaves out the config file's. */
#define SETTING_KEY_LOAD_AGENT_NONE "load-agent-none"

/** @brief Load the agents: the config file's "load-agent" files, unless --load-agent="" was given, then those given with --load-agent. */
static int load_agents(json_object *actions_obj, json_object *settings_obj) {
    (void)actions_obj;
    debug_enter();
    json_object *from_config = config_get(CONFIG_KEY_LOAD_AGENT, NULL);
    if (from_config != NULL && !json_object_object_get_ex(settings_obj, SETTING_KEY_LOAD_AGENT_NONE, NULL)) {
        /* config_load() has made it an array of absolute paths. */
        for (size_t i = 0, n = json_object_array_length(from_config); i < n; i++) {
            if (agent_load(json_object_get_string(json_object_array_get_idx(from_config, i)), "in the config file")) {
                debug_return(1);
            }
        }
    }
    json_object *given = NULL;
    if (json_object_object_get_ex(settings_obj, SETTING_KEY_LOAD_AGENT_GIVEN, &given)) {
        for (size_t i = 0, n = json_object_array_length(given); i < n; i++) {
            if (agent_load(json_object_get_string(json_object_array_get_idx(given, i)), "with --load-agent")) {
                debug_return(1);
            }
        }
    }
    json_object_object_del(settings_obj, SETTING_KEY_LOAD_AGENT_GIVEN);
    json_object_object_del(settings_obj, SETTING_KEY_LOAD_AGENT_NONE);
    debug_return(0);
}

/** @brief Copy an agent's setting into the settings, unless the command line gave it. */
static void take_from_agent(json_object *settings_obj, const char *setting_key, json_object *agent, const char *config_key) {
    json_object *value = NULL;
    if (!json_object_object_get_ex(settings_obj, setting_key, NULL) && json_object_object_get_ex(agent, config_key, &value)) {
        debug("%s from the agent: %s\n", setting_key, json_object_to_json_string(value));
        json_object_object_add(settings_obj, setting_key, json_object_get(value));
    }
}

/**
 * @brief Put the settings of the agent given with --agent in, as if they were given on the command line, where the command line didn't give them.
 * Its conversation is kept in a context file of its own, so running it doesn't change the provider, model or history of the usual one.
 */
static int apply_agent(json_object *actions_obj, json_object *settings_obj) {
    (void)actions_obj;
    debug_enter();
    json_object *value = NULL;
    if (!json_object_object_get_ex(settings_obj, SETTING_KEY_AGENT, &value)) {
        debug_return(0);
    }
    const char *name = json_object_get_string(value);
    json_object *agent = agent_get(name);
    if (agent == NULL) {
        log_error(&logger, "No agent named \"%s\" is loaded. Load it with --load-agent; --list-agents lists the loaded ones.", name);
        debug_return(1);
    }
    take_from_agent(settings_obj, SETTING_KEY_AI_PROVIDER, agent, CONFIG_KEY_PROVIDER);
    take_from_agent(settings_obj, SETTING_KEY_AI_MODEL, agent, CONFIG_KEY_MODEL);
    take_from_agent(settings_obj, SETTING_KEY_AI_HOST, agent, CONFIG_KEY_HOST);
    take_from_agent(settings_obj, SETTING_KEY_SYSTEM_PROMPT, agent, CONFIG_KEY_SYSTEM);
    take_from_agent(settings_obj, SETTING_KEY_MAX_TOOL_ROUNDS, agent, CONFIG_KEY_TOOL_ROUNDS);
    if (json_object_get_boolean(json_object_object_get(agent, CONFIG_KEY_NO_KEY))) {
        take_from_agent(settings_obj, SETTING_KEY_NO_KEY, agent, CONFIG_KEY_NO_KEY);
    }
    if (json_object_object_get_ex(settings_obj, SETTING_KEY_NO_CONTEXT, NULL) || json_object_object_get_ex(settings_obj, SETTING_KEY_CONTEXT_FILENAME, NULL)) {
        debug_return(0);
    }
    if (json_object_object_get_ex(agent, CONFIG_KEY_CONTEXT, NULL)) {
        take_from_agent(settings_obj, SETTING_KEY_CONTEXT_FILENAME, agent, CONFIG_KEY_CONTEXT);
        debug_return(0);
    }
    const char *home = getenv("HOME");
    if (home == NULL) {
        log_error(&logger, "HOME is not set; give the agent \"%s\" a \"context\", or use --context or --no-context", name);
        debug_return(1);
    }
    char *dir = NULL;
    char *fn = NULL;
    if (asprintf(&dir, "%s%s", home, context_dir_default) < 0 || asprintf(&fn, "%s/agent-%s.json", dir, name) < 0) {
        free(dir);
        log_error(&logger, "Error setting the agent's context file");
        debug_return(1);
    }
    if (file_create_path(dir) != 0) {
        log_error(&logger, "Error creating the directory %s for the agent's context file", dir);
        free(dir);
        free(fn);
        debug_return(1);
    }
    json_object_object_add(settings_obj, SETTING_KEY_CONTEXT_FILENAME, json_object_new_string(fn));
    free(dir);
    free(fn);
    debug_return(0);
}

/**
 * @brief Take one --function or --mcp: "" leaves out the config file's and any given before it; anything else is added.
 * @return 0 on success, 1 after reporting a problem.
 */
static int take_named(json_object *settings_obj, const char *value, const char *given_key, const char *none_key, add_text_func_t add_text) {
    json_object *given = NULL;
    if (value[0] == '\0') {
        json_object_object_add(settings_obj, none_key, json_object_new_boolean(true));
        json_object_object_del(settings_obj, given_key);
        return 0;
    }
    if (!json_object_object_get_ex(settings_obj, given_key, &given)) {
        given = json_object_new_object();
        if (given == NULL) {
            log_error(&logger, "Error creating new JSON object");
            return 1;
        }
        json_object_object_add(settings_obj, given_key, given);
    }
    return add_text(given, value);
}

/** @brief The provider settled by set_missing_aip(), or NULL before it runs. */
static const char *settings_provider(json_object *settings_obj) {
    return json_object_get_string(json_object_object_get(settings_obj, SETTING_KEY_AI_PROVIDER));
}

static int option_agent_validate(copt_t *option, void *ctx) {
    option_ctx_t *c = ctx;
    debug_enter();
    json_object_object_add(c->settings_obj, SETTING_KEY_AGENT, json_object_new_string(option->value));
    debug_return(0);
}

static int option_agent_depth_validate(copt_t *option, void *ctx) {
    option_ctx_t *c = ctx;
    debug_enter();
    char *end = NULL;
    long n = option->value != NULL ? strtol(option->value, &end, 10) : 0;
    if (option->value == NULL || option->value[0] == '\0' || *end != '\0' || n < 0 || n > INT_MAX) {
        log_error(&logger, "Invalid agent depth: \"%s\" (it must be a whole number from 0 to %d)", option->value != NULL ? option->value : "", INT_MAX);
        debug_return(1);
    }
    json_object_object_add(c->settings_obj, SETTING_KEY_AGENT_DEPTH, json_object_new_int((int)n));
    debug_return(0);
}

static int option_buffer_validate(copt_t *option, void *ctx) {
    (void)option;
    option_ctx_t *c = ctx;
    debug_enter();
    json_object_object_add(c->settings_obj, SETTING_KEY_BUFFERED, json_object_new_boolean(true));
    debug_return(0);
}

static int option_context_validate(copt_t *option, void *ctx) {
    option_ctx_t *c = ctx;
    debug_enter();
    json_object_object_add(c->settings_obj, SETTING_KEY_CONTEXT_FILENAME, json_object_new_string(option->value));
    debug_return(0);
}

static int option_embedding_model_validate(copt_t *option, void *ctx) {
    option_ctx_t *c = ctx;
    debug_enter();
    /* The context isn't loaded while options are parsed; the provider's configure() saves this to the context. */
    json_object_object_add(c->settings_obj, SETTING_KEY_EMBEDDING_MODEL, json_object_new_string(option->value));
    debug_return(0);
}

static int option_embeddings_validate(copt_t *option, void *ctx) {
    option_ctx_t *c = ctx;
    debug_enter();
    if (option->value != NULL) {
        json_object_object_add(c->settings_obj, SETTING_KEY_PROMPT, json_object_new_string(option->value));
        json_object_object_add(c->actions_obj, ACTION_KEY_GET_EMBEDDINGS, json_object_new_string(option->value));
    } else {
        json_object_object_add(c->actions_obj, ACTION_KEY_GET_EMBEDDINGS, json_object_new_boolean(true));
    }
    debug_return(0);
}

static int option_function_validate(copt_t *option, void *ctx) {
    option_ctx_t *c = ctx;
    debug_enter();
    debug_return(take_named(c->settings_obj, option->value, SETTING_KEY_FUNCTIONS_GIVEN, SETTING_KEY_FUNCTIONS_NONE, function_add_text));
}

static int option_help_validate(copt_t *option, void *ctx) {
    (void)option;
    option_ctx_t *c = ctx;
    debug_enter();
    json_object_object_add(c->actions_obj, ACTION_KEY_HELP, json_object_new_boolean(true));
    debug_return(0);
}

static int option_history_validate(copt_t *option, void *ctx) {
    (void)option;
    option_ctx_t *c = ctx;
    debug_enter();
    json_object_object_add(c->actions_obj, ACTION_KEY_DUMP_QUERY_HISTORY, json_object_new_boolean(true));
    debug_return(0);
}

static int option_host_validate(copt_t *option, void *ctx) {
    option_ctx_t *c = ctx;
    debug_enter();
    json_object_object_add(c->settings_obj, SETTING_KEY_AI_HOST, json_object_new_string(option->value));
    debug_return(0);
}

static int option_no_context_validate(copt_t *option, void *ctx) {
    (void)option;
    option_ctx_t *c = ctx;
    debug_enter();
    json_object_object_add(c->settings_obj, SETTING_KEY_NO_CONTEXT, json_object_new_boolean(true));
    debug_return(0);
}

static int option_no_key_validate(copt_t *option, void *ctx) {
    (void)option;
    option_ctx_t *c = ctx;
    debug_enter();
    json_object_object_add(c->settings_obj, SETTING_KEY_NO_KEY, json_object_new_boolean(true));
    debug_return(0);
}

static int option_list_agents_validate(copt_t *option, void *ctx) {
    (void)option;
    option_ctx_t *c = ctx;
    debug_enter();
    json_object_object_add(c->actions_obj, ACTION_KEY_LIST_AGENTS, json_object_new_boolean(true));
    debug_return(0);
}

static int option_load_agent_validate(copt_t *option, void *ctx) {
    option_ctx_t *c = ctx;
    debug_enter();
    json_object *given = NULL;
    if (option->value[0] == '\0') {
        json_object_object_add(c->settings_obj, SETTING_KEY_LOAD_AGENT_NONE, json_object_new_boolean(true));
        json_object_object_del(c->settings_obj, SETTING_KEY_LOAD_AGENT_GIVEN);
        debug_return(0);
    }
    if (!json_object_object_get_ex(c->settings_obj, SETTING_KEY_LOAD_AGENT_GIVEN, &given)) {
        given = json_object_new_array();
        if (given == NULL) {
            log_error(&logger, "Error creating new JSON object");
            debug_return(1);
        }
        json_object_object_add(c->settings_obj, SETTING_KEY_LOAD_AGENT_GIVEN, given);
    }
    json_object_array_add(given, json_object_new_string(option->value));
    debug_return(0);
}

static int option_list_models_validate(copt_t *option, void *ctx) {
    (void)option;
    option_ctx_t *c = ctx;
    debug_enter();
    json_object_object_add(c->actions_obj, ACTION_KEY_LIST_MODELS, json_object_new_boolean(true));
    debug_return(0);
}

static int option_list_providers_validate(copt_t *option, void *ctx) {
    (void)option;
    option_ctx_t *c = ctx;
    debug_enter();
    json_object_object_add(c->actions_obj, ACTION_KEY_LIST_APIS, json_object_new_boolean(true));
    debug_return(0);
}

static int option_list_tools_validate(copt_t *option, void *ctx) {
    (void)option;
    option_ctx_t *c = ctx;
    debug_enter();
    json_object_object_add(c->actions_obj, ACTION_KEY_LIST_TOOLS, json_object_new_boolean(true));
    debug_return(0);
}

static int option_mcp_validate(copt_t *option, void *ctx) {
    option_ctx_t *c = ctx;
    debug_enter();
    debug_return(take_named(c->settings_obj, option->value, SETTING_KEY_MCP_GIVEN, SETTING_KEY_MCP_NONE, mcp_servers_add_text));
}

static int option_model_validate(copt_t *option, void *ctx) {
    option_ctx_t *c = ctx;
    debug_enter();
    if (strcmp(option->value, list_argument) == 0) {
        debug_return(option_list_models_validate(option, ctx));
    }
    json_object_object_add(c->settings_obj, SETTING_KEY_AI_MODEL, json_object_new_string(option->value));
    debug_return(0);
}

static int option_provider_validate(copt_t *option, void *ctx) {
    option_ctx_t *c = ctx;
    debug_enter();
    if (strcmp(option->value, list_argument) == 0) {
        debug_return(option_list_providers_validate(option, ctx));
    }
    if (api_name_to_id(option->value) == api_id_none) {
        log_error(&logger, "Invalid AI provider: \"%s\". Use --list-providers to list them.", option->value);
        debug_return(1);
    }
    json_object_object_add(c->settings_obj, SETTING_KEY_AI_PROVIDER, json_object_new_string(option->value));
    debug_return(0);
}

static int option_query_validate(copt_t *option, void *ctx) {
    option_ctx_t *c = ctx;
    debug_enter();
    if (option->value != NULL) {
        json_object_object_add(c->settings_obj, SETTING_KEY_PROMPT, json_object_new_string(option->value));
        json_object_object_add(c->actions_obj, ACTION_KEY_QUERY, json_object_new_string(option->value));
    } else {
        json_object_object_add(c->actions_obj, ACTION_KEY_QUERY, NULL);
    }
    debug_return(0);
}

static int option_reset_validate(copt_t *option, void *ctx) {
    (void)option;
    option_ctx_t *c = ctx;
    debug_enter();
    json_object_object_add(c->actions_obj, ACTION_KEY_RESET_CONTEXT, json_object_new_boolean(true));
    debug_return(0);
}

static int option_system_validate(copt_t *option, void *ctx) {
    option_ctx_t *c = ctx;
    debug_enter();
    json_object_object_add(c->settings_obj, SETTING_KEY_SYSTEM_PROMPT, json_object_new_string(option->value));
    debug_return(0);
}

static int option_tool_rounds_validate(copt_t *option, void *ctx) {
    option_ctx_t *c = ctx;
    debug_enter();
    char *end = NULL;
    long n = option->value != NULL ? strtol(option->value, &end, 10) : 0;
    if (option->value == NULL || option->value[0] == '\0' || *end != '\0' || n < 1 || n > INT_MAX) {
        log_error(&logger, "Invalid tool loop cap: \"%s\" (it must be a whole number from 1 to %d)", option->value != NULL ? option->value : "", INT_MAX);
        debug_return(1);
    }
    json_object_object_add(c->settings_obj, SETTING_KEY_MAX_TOOL_ROUNDS, json_object_new_int((int)n));
    debug_return(0);
}

static int option_update_validate(copt_t *option, void *ctx) {
    (void)option;
    option_ctx_t *c = ctx;
    debug_enter();
    json_object_object_add(c->actions_obj, ACTION_KEY_UPDATE_CONTEXT, json_object_new_boolean(true));
    debug_return(0);
}

static int option_version_validate(copt_t *option, void *ctx) {
    (void)option;
    option_ctx_t *c = ctx;
    debug_enter();
    json_object_object_add(c->actions_obj, ACTION_KEY_VERSION, json_object_new_boolean(true));
    debug_return(0);
}
