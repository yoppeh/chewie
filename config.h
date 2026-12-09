/**
 * @file config.h
 * @author Warren Mann (warren@nonvol.io)
 * @brief User configuration file.
 * @version 0.1.0
 * @date 2026-12-08
 * @copyright Copyright (c) 2026
 * @details
 * Reads the user's defaults from ~/.config/chewie/chewie.json (or
 * $XDG_CONFIG_HOME/chewie/chewie.json, or the file named by CHEWIE_CONFIG).
 * The file is a JSON object whose keys are the long option names, such as
 * "model" and "tool-rounds", plus "providers", an object holding settings
 * for each provider by name. A setting in the file applies only when it isn't
 * given on the command line, saved in the context file or set in the
 * environment.
 */

#ifndef _CONFIG_H
#define _CONFIG_H

#include <json-c/json_object.h>

/** @brief Environment variable that names the config file, in place of the default. */
#define ENV_KEY_CONFIG              "CHEWIE_CONFIG"

/** @brief Keys recognized in the config file. */
#define CONFIG_KEY_BUFFER           "buffer"
#define CONFIG_KEY_CONTEXT          "context"
#define CONFIG_KEY_EMBEDDING_MODEL  "embedding-model"
#define CONFIG_KEY_FUNCTIONS        "functions"
#define CONFIG_KEY_MCP              "mcp"
#define CONFIG_KEY_HOST             "host"
#define CONFIG_KEY_MODEL            "model"
#define CONFIG_KEY_NO_KEY           "no-key"
#define CONFIG_KEY_PROVIDER         "provider"
#define CONFIG_KEY_PROVIDERS        "providers"
#define CONFIG_KEY_SYSTEM           "system"
#define CONFIG_KEY_TOOL_ROUNDS      "tool-rounds"

/**
 * @brief Read and check the config file. A missing file is not an error.
 * @return 0 on success, 1 if the file can't be read or has a mistake in it, which is reported.
 */
extern int config_load(void);

/**
 * @brief Get a setting from the config file.
 * @param key One of the CONFIG_KEY_ values.
 * @param provider The provider whose own setting wins over the top-level one, or NULL for only the top-level one.
 * @return The value, owned by the config, or NULL if it isn't set.
 */
extern json_object *config_get(const char *key, const char *provider);

/** @brief Release the config. */
extern void config_free(void);

#endif // _CONFIG_H
