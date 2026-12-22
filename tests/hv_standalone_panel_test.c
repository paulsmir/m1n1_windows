/*
 * The stop and panic screens with the real panel console (fb.c), iodev.c and
 * hv_standalone_stop.c: readable before the hand-over and also after it, when
 * the UART and panel consoles are off.
 */
#include <limits.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#define uintptr_t m1n1_uintptr_t
#define ptrdiff_t m1n1_ptrdiff_t
#define ssize_t   m1n1_ssize_t
#include "../src/memory.h"
#include "../src/utils.h"
#define mmu_active()  true
#define is_boot_cpu() true
#include "../src/iodev.c"
#undef dprintf
#define dprintf(...)
#include "../src/fb.c"
#include "../src/hv_standalone_stop.c"
#include "../src/hv_standalone_console.h"

#undef printf
int printf(const char *, ...);
int vsnprintf(char *, size_t, const char *, va_list);
void abort(void);
#define CHECK(x)                                                                                   \
    do {                                                                                           \
        if (!(x)) {                                                                                \
            printf("%s:%d: %s\n", __FILE__, __LINE__, #x);                                         \
            abort();                                                                               \
        }                                                                                          \
    } while (0)

#define W 640
#define H 480
static u32 iboot_fb[W * H] ALIGNED(16384), guest_fb[W * H] ALIGNED(16384);
static bool guest_latched;
static u32 held_ms;

struct boot_args cur_boot_args;
u32 chip_id, board_id;
u8 _binary_build_bootlogo_48_bin_start[48 * 48 * 4], _binary_build_bootlogo_128_bin_start[128 * 128 * 4],
    _binary_build_bootlogo_256_bin_start[256 * 256 * 4], _binary_build_font_bin_start[96 * 8 * 16],
    _binary_build_font_retina_bin_start[96 * 16 * 32];

int debug_printf(const char *fmt, ...)
{
    char text[512];
    va_list args;

    va_start(args, fmt);
    int len = vsnprintf(text, sizeof(text), fmt, args);
    va_end(args);
    iodev_console_write(text, min(len, (int)sizeof(text) - 1));
    return len;
}
void spin_lock(spinlock_t *lock) { lock->count++; }
bool spin_try_lock(spinlock_t *lock) { lock->count++; return true; }
void spin_unlock(spinlock_t *lock) { lock->count--; }
u64 timeout_calculate(u32 usec) { return usec; }
bool timeout_expired(u64 timeout) { (void)timeout; return true; }
void udelay(u32 usec) { held_ms += usec / 1000; }
void memcpy128(void *d, void *s, size_t n) { memcpy(d, s, n); }
void memcpy32(void *d, void *s, size_t n) { memcpy(d, s, n); }
void memset32(void *d, u32 v, size_t n) { for (u32 *p = d; n >= 4; n -= 4) *p++ = v; }
void memset64(void *d, u64 v, size_t n) { for (u64 *p = d; n >= 8; n -= 8) *p++ = v; }
void dc_cvac_range(void *addr, size_t length) { (void)addr, (void)length; }
void mmu_add_mapping(u64 from, u64 to, size_t size, u8 attr, u64 perms)
{
    (void)from, (void)to, (void)size, (void)attr, (void)perms;
}
bool payload_logo(void **a, void **b) { (void)a, (void)b; return false; }
bool display_guest_surface_info(u64 *pa, u32 *width, u32 *height, u32 *stride)
{
    *pa = (u64)guest_fb, *width = W, *height = H, *stride = W * 4;
    return guest_latched;
}

static size_t uart_bytes;
static bool yes(void *opaque) { (void)opaque; return true; }
static ssize_t uart_sink(void *opaque, const void *buf, size_t len)
{
    (void)opaque, (void)buf;
    uart_bytes += len;
    return len;
}
static const struct iodev_ops uart_ops = {.can_write = yes, .write = uart_sink}, no_ops = {0};
struct iodev iodev_uart = {.ops = &uart_ops, .usage = USAGE_CONSOLE | USAGE_UARTPROXY};
struct iodev iodev_log = {.ops = &no_ops}, iodev_usb_vuart = {.ops = &no_ops};

static u32 lit(const u32 *panel)
{
    u32 n = 0;
    for (u32 i = 0; i < W * H; i++)
        n += panel[i] != 0;
    return n;
}
/* Old text in the console's own buffer must not pass for new text. */
static void wipe(void)
{
    fb_clear_console();
    memset(fb.ptr, 0, fb.size);
    memset(iboot_fb, 0, sizeof(iboot_fb));
    memset(guest_fb, 0, sizeof(guest_fb));
}
#define CHAR (8 * 16) /* every font pixel is lit */

int main(void)
{
    iodev_usage_t saved[IODEV_USB_VUART];

    memset(_binary_build_font_bin_start, 0xff, sizeof(_binary_build_font_bin_start));
    cur_boot_args.video.base = (u64)iboot_fb;
    cur_boot_args.video.stride = W * 4;
    cur_boot_args.video.width = W;
    cur_boot_args.video.height = H;
    cur_boot_args.video.depth = 32;
    fb_init(true);
    fb_set_active(true);

    /* A refusal before the hand-over, no guest surface yet: iBoot's framebuffer. */
    hv_standalone_stop_note("STAGE2", "agx-g2-broker");
    wipe();
    hv_standalone_stop_show();
    CHECK(lit(iboot_fb) > 200 * CHAR && lit(guest_fb) == 0);

    /* The hand-over: the surface is Windows' own now and prints leave it alone. */
    guest_latched = true;
    hv_standalone_consoles_off(saved);
    wipe();
    size_t uart_before = uart_bytes;
    debug_printf("HV: retained op=3 seq=416 status=0\n");
    CHECK(lit(iboot_fb) == 0 && lit(guest_fb) == 0 && uart_bytes == uart_before);

    /* A refusal after it still reaches the panel Windows would have used. */
    hv_standalone_stop_show();
    CHECK(lit(guest_fb) > 200 * CHAR);
    CHECK(uart_bytes == uart_before);

    /* Once the guest runs the panel is its own: a panic draws nothing and does not hold. */
    hv_standalone_consoles_off(saved);
    hv_standalone_stop_guest_entered();
    wipe();
    hv_standalone_panic_hold();
    CHECK(lit(guest_fb) == 0 && held_ms == 0);

    /* A panic with the consoles off and no guest running: shown and held. */
    guest_entered = false;
    wipe();
    hv_standalone_panic_hold();
    CHECK(lit(guest_fb) > 50 * CHAR && held_ms == PANIC_HOLD_MS);

    printf("hv_standalone_panel_test: ok\n");
    return 0;
}
