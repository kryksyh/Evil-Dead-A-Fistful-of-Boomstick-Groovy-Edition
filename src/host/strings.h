#pragma once
#include <string.h>
#ifdef _WIN32
#define host_strcasecmp _stricmp
#define host_strncasecmp _strnicmp
#else
#include <strings.h>
#define host_strcasecmp strcasecmp
#define host_strncasecmp strncasecmp
#endif
