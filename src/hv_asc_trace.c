/* SPDX-License-Identifier: MIT */
/* AGX_ASC_TRACE: see hv_asc_trace.h. Register offsets from the GPU line's j313_agx_g2.generated.h:88 (gfx-asc); the
 * base comes from the ADT (/arm-io/gfx-asc reg 0), no SoC constant in logic. */
#include "hv_asc_trace.h"

#ifdef HV_ASC_TRACE_HOST_TEST
#include <stdio.h>
#include <string.h>
#define snprintf_ snprintf
#else
#include "adt.h"
#include "hv.h"
#include "string.h"
#include "utils.h"
#define snprintf_ snprintf
#endif

static uint64_t ms_ticks(const struct asct *s, unsigned ms)
{
    return s->freq / 1000u * ms;
}

static void record(struct asct *s, uint64_t now, uint32_t kind, uint32_t off, uint64_t val, uint64_t aux)
{
    if (s->n >= ASCT_MAX_EVENTS) {
        ++s->dropped;
        return;
    }
    s->ev[s->n++] = (struct asct_event){now - s->t_start, kind, off, val, aux};
}

bool asct_arm(struct asct *s, uint64_t now, uint64_t freq)
{
    if (s->state == ASCT_ARMED || s->state == ASCT_WINDOW || !freq)
        return false;
    memset(s, 0, sizeof(*s));
    s->state = ASCT_ARMED;
    s->freq = freq;
    s->t_arm = now;
    return true;
}

bool asct_access(struct asct *s, uint64_t now, uint32_t off, uint64_t val, bool write, int width)
{
    if (s->state == ASCT_ARMED || s->state == ASCT_WINDOW)
        ++s->trapped;
    if (s->state == ASCT_ARMED) {
        /* Waiting for the management AP-power message: INBOX0 = payload, then INBOX1 with endpoint 0. */
        if (write && off == ASCT_INBOX0 && width == 3) {
            s->mgmt_inbox0 = val == ASCT_MGMT_PAYLOAD;
            s->inbox0 = val;
        } else if (write && off == ASCT_INBOX1 && width == 3) {
            if (s->mgmt_inbox0 && (val & 0xffu) == 0) {
                s->state = ASCT_WINDOW;
                s->t_start = now;
                record(s, now, ASCT_EV_WRITE, ASCT_INBOX0, s->inbox0, 0);
                record(s, now, ASCT_EV_WRITE, ASCT_INBOX1, val, 0);
                ++s->inbox_msgs;
            }
            s->mgmt_inbox0 = false;
        }
        return false;
    }
    if (s->state != ASCT_WINDOW)
        return false;
    if (write) {
        record(s, now, ASCT_EV_WRITE, off, val, 0);
        if (off == ASCT_INBOX0 && width == 3)
            s->inbox0 = val;
        if (off == ASCT_INBOX1 && width == 3)
            ++s->inbox_msgs;
        if (off == ASCT_CPU_CONTROL) {
            ++s->writes44;
            if (!(val & ASCT_RUN) && !s->runclear_seen) {
                s->runclear_seen = true;
                s->t_runclear = now;
            }
            s->pending44 = val;
            return true;
        }
        return false;
    }
    if (off == ASCT_CPU_CONTROL || off == ASCT_CPU_STATUS) {
        record(s, now, ASCT_EV_READ, off, val, 0);
        if (off == ASCT_CPU_CONTROL)
            ++s->reads44;
        else
            ++s->reads48;
    } else if (off == ASCT_OUTBOX0 && width == 3) {
        s->outbox0 = val;
    } else if (off == ASCT_OUTBOX1 && width == 3) {
        /* Reading OUTBOX1 completes a pop: the pair is one message (endpoint in OUTBOX1 bits 7:0). */
        record(s, now, ASCT_EV_POP, off, s->outbox0, val);
        ++s->pops;
    }
    return false;
}

