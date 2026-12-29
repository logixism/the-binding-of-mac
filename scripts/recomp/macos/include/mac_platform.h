/* mac_platform.h -- where the guest thinks it lives, and the host side of its
 * files (mac_fs.c) and sound (mac_audio.c) for the rest of the native layer. */
#ifndef ISAAC_MAC_PLATFORM_H
#define ISAAC_MAC_PLATFORM_H

#include <stddef.h>
#include <stdint.h>

/* The guest's directories. mac_fs.c maps them to the disk; every shim that
 * tells the guest a path takes it from here. */
#define ISAAC_GUEST_CWD       "C:\\isaac"
#define ISAAC_GUEST_EXE       "C:\\isaac\\isaac-ng.exe"
#define ISAAC_GUEST_PROFILE   "C:\\Users\\isaac"
#define ISAAC_GUEST_TEMP      "C:\\temp\\"
#define ISAAC_GUEST_WORKSHOP  "C:\\workshop"

/* The host file a guest path names, for a library that opens it itself (curl,
 * EOS). for_write gives the place in the user root, with its directory made
 * and an existing game file copied there first. 0 if there is no such file or
 * the path is outside the guest's directories. */
int isaac_fs_host_path(const char *guest, int for_write, char *out, size_t cap);
/* The guest's name for a host path inside the game, user or Workshop folder
 * (a Steam install path, say). 0 if it is in none of them. */
int isaac_fs_guest_path(const char *host, char *out, size_t cap);

/* CloseHandle on a CreateFileA handle: 1 if it was one, now closed. */
int isaac_fs_close_handle(uint32_t handle);
/* __stdio_common_vfprintf on a file: the characters written, -1 on an error,
 * -2 if fp is not a file of this layer (stdout, stderr). */
int isaac_fs_vfprintf(uint32_t fp, uint32_t fmt, uint32_t ap, uint32_t caller);
/* Bytes from the host into a guest FILE*; the count written. */
uint32_t isaac_fs_put(uint32_t fp, const void *bytes, uint32_t n);
/* What the guest wrote but the disk does not have yet. Runs at exit(). */
void isaac_fs_flush_all(void);

#endif
