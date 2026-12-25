#ifndef __CL_DISCORD_H__
#define __CL_DISCORD_H__

#ifdef _WIN32
#define DEFAULT_DISCORD_LIB "discord-rpc.dll"
#elif defined(__APPLE__)
#define DEFAULT_DISCORD_LIB "libdiscord-rpc.dylib"
#else
#define DEFAULT_DISCORD_LIB "libdiscord-rpc.so"
#endif

#include <discord_rpc.h>
#include <discord_register.h>

#endif // __CL_DISCORD_H__
