/**
 * @file setting.h
 * @author Warren Mann (warren@nonvol.io)
 * @brief Settings keys.
 * @version 0.1.0
 * @date 2024-04-27
 * @copyright Copyright (c) 2024
 */

#ifndef _SETTING_H
#define _SETTING_H

/// Strings used as setting object keys
#define SETTING_KEY_AI_PROVIDER             "ai-provider"
#define SETTING_KEY_BUFFERED                "buffered"
#define SETTING_KEY_CONTEXT_FILENAME        "context-filename"
#define SETTING_KEY_DB_HOST                 "db-host"
#define SETTING_KEY_DB_PROVIDER             "db-provider"
#define SETTING_KEY_HELP                    "help"
#define SETTING_KEY_AI_HOST                 "ai-host"
#define SETTING_KEY_AI_MODEL                "ai-model"
#define SETTING_KEY_FUNCTIONS               "functions"
#define SETTING_KEY_PROMPT                  "prompt"
#define SETTING_KEY_SYSTEM_PROMPT           "system-prompt"
#define SETTING_KEY_SYSTEM_PROMPT_PROMPT    "prompt"
#define SETTING_KEY_SYSTEM_PROMPT_EXIT      "exit"
#define SETTING_KEY_TOOLS                   "tools"
#define SETTING_KEY_MAX_TOOL_ROUNDS         "max-tool-rounds"
#define SETTING_KEY_EMBEDDING_MODEL         "embedding_model"
#define SETTING_KEY_NO_KEY                  "no-key"
#define SETTING_KEY_MCP_SERVERS             "mcp-servers"
#define SETTING_KEY_AGENT                   "agent"
#define SETTING_KEY_AGENTS                  "agents"
#define SETTING_KEY_NO_CONTEXT              "no-context"
#define SETTING_KEY_AGENT_DEPTH             "agent-depth"

/// Rounds of tool calls allowed in one query when --tool-rounds isn't given.
#define MAX_TOOL_ROUNDS_DEFAULT             20

#endif // _SETTING_H
