/* mac_core.h -- mac_core.c's interface to the launcher and the tests. */
#ifndef ISAAC_MAC_CORE_H
#define ISAAC_MAC_CORE_H
#include <stdint.h>

int  isaac_mem_init(void);
int  isaac_image_map(const char *path, uint32_t base, uint32_t size, uint32_t timestamp);
int  isaac_image_map_at(const char *path, uint32_t base, uint32_t size, uint32_t timestamp);   /* relocates */
void isaac_images_ready(void);
void isaac_fault_handler_install(void);
void isaac_lua_bind(void);                 /* generated: gen_lua_glue.py */

#endif
