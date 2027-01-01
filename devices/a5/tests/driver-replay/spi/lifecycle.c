// SPDX-License-Identifier: GPL-2.0-only
/* Simulate the Linux probe/unbind lifetime of one controller. */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

enum fault {
    OK, MAP, GPIO, GETCLK, DEFERCLK, ENABLE, ALLOC, NOIRQ,
    DEFERIRQ, REQUEST, REGALLOC, REGISTER, END
};
static const int expected[] = { 0, -ENXIO, -517, -ENOENT, -517, -EIO,
                                 -ENOMEM, -ENXIO, -517, -EBUSY, -ENOMEM, -EIO };
#define EPROBE_DEFER 517
#define PTR_ERR(p) ((intptr_t)(p))
#define IS_ERR(p) ((uintptr_t)(p) >= (uintptr_t)-4095)
#define ERR_PTR(n) ((void *)(intptr_t)(n))
#define __iomem
#define GFP_KERNEL 0
#define SPI_LSB_FIRST 1
#define SPI_BPW_MASK(n) (1U << ((n) - 1))
#define dev_info(...) ((void)0)
#define dev_err(...) ((void)0)
#define dev_err_probe(dev, err, ...) (err)
#define dev_name(dev) "mock"
#define dev_set_drvdata(dev, data) ((dev)->driver_data = (data))
#define dev_get_drvdata(dev) ((dev)->driver_data)
#define spin_lock_init(l) (*(l) = 1)
#define init_completion(c) (*(c) = 1)
#define REG_CLKDIV_MAX 2047
#define REG_CONFIG_SET 0x4018
enum { hx_spi_setup=1, hx_spi_transfer_one_message, hx_spi_irq };
struct clk { int ref, enabled; };
struct gpio_descs { int ndescs; };
struct device { void *of_node; void *driver_data; };
struct platform_device { struct device dev; };
struct hx_spi {
    struct spi_controller *master;
    struct clk *clk;
    void *base;
    struct gpio_descs *csgpio;
    unsigned clkfreq, clkdiv, config;
    int lock, done;
};
struct spi_controller {
    struct hx_spi spi;
    struct device dev;
    int mode_bits, flags, setup, transfer_one_message, bits_per_word_mask;
    int num_chipselect;
    bool devm_allocated;
};
static struct clk clockref;
static struct gpio_descs pins;
static struct spi_controller controllers[16];
static int fault, n_pins, supplied, seed, nr, hosts, irq, active, bad_order;
static int bus;
static char trace[32];
static void record(char c)
{
    size_t n = strlen(trace);
    assert(n + 1 < sizeof trace);
    trace[n] = c;
    trace[n+1] = 0;
}

/* Managed release runs in reverse order after the optional remove callback. */
typedef void (*release_fn)(struct device *, void *);
struct resource { release_fn release; void *data; };
static struct resource stack[8];
static unsigned count;
static void devm_spi_unregister(struct device *, void *);
static release_fn pending;
static void *devres_alloc(release_fn fn, size_t n, int flags)
{
    assert(!pending);
    if (fn == devm_spi_unregister && fault == REGALLOC) return NULL;
    pending = fn;
    void *p = calloc(1, n);
    assert(p);
    return p;
}
static void devres_free(void *p)
{
    assert(p && pending);
    pending = NULL;
    free(p);
}
static void devres_add(struct device *dev, void *p)
{
    assert(count < 8 && p && pending);
    stack[count++] = (struct resource){pending, p};
    pending = NULL;
}
static void release_all(struct device *dev)
{
    assert(!pending);
    while (count) {
        struct resource r = stack[--count];
        r.release(dev, r.data);
        free(r.data);
    }
    dev->driver_data = NULL;
}

static void *devm_platform_ioremap_resource(struct platform_device *p, int n)
{
    return fault == MAP ? ERR_PTR(-ENXIO) : &bus;
}
static int gpiod_count(struct device *dev, const char *id)
{
    return n_pins ? n_pins : -ENOENT;
}
static struct gpio_descs *devm_gpiod_get_array(struct device *dev, const char *id, int flags)
{
    assert(n_pins);
    pins.ndescs = n_pins;
    return fault == GPIO ? ERR_PTR(-EPROBE_DEFER) : &pins;
}
static int of_property_read_u32(void *node, const char *what, unsigned *v)
{
    if (!supplied) return -ENOENT;
    *v = !strcmp(what,"apple,clkdiv") ? 7 : 0x401c;
    return 0;
}
static struct clk *clk_get(struct device *d, const char *name)
{
    if (fault == GETCLK || fault == DEFERCLK) return ERR_PTR(expected[fault]);
    assert(!clockref.ref);
    clockref.ref++;
    return &clockref;
}
static void clk_put(struct clk *c)
{
    assert(c == &clockref && c->ref == 1);
    c->ref--;
}
static int clk_prepare_enable(struct clk *c)
{
    assert(c->ref);
    if (fault == ENABLE) return -EIO;
    c->enabled++;
    return 0;
}
static void clk_disable_unprepare(struct clk *c)
{
    assert(c->ref && c->enabled > seed);
    if (active || irq) bad_order++;
    c->enabled--;
    record('C');
}
static unsigned clk_get_rate(struct clk *c)
{
    assert(c->enabled > seed);
    return 24000000;
}
static struct spi_controller *__spi_alloc_controller(struct device *dev,
                                                      unsigned size, bool slave)
{
    assert(!slave && size == sizeof(struct hx_spi) && nr < 16);
    if (fault == ALLOC) return NULL;
    hosts++;
    return &controllers[nr++];
}
#define spi_alloc_master(dev, size) __spi_alloc_controller(dev, size, false)
#define spi_controller_get_devdata(ctlr) (&(ctlr)->spi)
static void spi_controller_put(struct spi_controller *host)
{
    assert(hosts > 0 && !active);
    if (irq) bad_order++;
    --hosts;
    record('H');
}
static int platform_get_irq(struct platform_device *dev, int n)
{
    if (fault == DEFERIRQ || fault == NOIRQ) return expected[fault];
    return 22;
}
static void free_interrupt(struct device *dev, void *res)
{
    assert(irq && !active);
    irq = 0;
    record('I');
}
static int devm_request_irq(struct device *dev, int n, int fn, int flags,
                            const char *name, struct hx_spi *spi)
{
    assert(!irq && n == 22 && fn == hx_spi_irq && spi->lock && spi->done);
    if (fault == REQUEST) return -EBUSY;
    devres_add(dev, devres_alloc(free_interrupt, 1, 0));
    irq = 1;
    return 0;
}
static int spi_register_controller(struct spi_controller *h)
{
    assert(irq && !active && hosts && h->spi.master == h);
    assert(h->spi.clk == &clockref && h->spi.clkfreq == 24000000);
    assert(h->spi.base == &bus && h->spi.csgpio == (n_pins ? &pins : NULL));
    assert(h->num_chipselect == (n_pins ? n_pins : 1));
    assert(h->spi.clkdiv == (supplied ? 7U : 4U));
    assert(h->spi.config == (supplied ? 0x401cU : REG_CONFIG_SET));
    if (fault == REGISTER) return -EIO;
    active = 1;
    return 0;
}
static void spi_unregister_controller(struct spi_controller *h)
{
    assert(active && irq);
    record('U');
    active = 0;
    if (!h->devm_allocated) spi_controller_put(h);
}

