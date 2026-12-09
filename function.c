/**
 * @file function.c
 * @author Warren Mann (warren@nonvol.io)
 * @brief LUA function implmentation.
 * @version 0.1.0
 * @date 2024-05-25
 * @copyright Copyright (c) 2024
 */

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <json-c/json_object.h>
#include <json-c/json_tokener.h>
#include <json-c/linkhash.h>

#include "chewie.h"
#include "file.h"
#include "function.h"
#include "mcp.h"
#include "setting.h"

static void function_exit(void);

int function_init(void) {
  debug_enter();
  atexit(function_exit);
  debug_return(0);
}

char *function_invoke(const char *name, json_object *args) {
  debug_enter();
  if (mcp_has_tool(name)) {
    debug_return(mcp_call_tool(name, args));
  }
  /* The model asked for a tool it wasn't given. Say so, rather than ending the query. */
  char *result = NULL;
  const char *prefix = "Error: there is no tool named ";
  if (name != NULL && (result = malloc(strlen(prefix) + strlen(name) + 1)) != NULL) {
    strcpy(result, prefix);
    strcat(result, name);
  }
  debug("Function result: %s\n", result);
  debug_return(result);
}

int function_load(const char *fn, json_object *settings) {
  (void)settings;
  debug_enter();
  /* Function support is not available (Lua was removed). Don't fail the
     whole run because a function file was requested or saved in the
     context; just say it's being ignored. */
  log_warn(&logger, "Function support is not available; ignoring function file \"%s\" (reset the context with --reset to stop this warning)", fn);
  debug_return(0);
}

static void function_exit(void) {
  debug_enter();
  debug_return();
}
