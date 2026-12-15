/*
 * Minimal stand-in for the few SDL2 calls the Mupen64Plus core makes (threads, mutexes,
 * conditions, a millisecond clock). The real SDL is not used: windows, events and the GL
 * context belong to Hive, and pulling SDL in would drag a Java side along.
 */
#ifndef HIVE_SDL_SHIM_H
#define HIVE_SDL_SHIM_H

#include <stdint.h>

typedef uint8_t Uint8;
typedef uint16_t Uint16;
typedef uint32_t Uint32;
typedef int32_t Sint32;

typedef struct SDL_mutex SDL_mutex;
typedef struct SDL_cond SDL_cond;
typedef struct SDL_Thread SDL_Thread;
typedef int (*SDL_ThreadFunction)(void *data);

#define SDL_INIT_VIDEO 0x20u
#define SDL_INIT_JOYSTICK 0x200u
#define SDL_VERSION_ATLEAST(a, b, c) 1

SDL_mutex *SDL_CreateMutex(void);
int SDL_LockMutex(SDL_mutex *m);
int SDL_UnlockMutex(SDL_mutex *m);
void SDL_DestroyMutex(SDL_mutex *m);
SDL_cond *SDL_CreateCond(void);
int SDL_CondSignal(SDL_cond *c);
int SDL_CondWait(SDL_cond *c, SDL_mutex *m);
void SDL_DestroyCond(SDL_cond *c);
SDL_Thread *SDL_CreateThread(SDL_ThreadFunction fn, const char *name, void *data);
void SDL_WaitThread(SDL_Thread *t, int *status);
Uint32 SDL_GetTicks(void);
void SDL_Delay(Uint32 ms);
void SDL_PumpEvents(void);
void SDL_Quit(void);
Uint32 SDL_WasInit(Uint32 flags);

#endif