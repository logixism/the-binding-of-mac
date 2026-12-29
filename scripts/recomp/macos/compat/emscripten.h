/* The few emscripten names the host layer uses outside its browser branches. */
#ifndef ISAAC_COMPAT_EMSCRIPTEN_H
#define ISAAC_COMPAT_EMSCRIPTEN_H
double emscripten_get_now(void);          /* monotonic milliseconds */
void emscripten_sleep(unsigned ms);
void emscripten_force_exit(int status);
#endif