void asct_readback(struct asct *s, uint64_t now, uint64_t val)
{
    if (s->state != ASCT_WINDOW)
        return;
    record(s, now, ASCT_EV_READBACK, ASCT_CPU_CONTROL, val, s->pending44);
    if ((val & ASCT_RUN) == (s->pending44 & ASCT_RUN))
        ++s->writes44_reached;
}

void asct_handler_time(struct asct *s, uint64_t ticks)
{
    s->handler_ticks_sum += ticks;
    if (ticks > s->handler_ticks_max)
        s->handler_ticks_max = ticks;
}

bool asct_expire(struct asct *s, uint64_t now)
{
    enum asct_end end = ASCT_END_NONE;
    if (s->state == ASCT_ARMED && now - s->t_arm >= ms_ticks(s, ASCT_ARM_TIMEOUT_MS))
        end = ASCT_END_NOSTART;
    else if (s->state == ASCT_WINDOW && s->runclear_seen &&
             now - s->t_runclear >= ms_ticks(s, ASCT_AFTER_RUNCLEAR_MS))
        end = ASCT_END_RUNCLEAR;
    else if (s->state == ASCT_WINDOW && now - s->t_start >= ms_ticks(s, ASCT_WINDOW_MS))
        end = ASCT_END_WINDOW;
    if (end == ASCT_END_NONE)
        return false;
    s->state = ASCT_DONE;
    s->end = end;
    return true;
}

bool asct_disarm(struct asct *s)
{
    if (s->state != ASCT_ARMED && s->state != ASCT_WINDOW)
        return false;
    s->state = ASCT_DONE;
    s->end = ASCT_END_HOST;
    return true;
}

void asct_summary(const struct asct *s, char *buf, unsigned len)
{
    static const char *const ends[] = {"none", "runclear+200ms", "window-2s", "no-start-10s", "host"};
    uint64_t us_max = s->freq ? s->handler_ticks_max * 1000000u / s->freq : 0;
    uint64_t us_mean = s->freq && s->trapped ? s->handler_ticks_sum * 1000000u / s->freq / s->trapped : 0;
    snprintf_(buf, len,
              "ASCT summary state=%u end=%s events=%u dropped=%u w44=%u reached=%u r44=%u r48=%u inbox=%u pops=%u "
              "trapped=%lu handler_us_max=%lu handler_us_mean=%lu",
              (unsigned)s->state, ends[s->end <= ASCT_END_HOST ? s->end : 0], s->n, s->dropped, s->writes44,
              s->writes44_reached, s->reads44, s->reads48, s->inbox_msgs, s->pops, (unsigned long)s->trapped,
              (unsigned long)us_max, (unsigned long)us_mean);
}

#if !defined(HV_ASC_TRACE_HOST_TEST)
static struct asct asct;
static spinlock_t asct_lock = SPINLOCK_INIT;
static uint64_t asc_base;
static bool asct_ready, asct_hooked;

static bool asct_hook(struct exc_info *ctx, uint64_t addr, uint64_t *val, bool write, int width);

static void hooks_install(void)
{
    hv_map_hook(asc_base, asct_hook, ASCT_PAGE);
    hv_map_hook(asc_base + ASCT_MAILBOX_PAGE, asct_hook, ASCT_PAGE);
    /* valid -> invalid: drop cached stage-2 translations on every CPU. */
    sysop("dsb ish");
    sysop("tlbi vmalls12e1is");
    sysop("dsb ish");
    sysop("isb");
    asct_hooked = true;
}

static void hooks_remove(void)
{
    /* invalid -> valid needs no TLB maintenance. */
    hv_map_hw(asc_base, asc_base, ASCT_PAGE);
    hv_map_hw(asc_base + ASCT_MAILBOX_PAGE, asc_base + ASCT_MAILBOX_PAGE, ASCT_PAGE);
    sysop("dsb ish");
    sysop("isb");
    asct_hooked = false;
}

