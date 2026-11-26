#include <assert.h>
#include <stdio.h>
#include "../src/pmgr_resolve.h"

/* ids from the J313 ADT (EXP2918 adtdump): GFX 99 real (PS 0x23b7003f8); GFX-SGX 314 virtual, parent 99;
 * GFX-BUSY 315 virtual, no parent; GFX-ASC 316 virtual, parent 99; a two-level virtual chain 400 -> 401 -> 99 */
struct d { u16 id; bool virt; u16 p[2]; };
static const struct d T[] = {{99, false, {0, 0}}, {314, true, {99, 0}}, {315, true, {0, 0}}, {316, true, {99, 0}},
                             {400, true, {401, 0}}, {401, true, {99, 0}}, {500, true, {500, 0}}, {7, false, {99, 0}}};
static const struct d *get(u16 id) { for (unsigned i = 0; i < sizeof(T) / sizeof(T[0]); i++) if (T[i].id == id) return &T[i]; return 0; }
static bool isv(void *c, u16 id, bool *ex) { (void)c; const struct d *x = get(id); *ex = !!x; return x && x->virt; }
static void par(void *c, u16 id, u16 p[2]) { (void)c; const struct d *x = get(id); p[0] = x->p[0]; p[1] = x->p[1]; }

int main(void)
{
    u16 out[8];
    u16 sgx[] = {314, 315};                       /* /arm-io/sgx clock-gates */
    assert(pmgr_resolve_real(sgx, 2, isv, par, 0, out, 8) == 1 && out[0] == 99);
    u16 asc[] = {316};
    assert(pmgr_resolve_real(asc, 1, isv, par, 0, out, 8) == 1 && out[0] == 99);
    u16 chain[] = {400, 314};                     /* deeper chain, dedupe */
    assert(pmgr_resolve_real(chain, 2, isv, par, 0, out, 8) == 1 && out[0] == 99);
    u16 real[] = {7};                              /* a real device is returned itself, not its parent */
    assert(pmgr_resolve_real(real, 1, isv, par, 0, out, 8) == 1 && out[0] == 7);
    u16 loop[] = {500};                            /* a self-parent loop terminates by depth */
    assert(pmgr_resolve_real(loop, 1, isv, par, 0, out, 8) == 0);
    u16 unk[] = {999};
    assert(pmgr_resolve_real(unk, 1, isv, par, 0, out, 8) == -1);
    puts("pmgr_resolve_test: OK");
    return 0;
}
