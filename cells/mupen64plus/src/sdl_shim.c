/* Implementation of src/sdl_shim/SDL.h on top of pthreads. */
#include <pthread.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#include "SDL.h"

struct SDL_mutex { pthread_mutex_t m; };
struct SDL_cond { pthread_cond_t c; };
struct SDL_Thread { pthread_t t; SDL_ThreadFunction fn; void *data; int status; };

SDL_mutex *SDL_CreateMutex(void) {
    SDL_mutex *m = malloc(sizeof *m);
    if (m) pthread_mutex_init(&m->m, NULL);
    return m;
}
int SDL_LockMutex(SDL_mutex *m) { return pthread_mutex_lock(&m->m); }
int SDL_UnlockMutex(SDL_mutex *m) { return pthread_mutex_unlock(&m->m); }
void SDL_DestroyMutex(SDL_mutex *m) { if (m) { pthread_mutex_destroy(&m->m); free(m); } }

SDL_cond *SDL_CreateCond(void) {
    SDL_cond *c = malloc(sizeof *c);
    if (c) pthread_cond_init(&c->c, NULL);
    return c;
}
int SDL_CondSignal(SDL_cond *c) { return pthread_cond_signal(&c->c); }
int SDL_CondWait(SDL_cond *c, SDL_mutex *m) { return pthread_cond_wait(&c->c, &m->m); }
void SDL_DestroyCond(SDL_cond *c) { if (c) { pthread_cond_destroy(&c->c); free(c); } }

static void *thread_main(void *p) {
    SDL_Thread *t = p;
    t->status = t->fn(t->data);
    return NULL;
}
SDL_Thread *SDL_CreateThread(SDL_ThreadFunction fn, const char *name, void *data) {
    (void) name;
    SDL_Thread *t = calloc(1, sizeof *t);
    if (!t) return NULL;
    t->fn = fn;
    t->data = data;
    if (pthread_create(&t->t, NULL, thread_main, t) != 0) { free(t); return NULL; }
    return t;
}
void SDL_WaitThread(SDL_Thread *t, int *status) {
    pthread_join(t->t, NULL);
    if (status) *status = t->status;
    free(t);
}

Uint32 SDL_GetTicks(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (Uint32) (ts.tv_sec * 1000u + ts.tv_nsec / 1000000u);
}
void SDL_Delay(Uint32 ms) { usleep(ms * 1000u); }
void SDL_PumpEvents(void) {}
void SDL_Quit(void) {}
Uint32 SDL_WasInit(Uint32 flags) { (void) flags; return 0; }