#include <assert.h>
#include <stdio.h>

#include "../src/hv_boot_health.h"

#define FREQ 24000000ull

static struct hv_boot_health_input good(uint64_t second)
{
    return (struct hv_boot_health_input){.now = second * FREQ, .freq = FREQ, .guest_entered = true,
                                         .cpus_on = 8, .cpus_expected = 8, .all_cpus_moved = true};
}

/* Steps once a second over [from, to]; returns the second of the clear, 0 if none. */
static uint64_t run(struct hv_boot_health *state, uint64_t from, uint64_t to)
{
    uint64_t fired = 0;

    for (uint64_t s = from; s <= to; s++) {
        struct hv_boot_health_input in = good(s);
        if (hv_boot_health_step(state, &in)) {
            assert(!fired);
            fired = s;
        }
    }
    return fired;
}

static uint8_t scratch[16], fail_read_at, fail_write, stuck;
static unsigned reads, writes;

static bool read8(void *context, uint16_t reg, uint8_t *value)
{
    (void)context;
    if (++reads == fail_read_at)
        return false;
    *value = scratch[reg - 0x9f00];
    return true;
}

static bool write8(void *context, uint16_t reg, uint8_t value)
{
    (void)context;
    writes++;
    if (fail_write)
        return false;
    if (!stuck)
        scratch[reg - 0x9f00] = value;
    return true;
}

static enum hv_boot_health_clear_result clear(uint8_t counts, uint8_t *before)
{
    const struct hv_boot_health_pmu pmu = {.read8 = read8, .write8 = write8};

    for (unsigned i = 0; i < sizeof(scratch); i++)
        scratch[i] = 0xa0 + i;
    scratch[2] = counts;
    reads = writes = 0;
    enum hv_boot_health_clear_result result = hv_boot_health_clear(&pmu, 0x9f00, before);
    for (unsigned i = 0; i < sizeof(scratch); i++)
        assert(i == 2 || scratch[i] == 0xa0 + i); /* no other scratch byte changes */
    return result;
}

int main(void)
{
    struct hv_boot_health state = {0};
    struct hv_boot_health_input in;
    uint8_t before;

    /* Healthy: once, after the full window, never again. */
    assert(run(&state, 10, 309) == 0);
    assert(run(&state, 310, 2000) == 310);

    /* Any gap restarts the window: a CPU missing, a CPU stuck, the guest not entered. */
    for (int gap = 0; gap < 3; gap++) {
        state = (struct hv_boot_health){0};
        assert(run(&state, 10, 200) == 0);
        in = good(201);
        if (gap == 0)
            in.cpus_on = 7;
        else if (gap == 1)
            in.all_cpus_moved = false;
        else
            in.guest_entered = false;
        assert(!hv_boot_health_step(&state, &in));
        assert(run(&state, 202, 1000) == 502);
    }

    /* A reset, power-off or panic before the window ends it for this boot. */
    state = (struct hv_boot_health){0};
    assert(run(&state, 10, 200) == 0);
    in = good(201);
    in.guest_leaving = true;
    assert(!hv_boot_health_step(&state, &in));
    assert(run(&state, 202, 2000) == 0);

    /* Missing platform data and a clock running backwards never clear. */
    state = (struct hv_boot_health){0};
    in = good(1000);
    in.freq = 0;
    assert(!hv_boot_health_step(&state, &in) && !state.since);
    in = good(1000);
    in.cpus_expected = 0;
    assert(!hv_boot_health_step(&state, &in) && !state.since);
    assert(run(&state, 1000, 1000) == 0);
    assert(run(&state, 5, 5) == 0);

    /* The clear itself. */
    assert(clear(0x00, &before) == HV_BOOT_HEALTH_ALREADY_ZERO && writes == 0);
    assert(clear(0x32, &before) == HV_BOOT_HEALTH_CLEARED && before == 0x32 && !scratch[2] && writes == 1);
    fail_read_at = 1;
    assert(clear(0x32, &before) == HV_BOOT_HEALTH_READ_FAILED && writes == 0);
    fail_read_at = 2;
    assert(clear(0x32, &before) == HV_BOOT_HEALTH_READBACK_FAILED);
    fail_read_at = 0;
    stuck = 1;
    assert(clear(0x32, &before) == HV_BOOT_HEALTH_READBACK_FAILED);
    stuck = 0;
    fail_write = 1;
    assert(clear(0x32, &before) == HV_BOOT_HEALTH_WRITE_FAILED && scratch[2] == 0x32);

    puts("hv_boot_health_test: ok");
    return 0;
}
