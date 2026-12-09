/**
 * @file api.h
 * @author Warren Mann (warren@nonvol.io)
 * @brief Interface to the backend API modules.
 * @version 0.1.0
 * @date 2024-04-27
 * @copyright Copyright (c) 2024
 */

#ifndef _API_H
#define _API_H

#include <stdbool.h>

#include <json-c/json_object.h>

#include "action.h"

/** @brief API function that returns a json object. */
typedef action_t **(*api_get_action_func_t)(void);
/** @brief API function that applies the provider's own settings once the command line and context are read. Returns 0 on success, 1 on failure. */
typedef int (*api_configure_func_t)(json_object *actions, json_object *settings);
/** @brief API functions that return a string. */
typedef const char *(*api_get_func_t)(void);
/** @brief API functions that print to stdout. */
typedef int (*api_print_func_t)(json_object *options);
/** @brief API function that queries the host. Returns 0 on success, 1 on failure. */
typedef int (*api_query_func_t)(json_object *options);

/**
 * @brief AIP API ID.
 * @note API = Application Programming Interface. AIP = A.I. Provider
 */
typedef enum api_id_t {
    api_id_none = 0,
    api_id_ollama = 1,
    api_id_openai = 2,
    api_id_anthropic = 3,
    api_id_google = 4,
    api_id_xai = 5,
    api_id_deepseek = 6,
    api_id_openrouter = 7,
    api_id_copilot = 8,
    api_id_max = api_id_copilot,
    api_id_default = api_id_ollama
} api_id_t;

/** @brief API interface. */
typedef struct api_interface_t {
    api_get_action_func_t   get_actions;        // Get actions for AI API.
    api_configure_func_t    configure;          // Apply provider-specific settings, or NULL.
    bool                    no_key;             // Takes --no-key, to send requests without a key.
    bool                    tools;              // Can give the model tools, such as those of MCP servers.
    api_get_func_t          get_default_host;   // Get default host for AI API.
    api_get_func_t          get_default_model;  // Get default model.
    api_get_func_t          get_api_name;       // Get API name.
    api_print_func_t        get_embeddings;     // Get embeddings.
    api_print_func_t        print_model_list;   // Print list of models.
    api_query_func_t        query;              // Query the host.
} api_interface_t;

typedef const api_interface_t *(*get_api_interface_func_t)(void);

/** @brief List of AIP API interface functions, ordered by api_id_t. */
extern const get_api_interface_func_t api_interfaces[];
/** @brief The AIP API interface currently in use. */
extern api_interface_t *api_interface;
/** @brief The default API to use if none is specified anywhere. */
extern api_id_t api_default;

/** 
 * @brief Convert an API name to an api_id_t. 
 * @param name The name of the API.
 * @return api_id_t
 */
extern api_id_t api_name_to_id(const char *name);

/**
 * @brief  Get the API interface for the given api_id_t.
 * @param id API ID.
 * @return * const api_interface_t* 
 */
extern const api_interface_t *api_get_aip_interface(api_id_t id);

/**
 * @brief Get the number of rounds of tool calls allowed in one query.
 * @param options The settings.
 * @return The --tool-rounds value, or MAX_TOOL_ROUNDS_DEFAULT if it wasn't given.
 */
extern int api_get_max_tool_rounds(json_object *options);

#endif // _API_H
