/**
 * @file agent.h
 * @author Warren Mann (warren@nonvol.io)
 * @brief Agents: named sets of settings that chewie can run as, and that a model can call as tools.
 * @version 0.1.0
 * @date 2026-12-08
 * @copyright Copyright (c) 2026
 * @details
 * An agent file holds one or more agents by name. Each agent takes the
 * settings of the config file that make sense for one model, such as
 * "provider", "model", "system", "functions" and "mcp", plus its own:
 *
 *     "reviewer": {
 *         "description": "Reviews a diff for bugs.",
 *         "provider": "anthropic",
 *         "system": "~/agents/reviewer.md",
 *         "agents": ["summarizer"],
 *         "inherit": true,
 *         "timeout": 600
 *     }
 *
 * --load-agent loads them, --agent=name runs chewie as one, and the model
 * being run can call the agents it's allowed to as tools named agent__name.
 * A call runs chewie again, as that agent, with no context, and gives the
 * model its answer.
 */

#ifndef _AGENT_H
#define _AGENT_H

#include <stdbool.h>
#include <stddef.h>

#include <json-c/json_object.h>

/** @brief Prefix of the names the model sees for agents, as in agent__reviewer. */
#define AGENT_TOOL_PREFIX "agent__"
/** @brief Environment variable that tells a subagent how deeply it is nested. */
#define ENV_KEY_AGENT_DEPTH "CHEWIE_AGENT_DEPTH"
/** @brief How deeply agents may call agents when --agent-depth isn't given. One that deep isn't given agents to call. */
#define AGENT_DEPTH_DEFAULT 4
/** @brief Seconds a subagent may run when its agent doesn't give a "timeout". */
#define AGENT_TIMEOUT_DEFAULT 600

/**
 * @brief Load the agents in the files that a path or glob pattern names, replacing any of the same name.
 * @param pattern A file name or glob pattern. A leading ~/ stands for the home directory.
 * @param source Where the pattern came from, such as "--load-agent", for error messages.
 * @return 0 on success, 1 after reporting the problem, such as no file matching or a mistake in one.
 */
extern int agent_load(const char *pattern, const char *source);

/**
 * @brief Get a loaded agent.
 * @param name The agent's name.
 * @return Its settings, owned by the agents, or NULL if there's none by that name.
 */
extern json_object *agent_get(const char *name);

/**
 * @brief Get the names of all the loaded agents.
 * @return A new array of strings, which the caller releases.
 */
extern json_object *agent_names(void);

/**
 * @brief Print the loaded agents, one per line with its description and file, as for --list-agents.
 * @return The number of agents printed.
 */
extern size_t agent_print(void);

/**
 * @brief Add the agents the model may call to the settings' tools.
 * @param settings The settings, with the names under SETTING_KEY_AGENTS and the nesting limit under SETTING_KEY_AGENT_DEPTH.
 * @return 0 on success, 1 if memory ran out.
 */
extern int agent_start(json_object *settings);

/**
 * @brief Print the agents given to the model as tools, as for --list-tools.
 * @return The number printed.
 */
extern size_t agent_print_tools(void);

/**
 * @brief Check whether a tool name is one of the agents given to the model.
 * @param name The name the model used.
 * @return true if agent_call() runs it.
 */
extern bool agent_has_tool(const char *name);

/**
 * @brief Run an agent the model called, as a separate chewie with no context.
 * @param name The name the model used, as in agent__reviewer.
 * @param args The arguments the model gave: an object or a string of JSON holding "task".
 * @return Newly allocated text for the model, which the caller frees: the agent's answer, or a description of what went wrong. NULL only if memory runs out.
 */
extern char *agent_call(const char *name, json_object *args);

#endif // _AGENT_H
