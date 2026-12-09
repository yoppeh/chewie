/**
 * @file openai.h
 * @author Warren Mann (warren@nonvol.io)
 * @copyright Copyright (c) 2026, Warren Mann
 * @brief Interface to OpenAI API and the providers that use the same API.
 */

#ifndef _OPENAI_H
#define _OPENAI_H

#include "api.h"

extern const api_interface_t *openai_get_aip_interface(void);
extern const api_interface_t *xai_get_aip_interface(void);
extern const api_interface_t *deepseek_get_aip_interface(void);
extern const api_interface_t *openrouter_get_aip_interface(void);
extern const api_interface_t *copilot_get_aip_interface(void);

#endif // _OPENAI_H