static void print_record(void)
{
    char line[256];
    for (unsigned i = 0; i < asct.n; ++i) {
        const struct asct_event *e = &asct.ev[i];
        printf("ASCT ev %u t_us=%lu kind=%u off=0x%x val=0x%lx aux=0x%lx\n", i,
               (unsigned long)(e->t * 1000000u / asct.freq), e->kind, e->off, (unsigned long)e->val,
               (unsigned long)e->aux);
    }
    asct_summary(&asct, line, sizeof(line));
    printf("HV: %s\n", line);
}

static bool asct_hook(struct exc_info *ctx, uint64_t addr, uint64_t *val, bool write, int width)
{
    uint64_t t0 = mrs(CNTPCT_EL0);
    uint32_t off = (uint32_t)(addr - asc_base);
    bool ok = hv_pa_rw(ctx, addr, val, write, width); /* identity MMIO: the access reaches hardware unchanged */
    bool readback, done;
    spin_lock(&asct_lock);
    readback = asct_access(&asct, t0, off, *val, write, width);
    if (readback)
        asct_readback(&asct, mrs(CNTPCT_EL0), read32(asc_base + ASCT_CPU_CONTROL));
    asct_handler_time(&asct, mrs(CNTPCT_EL0) - t0);
    done = asct_expire(&asct, mrs(CNTPCT_EL0));
    if (done)
        hooks_remove();
    spin_unlock(&asct_lock);
    if (done)
        print_record();
    return ok;
}

void hv_asc_trace_prepare(void)
{
    int path[8];
    uint64_t size = 0;
    int node = adt_path_offset_trace(adt, "/arm-io/gfx-asc", path);
    if (node < 0 || adt_get_reg(adt, path, "reg", 0, &asc_base, &size) < 0 ||
        size < ASCT_OUTBOX1 + 8 || (asc_base & (ASCT_PAGE - 1))) {
        printf("HV: ASCT unavailable (gfx-asc reg)\n");
        return;
    }
    /* Split both pages to L3 hardware entries now, before the guest runs, so arming only swaps two leaves. */
    hv_map_hw(asc_base, asc_base, ASCT_PAGE);
    hv_map_hw(asc_base + ASCT_MAILBOX_PAGE, asc_base + ASCT_MAILBOX_PAGE, ASCT_PAGE);
    sysop("dsb ish");
    sysop("tlbi vmalls12e1is");
    sysop("dsb ish");
    sysop("isb");
    asct_ready = true;
    printf("HV: ASCT ready gfx-asc=0x%lx (pages +0x0, +0x8000 split; not armed)\n", (unsigned long)asc_base);
}

int64_t hv_asc_trace_op(uint64_t cmd)
{
    char line[256];
    bool done = false;
    int64_t ret = 0;
    if (!asct_ready)
        return -1;
    spin_lock(&asct_lock);
    switch (cmd) {
    case 1:
        if (!asct_arm(&asct, mrs(CNTPCT_EL0), mrs(CNTFRQ_EL0)))
            ret = -2;
        else
            hooks_install();
        break;
    case 2:
        ret = asct.state;
        break;
    case 3:
        done = asct_disarm(&asct);
        if (done)
            hooks_remove();
        break;
    default:
        ret = -3;
    }
    spin_unlock(&asct_lock);
    if (done)
        print_record();
    asct_summary(&asct, line, sizeof(line));
    printf("HV: ASCT op %lu -> %ld; %s\n", (unsigned long)cmd, (long)ret, line);
    return ret;
}

void hv_asc_trace_tick(void)
{
    bool done;
    if (!asct_ready || !asct_hooked)
        return;
    spin_lock(&asct_lock);
    done = asct_expire(&asct, mrs(CNTPCT_EL0));
    if (done)
        hooks_remove();
    spin_unlock(&asct_lock);
    if (done)
        print_record();
}
#endif