#ifdef CORE
#include "kernel.inc"
#else
/* Portable model of the Linux 6.12 clock and SPI devres callbacks. */
static void drop_clock(struct device *dev, void *p)
{
    if (*(bool *)p) clk_disable_unprepare(&clockref);
    clk_put(&clockref);
}
static struct clk *get_clock(struct device *dev, bool enable)
{
    struct clk *clk = clk_get(dev, NULL);
    if (IS_ERR(clk)) return clk;
    if (enable && clk_prepare_enable(clk)) {
        clk_put(clk);
        return ERR_PTR(-EIO);
    }
    bool *action = devres_alloc(drop_clock, sizeof(bool), 0);
    *action = enable;
    devres_add(dev, action);
    return clk;
}
#define devm_clk_get(dev, id) get_clock(dev, false)
#define devm_clk_get_enabled(dev, id) get_clock(dev, true)
static void drop_controller(struct device *dev, void *p)
{
    spi_controller_put(*(struct spi_controller **)p);
}
static struct spi_controller *__devm_spi_alloc_controller(struct device *dev,
                                                           unsigned size, bool slave)
{
    struct spi_controller *h = __spi_alloc_controller(dev,size,slave);
    if (h) {
        struct spi_controller **pp = devres_alloc(drop_controller, sizeof(h), 0);
        h->devm_allocated = true;
        *pp = h;
        devres_add(dev, pp);
    }
    return h;
}
static void devm_spi_unregister(struct device *dev, void *p)
{
    spi_unregister_controller(*(struct spi_controller **)p);
}
static int devm_spi_register_controller(struct device *dev, struct spi_controller *h)
{
    struct spi_controller **pp = devres_alloc(devm_spi_unregister, sizeof(h), 0);
    if (!pp) return -ENOMEM;
    int rc = spi_register_controller(h);
    if (rc) devres_free(pp);
    else {
        *pp = h;
        devres_add(dev, pp);
    }
    return rc;
}
#endif

#define devm_spi_alloc_host(dev, size) __devm_spi_alloc_controller(dev, size, false)
#include "driver.inc"

static void begin(int seed_count)
{
    seed = seed_count;
    clockref = (struct clk){0,seed};
    nr = hosts = bad_order = 0;
    memset(controllers, 0, sizeof controllers);
}
static void cycle(int event)
{
    struct platform_device p = {0};
    fault = event;
    trace[0] = 0;
    assert(!active && !irq);
    int rc = hx_spi_probe(&p);
    assert(rc == expected[event]);
    if (!rc) {
        assert(active && irq && hosts && clockref.enabled > seed);
#ifdef REMOVE
        hx_spi_remove(&p);
#endif
    }
    release_all(&p.dev);
    assert(!active && !irq && !clockref.ref && !pending);
}

int main(void)
{
    int cases = 0, unbalanced = 0, bad_remove = 0, leaked_controllers = 0;
    for (n_pins = 0; n_pins <= 2; n_pins += 2)
        for (supplied = 0; supplied <= 1; ++supplied)
            for (int seeded=0; seeded<2; ++seeded)
                for (int f=OK; f<END; ++f) {
                    if (!n_pins && f == GPIO) continue;
                    begin(seeded);
                    cycle(f);
                    cases++;
                    if (f == OK && (bad_order || strcmp(trace, "UIHC"))) bad_remove++;
                    if (clockref.enabled != seed) unbalanced++;
                    if (hosts) leaked_controllers++;
                }
    printf("cases=%d clock imbalance=%d controller imbalance=%d early release on detach=%d\n",
           cases,unbalanced,leaked_controllers,bad_remove);
    n_pins = supplied = 0;
    begin(1);
    for (int i=0; i<10; ++i) cycle(DEFERIRQ);
    cycle(OK);
    printf("after 10 IRQ deferrals and a normal attach/detach: extra clocks=%d hosts=%d order=%s\n",
           clockref.enabled-seed,hosts,trace);
    assert(cases==92);
    return unbalanced || leaked_controllers || bad_remove || hosts || clockref.enabled!=seed;
}
