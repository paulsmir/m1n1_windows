/*
 * Consoles of a standalone boot once the guest runs, with the real iodev.c and
 * the real USB CDC code (usb_dwc3.c): UART and framebuffer off, USB on, and no
 * print or flush that waits for a Mac.  The controller registers are memory;
 * an event count of zero is a host that reads nothing.
 */
#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
/* types.h defines these three itself, not the way the host does. */
#define uintptr_t m1n1_uintptr_t
#define ptrdiff_t m1n1_ptrdiff_t
#define ssize_t   m1n1_ssize_t
#include "../src/memory.h"
#include "../src/utils.h"
#define mmu_active()  true
#define is_boot_cpu() true

/* The controller accepts every endpoint command at once. */
static unsigned commands;
static int fake_poll32(u64 addr, u32 mask, u32 target, u32 timeout)
{
    (void)timeout;
    commands++;
    write32(addr, (read32(addr) & ~mask) | target);
    return 0;
}
#define poll32 fake_poll32

#include "../src/ringbuffer.c"
#include "../src/usb_dwc3_bulk_state.c"
#include "../src/iodev.c"
#undef dprintf
#define dprintf(...)
#include "../src/usb_dwc3.c"
#include "../src/hv_standalone_console.h"

#undef printf
int printf(const char *, ...);
unsigned int alarm(unsigned int);
void abort(void);
#define CHECK(x)                                                                                   \
    do {                                                                                           \
        if (!(x)) {                                                                                \
            printf("%s:%d: %s\n", __FILE__, __LINE__, #x);                                         \
            abort();                                                                               \
        }                                                                                          \
    } while (0)

/* Platform surface */
int debug_printf(const char *fmt, ...)
{
    (void)fmt;
    return 0;
}
void spin_init(spinlock_t *lock)
{
    lock->lock = -1;
    lock->count = 0;
}
bool spin_try_lock(spinlock_t *lock)
{
    lock->count++;
    return true;
}
void spin_lock(spinlock_t *lock)
{
    lock->count++;
}
void spin_unlock(spinlock_t *lock)
{
    CHECK(lock->count > 0);
    lock->count--;
}
static u64 now_usec;
u64 timeout_calculate(u32 usec)
{
    return now_usec + usec;
}
bool timeout_expired(u64 timeout)
{
    return ++now_usec > timeout;
}
void udelay(u32 usec)
{
    now_usec += usec;
}
void flush_and_reboot(void)
{
    abort();
}
void *adt;
const void *adt_getprop(const void *tree, int offset, const char *name, u32 *len)
{
    (void)tree, (void)offset, (void)name, (void)len;
    return NULL;
}
void *memalign(size_t align, size_t size)
{
    void *p = NULL;
    return posix_memalign(&p, align, size) ? NULL : p;
}
int dart_map(dart_dev_t *dart, uintptr_t iova, void *bfr, size_t len)
{
    (void)dart, (void)iova, (void)bfr, (void)len;
    return 0;
}
void dart_unmap(dart_dev_t *dart, uintptr_t iova, size_t len)
{
    (void)dart, (void)iova, (void)len;
}
void dart_shutdown(dart_dev_t *dart)
{
    (void)dart;
}

/* UART and framebuffer: only count what reaches them. */
static size_t uart_bytes, fb_bytes;
static bool yes(void *opaque)
{
    (void)opaque;
    return true;
}
static ssize_t uart_sink(void *opaque, const void *buf, size_t len)
{
    (void)opaque, (void)buf;
    uart_bytes += len;
    return len;
}
static ssize_t fb_sink(void *opaque, const void *buf, size_t len)
{
    (void)opaque, (void)buf;
    fb_bytes += len;
    return len;
}
static const struct iodev_ops uart_ops = {.can_write = yes, .write = uart_sink};
static const struct iodev_ops fb_ops = {.can_write = yes, .write = fb_sink};
static const struct iodev_ops no_ops = {0};
struct iodev iodev_uart = {.ops = &uart_ops, .usage = USAGE_CONSOLE | USAGE_UARTPROXY};
struct iodev iodev_fb = {.ops = &fb_ops, .usage = USAGE_CONSOLE};
struct iodev iodev_log = {.ops = &no_ops};
struct iodev iodev_usb_vuart = {.ops = &no_ops};

/* The ops table of usb.c, pipe 0. */
static bool usb_can_write(void *d) { return usb_dwc3_can_write(d, CDC_ACM_PIPE_0); }
static size_t usb_space(void *d) { return usb_dwc3_write_space(d, CDC_ACM_PIPE_0); }
static ssize_t usb_write(void *d, const void *b, size_t n) { return usb_dwc3_write(d, CDC_ACM_PIPE_0, b, n); }
static ssize_t usb_queue(void *d, const void *b, size_t n) { return usb_dwc3_queue(d, CDC_ACM_PIPE_0, b, n); }
static void usb_flush(void *d) { usb_dwc3_flush(d, CDC_ACM_PIPE_0); }
static bool usb_flush_dl(void *d, u64 t) { return usb_dwc3_flush_deadline(d, CDC_ACM_PIPE_0, t); }
static void usb_events(void *d) { usb_dwc3_handle_events(d); }
static const struct iodev_ops usb_ops = {
    .can_write = usb_can_write, .write_space = usb_space, .write = usb_write, .queue = usb_queue,
    .flush = usb_flush, .flush_deadline = usb_flush_dl, .handle_events = usb_events,
};

static u8 regs[0x10000] __attribute__((aligned(16384)));
static struct iodev usb = {.ops = &usb_ops, .usage = USAGE_CONSOLE | USAGE_UARTPROXY};

/* 98 bytes: the mean length of the 832 per-mapping lines of EXP3206. */
static const char line[] = "HV: retained op=3 seq=416 status=0 root=0x9fff78000 epoch=1 "
                           "va=ffffffa000220000 count=207 flags=7\r\n";
#define LINE (sizeof(line) - 1)

static u64 host_ns(void)
{
    return mrs(CNTVCT_EL0) * 1000000000UL / mrs(CNTFRQ_EL0);
}

int main(void)
{
    dwc3_dev_t *dev = (write32((u64)regs + DWC3_GSNPSID, 0x33310000), usb_dwc3_init((u64)regs, NULL));
    ringbuffer_t *ring = dev->pipe[CDC_ACM_PIPE_0].device2host;
    iodev_usage_t saved[IODEV_USB_VUART];

    CHECK(dev && ring);
    commands = 0;
    now_usec = 0;
    alarm(20); /* a wait is a failure, not a hung suite */
    usb.opaque = dev;
    iodev_register_device(IODEV_USB0, &usb);

    /* Before the hand-over everything prints, as before. */
    iodev_console_write(line, LINE);
    CHECK(uart_bytes == LINE && fb_bytes == LINE);

    hv_standalone_consoles_off(saved);
    CHECK(iodev_get_usage(IODEV_UART) == 0 && iodev_get_usage(IODEV_FB) == 0);
    CHECK(iodev_get_usage(IODEV_USB0) == (USAGE_CONSOLE | USAGE_UARTPROXY));

    /* 1. No Mac: nothing on UART or panel, no controller command, no wait. */
    for (int i = 0; i < 20000; i++)
        iodev_console_write(line, LINE);
    iodev_console_kick();
    iodev_console_flush();
    CHECK(uart_bytes == LINE && fb_bytes == LINE);
    CHECK(commands == 0 && now_usec == 0 && ringbuffer_get_used(ring) == 0);

    /* 2. A Mac opens the port: it gets the newest 8 KiB and then every line. */
    dev->pipe[CDC_ACM_PIPE_0].ready = true;
    iodev_console_write(line, LINE);
    CHECK(commands == 1);
    CHECK(ringbuffer_get_used(ring) + dev->endpoints[USB_LEP_CDC_BULK_IN].xfer_submitted ==
          CONSOLE_BUFFER_SIZE + LINE);

    /* 3. The cable is pulled with the port open: the transfer never ends and the
     * port still counts as open.  The ring fills, then output is dropped. */
    for (int i = 0; i < 30000; i++)
        iodev_console_write(line, LINE);
    CHECK(commands == 1 && now_usec == 0);
    CHECK(ringbuffer_get_free(ring) < LINE + CONSOLE_BUFFER_SIZE);
    /* CPU_ON and the panic path flush the console with the guest up. */
    iodev_console_flush();
    CHECK(now_usec <= IODEV_RESET_FLUSH_USEC + 1);

    /* 4. The 414 lines of the 207 mappings, one command each, host reading. */
    u8 *sink = malloc(CDC_BUFFER_SIZE);
    ringbuffer_read(sink, CDC_BUFFER_SIZE, ring);
    dev->endpoints[USB_LEP_CDC_BULK_IN].xfer_in_progress = false;
    iodev_console_write(line, LINE);
    commands = 0;
    u64 t = host_ns();
    for (int i = 0; i < 414; i++) {
        dev->endpoints[USB_LEP_CDC_BULK_IN].xfer_in_progress = false;
        iodev_console_write(line, LINE);
    }
    t = host_ns() - t;
    printf("414 lines, USB only: %lu us on this Mac, %u controller commands\n", t / 1000, commands);
    CHECK(commands <= 414 && t < 14000000);
    CHECK(uart_bytes == LINE && fb_bytes == LINE);

    /* 5. A return from the hand-over: both print again, new lines only. */
    hv_standalone_consoles_restore(saved);
    iodev_console_write(line, LINE);
    CHECK(uart_bytes == 2 * LINE && fb_bytes == 2 * LINE);
    CHECK(iodev_get_usage(IODEV_UART) == (USAGE_CONSOLE | USAGE_UARTPROXY));
    CHECK(iodev_get_usage(IODEV_FB) == USAGE_CONSOLE);

    printf("hv_standalone_console_test: ok\n");
    return 0;
}
