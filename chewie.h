/**
 * @file chewie.h
 * @author Warren Mann (warren@nonvol.io)
 * @brief Global version information, the debug tracing macros from debug.h, and the log.
 * @version 0.1.0
 * @date 2024-04-27
 * @copyright Copyright (c) 2024
 */

#ifndef _CHEWIE_H
#define _CHEWIE_H

#define VERSION_MAJOR   0
#define VERSION_MINOR   1
#define VERSION_REV     0

#include "debug.h"
#include "log.h"

/** @brief The log that errors and warnings are written to, set up by main(). */
extern log_t logger;

#endif // _CHEWIE_H
