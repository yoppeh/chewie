/**
 * @file function.h
 * @author Warren Mann (warren@nonvol.io)
 * @brief Functions: commands the model can run as tools.
 * @version 0.1.0
 * @date 2024-05-25
 * @copyright Copyright (c) 2024
 * @details
 * A function is a command, described in JSON, that the model can call as a
 * tool without an MCP server around it:
 *
 *     "getenv": {
 *         "description": "Return the value of an environment variable.",
 *         "parameters": {"varname": {"type": "string"}},
 *         "command": "printenv",
 *         "args": ["{varname}"]
 *     }
 *
 * Each call runs the command once. A {name} in an argument is replaced with
 * the value the model gave for that parameter, as part of that one argument,
 * with no shell in between; the arguments also go to the command's stdin as a
 * JSON object. What the command prints on stdout goes back to the model.
 * function_invoke() runs a tool the model calls, whether a function, a tool
 * of an MCP server or an agent.
 */

#ifndef _FUNCTION_H
#define _FUNCTION_H

#include <stddef.h>

#include <json-c/json_object.h>

/**
 * @brief Check a set of function descriptions and add them to functions, replacing any of the same name.
 * @param functions Object of function descriptions by name, which gets copies of the ones in value.
 * @param value The functions by name.
 * @param source Where value came from, such as a file name, for error messages.
 * @return 0 on success, 1 after reporting a mistake in value.
 */
extern int function_add(json_object *functions, json_object *value, const char *source);

/**
 * @brief Read --function's value, a JSON object or the name of a file holding one, and add its functions.
 * @param functions Object of function descriptions by name.
 * @param value The JSON text, or the file name.
 * @return 0 on success, 1 after reporting the problem.
 */
extern int function_add_text(json_object *functions, const char *value);

/**
 * @brief Add the functions in the settings to the settings' tools.
 * @param settings The settings, with the functions under SETTING_KEY_FUNCTIONS.
 * @return 0 on success, 1 if memory ran out.
 */
extern int function_start(json_object *settings);

/**
 * @brief Run a tool the model called: one of the functions, or a tool of an MCP server.
 * @param name Name of the tool.
 * @param args The arguments the model gave: an object, a string of JSON, or NULL.
 * @return Newly allocated text for the model, which the caller frees: the tool's output, or a description of what went wrong. NULL only if memory runs out.
 */
extern char *function_invoke(const char *name, json_object *args);

/**
 * @brief Run a command for one call, as a function's is run, and give back what it printed.
 * @param kind What it is, such as "function" or "agent", for messages.
 * @param name The tool's name, for messages.
 * @param entry A function description: "command", and optionally "args", "env", "cwd", "timeout" and "parameters".
 * @param args The arguments the model gave, or NULL.
 * @return Newly allocated text for the model: the output, or a description of what went wrong.
 */
extern char *function_run(const char *kind, const char *name, json_object *entry, json_object *args);

/**
 * @brief Print the functions, one per line with its description, as for --list-tools.
 * @return The number of functions printed.
 */
extern size_t function_print(void);

#endif // _FUNCTION_H
