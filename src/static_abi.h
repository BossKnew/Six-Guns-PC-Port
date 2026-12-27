#pragma once
#include "arm64_context.h"

// The host reserves this window independently for each Cpu. Its last page
// is a permanent guard. Windows never grants execute permission to any of it.
#define SG_SPACE UINT64_C(0x160000000)
#define SG_TEXT_BEGIN 0x91f430u
#define SG_TEXT_END   0x13c2da8u
#define SG_BASE UINT64_C(0x30000000)

#ifdef __cplusplus
extern "C" {
#endif
typedef struct SgState {
    Arm64Ctx cpu;
    uint8_t *memory;
    uint64_t tp;
    uint32_t fpcr, fpsr;
    uint64_t exclusive, observed;
    int32_t width, fuel;
    void *owner;
} SgState;

typedef uint64_t (*SgFunction)(SgState *);
void sg_install(SgFunction *table);
uint64_t sg_direct(SgState *, uint32_t site, uint64_t target);
uint64_t sg_reserve(SgState *, uint64_t address, int size);
uint32_t sg_commit(SgState *, uint64_t address, uint64_t value, int size);
uint64_t sg_trap(SgState *, uint64_t pc);
#ifdef __cplusplus
}
#else
// The lifter also serves isolated native kernels that use host pointers.
// In game code every load and store must stay inside this Cpu's window.
static __forceinline uint8_t *sg_pointer(SgState *s, uint64_t a) {
    return s->memory + (a < SG_SPACE ? a : SG_SPACE);
}
#define SG_ACCESS(bits) \
    static __forceinline uint##bits##_t sg_load##bits(SgState *s, uint64_t a) { \
        uint##bits##_t v; memcpy(&v, sg_pointer(s,a), sizeof(v)); return v; \
    } \
    static __forceinline void sg_store##bits(SgState *s, uint64_t a, uint##bits##_t v) { \
        memcpy(sg_pointer(s,a), &v, sizeof(v)); \
    }
SG_ACCESS(8)
SG_ACCESS(16)
SG_ACCESS(32)
SG_ACCESS(64)
#define arc_ld8(a) sg_load8(s,a)
#define arc_ld16(a) sg_load16(s,a)
#define arc_ld32(a) sg_load32(s,a)
#define arc_ld64(a) sg_load64(s,a)
#define arc_st8(a,v) sg_store8(s,a,v)
#define arc_st16(a,v) sg_store16(s,a,v)
#define arc_st32(a,v) sg_store32(s,a,v)
#define arc_st64(a,v) sg_store64(s,a,v)
#define arc_tpidr_read() (s->tp)
#define arc_fpcr_read() (s->fpcr)
#define arc_load_exclusive(c,a,n) sg_reserve(s,a,n)
#define arc_store_exclusive(c,a,v,n) sg_commit(s,a,v,n)
#endif
