/* oracle.h -- shared by the differential harness (harness.c), the import
 * models (models.c) and the Lua session (lua_session.c). See sweep.py. */
#ifndef ORACLE_H
#define ORACLE_H
#include <stdint.h>
#include "recomp_state.h"

#define A_BASE 0x200000000000ull        /* lifted code: isaac_native.h's guest base */
#define B_BASE 0x210000000000ull        /* the same guest space for Unicorn         */
#define SIDE_BASE(b) ((uint8_t *)((b) ? B_BASE : A_BASE))

#define STACK_VA     0x01f00000u
#define SENTINEL_VA  0x02007000u        /* a return address nothing executes at     */
#define TEB_VA       0x02000000u
#define SCRATCH_VA   0x02005000u        /* errno, localeconv, ...                   */
#define GDT_VA       0x02006000u
#define HEAP_VA      0x20000000u        /* what the malloc model hands out          */
#define POOL_VA      0x10000000u        /* what seeded pointers point at            */

typedef struct {                        /* a CPU as an import model sees it         */
    uint32_t r[8];                      /* EAX ECX EDX EBX ESP EBP ESI EDI          */
    uint32_t eip;
    double xmm0, xmm1;
    int side;                           /* 0 native, 1 Unicorn                      */
    int xmm0_dirty;
    double st[2];                       /* ST0, ST1 on entry; st[0] is the result   */
    int fpop, fpush;
} Regs;
enum { EAX, ECX, EDX, EBX, ESP, EBP, ESI, EDI };

typedef enum { M_RET, M_STOP, M_JUMP } Action;    /* return to caller / end the case / r->eip is set */
typedef Action (*model_fn)(Regs *r, uint8_t *M);

typedef struct {
    uint32_t token, slot, arg_bytes, lua_target;
    const char *name;
    model_fn fn;
} Import;
extern Import orc_imports[];
extern const unsigned orc_nimports;

typedef struct { uint32_t brk, ncalls, fpdeep; uint64_t clock; } ModelState;
extern ModelState model_state[2];
extern uint64_t model_seed;
extern int model_block_mode;            /* no setjmp guard below a mid-function entry */
extern int model_quiet_alloc;           /* Lua session: allocations never fail        */
void models_init(void);

uint64_t orc_mix(uint64_t x);

/* harness.c, for the Lua session */
extern uint64_t orc_budget;
extern unsigned orc_native_ticks;
void session_begin(uint64_t seed);
int session_call(uint32_t va, unsigned nargs, const uint32_t *args, uint32_t *eax, char *why, unsigned nwhy);
void session_write(uint32_t va, const void *p, uint32_t n);
const uint8_t *session_mem(uint32_t va, uint32_t n);
int lua_session(int argc, char **argv);
#endif
