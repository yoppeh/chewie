/**
 * @file mcp.h
 * @author Warren Mann (warren@nonvol.io)
 * @brief Model Context Protocol client, which gives the model the tools of MCP servers.
 * @version 0.1.0
 * @date 2026-12-08
 * @copyright Copyright (c) 2026
 * @details
 * MCP servers are described the way Claude Code and Claude Desktop describe
 * them: an object that maps each server's name to how it's reached, either
 * {"command": ..., "args": [...], "env": {...}} for a local server that talks
 * over stdin and stdout, or {"type": "http", "url": ..., "headers": {...}}
 * for a remote one that speaks MCP's Streamable HTTP transport. The object
 * may also be wrapped as {"mcpServers": {...}}, as in .mcp.json files.
 *
 * Before a query, mcp_start() starts or connects to each server, lists its
 * tools and adds them to the tools in the settings, named
 * mcp__server__tool, the way the providers expect them (OpenAI's format).
 * When the model calls one, function_invoke() hands it to mcp_call_tool().
 * The servers are stopped when chewie exits.
 */

#ifndef _MCP_H
#define _MCP_H

#include <stdbool.h>
#include <stddef.h>

#include <json-c/json_object.h>

/** @brief Prefix of the names the model sees for MCP tools, as in mcp__server__tool. */
#define MCP_TOOL_PREFIX "mcp__"

/**
 * @brief Check a set of server descriptions and add them to servers, replacing any of the same name.
 * @param servers Object of server descriptions by name, which gets copies of the ones in value.
 * @param value The servers by name, or {"mcpServers": {...}} holding them.
 * @param source Where value came from, such as a file name, for error messages.
 * @return 0 on success, 1 after reporting a mistake in value.
 */
extern int mcp_servers_add(json_object *servers, json_object *value, const char *source);

/**
 * @brief Read --mcp's value, a JSON object or the name of a file holding one, and add its servers.
 * @param servers Object of server descriptions by name.
 * @param value The JSON text, or the file name.
 * @return 0 on success, 1 after reporting the problem.
 */
extern int mcp_servers_add_text(json_object *servers, const char *value);

/**
 * @brief Start or connect to every server in the settings that isn't disabled and add their tools to the settings' tools. A server that fails is reported and left out.
 * @param settings The settings, with the servers under SETTING_KEY_MCP_SERVERS.
 * @return 0 on success, even if some servers failed, or 1 if memory ran out.
 */
extern int mcp_start(json_object *settings);

/**
 * @brief Check whether a tool name is one of the MCP tools given to the model.
 * @param name The name the model used.
 * @return true if mcp_call_tool() runs it.
 */
extern bool mcp_has_tool(const char *name);

/**
 * @brief Call an MCP tool.
 * @param name The name the model used, as in mcp__server__tool.
 * @param args The arguments the model gave, or NULL.
 * @return Newly allocated text for the model, which the caller frees: the tool's output, or a description of what went wrong. NULL only if memory runs out.
 */
extern char *mcp_call_tool(const char *name, json_object *args);

/**
 * @brief Print the MCP tools, one per line with its description, as for --list-tools.
 * @return The number of tools printed.
 */
extern size_t mcp_print_tools(void);

/**
 * @brief Stop the servers. Also run when chewie exits.
 */
extern void mcp_stop(void);

#endif // _MCP_H
