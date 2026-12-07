/*
 * The Yamaha YMF262 (OPL3) as an ISA device: the FM synthesizer of a Sound
 * Blaster 16, and an AdLib card to the programs that ask for one.
 *
 * QEMU's own "adlib" device is an OPL2 (YM3812) and renders a whole audio
 * period (10 ms) at a time, with every register write of that period applied
 * before any of it. This one is an OPL3, emulated by Nuked OPL3 (waterbox/opl3,
 * LGPL-2.1-or-later), and it renders up to the machine's present moment before
 * each register write, so a note starts at the sample its write happened at.
 *
 * Ports: 0x388-0x38B (bank 0 address and data, bank 1 address and data), and
 * at the Sound Blaster's base 0x220-0x223 (the same) and 0x228-0x229 (bank 0).
 * The status register's two timers run on the machine's clock: a program
 * that starts one and reads the status register after the timer's period
 * sees it expired, which is how DOS programs find an AdLib card. Copied into
 * extern/qemu/hw/audio by waterbox/apply-patches.sh; the structure follows
 * QEMU's hw/audio/adlib.c.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qemu/module.h"
#include "qemu/timer.h"
#include "hw/audio/model.h"
#include "qemu/audio.h"
#include "hw/isa/isa.h"
#include "hw/core/qdev-properties.h"
#include "qom/object.h"

#include "opl3.h"

#define OPL3_DESC "Yamaha YMF262 (OPL3)"
#define TYPE_CHIMERA_OPL3 "chimera-opl3"
OBJECT_DECLARE_SIMPLE_TYPE(ChimeraOPL3State, CHIMERA_OPL3)

/* rendered samples waiting for the audio layer: a second of them at most */
#define FIFO_FRAMES 65536

struct ChimeraOPL3State {
    ISADevice parent_obj;

    AudioBackend *audio_be;
    uint32_t freq;
    uint32_t port;
    SWVoiceOut *voice;
    PortioList port_list;

    opl3_chip chip;
    uint16_t address[2];      /* the register each bank's data port writes */
    /* the timers: their values, whether running and masked, their flags */
    uint8_t timer_value[2];
    bool timer_on[2];
    bool timer_masked[2];
    bool timer_flag[2];
    int64_t timer_start_ns[2];

    /* the sample clock: samples rendered since t0 */
    int64_t t0_ns;
    uint64_t rendered;
    int16_t fifo[FIFO_FRAMES * 2];
    uint32_t fifo_read, fifo_count;
};

static void opl3_render_to_now(ChimeraOPL3State *s)
{
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    uint64_t target = muldiv64(now - s->t0_ns, s->freq, NANOSECONDS_PER_SECOND);
    while (s->rendered < target) {
        uint32_t at = (s->fifo_read + s->fifo_count) % FIFO_FRAMES;
        if (s->fifo_count == FIFO_FRAMES) {
            /* nobody took them for a second: the oldest go */
            s->fifo_read = (s->fifo_read + 1) % FIFO_FRAMES;
            s->fifo_count--;
        }
        OPL3_GenerateResampled(&s->chip, &s->fifo[at * 2]);
        s->fifo_count++;
        s->rendered++;
    }
}

/* the timers' periods: 80 us and 320 us steps */
static int64_t opl3_timer_period_ns(ChimeraOPL3State *s, int n)
{
    return (int64_t)(256 - s->timer_value[n]) * (n == 0 ? 80000 : 320000);
}

static void opl3_update_timer_flags(ChimeraOPL3State *s)
{
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    for (int n = 0; n < 2; n++) {
        if (s->timer_on[n] && !s->timer_masked[n] &&
            now - s->timer_start_ns[n] >= opl3_timer_period_ns(s, n)) {
            s->timer_flag[n] = true;
        }
    }
}

static uint32_t opl3_status(ChimeraOPL3State *s)
{
    opl3_update_timer_flags(s);
    uint32_t v = 0;
    if (s->timer_flag[0]) {
        v |= 0x40;
    }
    if (s->timer_flag[1]) {
        v |= 0x20;
    }
    if (v) {
        v |= 0x80;
    }
    return v;   /* the low bits read 0 on an OPL3 (6 on an OPL2) */
}

static void opl3_write_register(ChimeraOPL3State *s, uint16_t reg, uint8_t val)
{
    if (reg == 0x02 || reg == 0x03) {
        s->timer_value[reg - 2] = val;
    } else if (reg == 0x04) {
        if (val & 0x80) {
            s->timer_flag[0] = s->timer_flag[1] = false;   /* reset the flags */
            return;
        }
        int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
        s->timer_masked[0] = (val & 0x40) != 0;
        s->timer_masked[1] = (val & 0x20) != 0;
        for (int n = 0; n < 2; n++) {
            bool on = (val >> n) & 1;
            if (on && !s->timer_on[n]) {
                s->timer_start_ns[n] = now;
            }
            s->timer_on[n] = on;
        }
        return;
    }
    opl3_render_to_now(s);
    OPL3_WriteReg(&s->chip, reg, val);
}

static void opl3_ioport_write(void *opaque, uint32_t nport, uint32_t val)
{
    ChimeraOPL3State *s = opaque;
    int bank, data;
    if (nport >= 0x388 && nport <= 0x38b) {
        bank = (nport >> 1) & 1;
        data = nport & 1;
    } else if (nport >= s->port + 8) {
        bank = 0;
        data = nport & 1;
    } else {
        bank = ((nport - s->port) >> 1) & 1;
        data = (nport - s->port) & 1;
    }
    if (!data) {
        s->address[bank] = (uint16_t)((bank << 8) | (val & 0xff));
    } else {
        opl3_write_register(s, s->address[bank], val & 0xff);
    }
}

static uint32_t opl3_ioport_read(void *opaque, uint32_t nport)
{
    ChimeraOPL3State *s = opaque;
    /* the status register answers at every port; data ports read nothing */
    if ((nport & 1) == 0) {
        return opl3_status(s);
    }
    return 0xff;
}

/* the audio layer asks for up to `free` bytes: what has been rendered up to
 * the present moment */
static void opl3_callback(void *opaque, int free)
{
    ChimeraOPL3State *s = opaque;
    opl3_render_to_now(s);
    uint32_t frames = MIN((uint32_t)free / 4, s->fifo_count);
    while (frames) {
        uint32_t run = MIN(frames, FIFO_FRAMES - s->fifo_read);
        size_t wrote = audio_be_write(s->audio_be, s->voice,
                                      &s->fifo[s->fifo_read * 2], run * 4);
        uint32_t took = wrote / 4;
        if (took == 0) {
            break;
        }
        s->fifo_read = (s->fifo_read + took) % FIFO_FRAMES;
        s->fifo_count -= took;
        frames -= took;
    }
}

static MemoryRegionPortio opl3_portio_list[] = {
    { 0, 4, 1, .read = opl3_ioport_read, .write = opl3_ioport_write, },
    { 0, 2, 1, .read = opl3_ioport_read, .write = opl3_ioport_write, },
    { 0x388, 4, 1, .read = opl3_ioport_read, .write = opl3_ioport_write, },
    PORTIO_END_OF_LIST(),
};

static void opl3_realize(DeviceState *dev, Error **errp)
{
    ChimeraOPL3State *s = CHIMERA_OPL3(dev);
    struct audsettings as;

    if (!audio_be_check(&s->audio_be, errp)) {
        return;
    }
    OPL3_Reset(&s->chip, s->freq);
    s->t0_ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    as.freq = s->freq;
    as.nchannels = 2;
    as.fmt = AUDIO_FORMAT_S16;
    as.big_endian = HOST_BIG_ENDIAN;
    s->voice = audio_be_open_out(s->audio_be, s->voice, "opl3", s,
                                 opl3_callback, &as);
    if (!s->voice) {
        error_setg(errp, "Initializing audio voice failed");
        return;
    }
    audio_be_set_active_out(s->audio_be, s->voice, 1);

    opl3_portio_list[0].offset = s->port;
    opl3_portio_list[1].offset = s->port + 8;
    portio_list_init(&s->port_list, OBJECT(s), opl3_portio_list, s, "opl3");
    portio_list_add(&s->port_list, isa_address_space_io(&s->parent_obj), 0);
}

static const Property opl3_properties[] = {
    DEFINE_AUDIO_PROPERTIES(ChimeraOPL3State, audio_be),
    DEFINE_PROP_UINT32("iobase", ChimeraOPL3State, port, 0x220),
    DEFINE_PROP_UINT32("freq", ChimeraOPL3State, freq, 44100),
};

static void opl3_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    dc->realize = opl3_realize;
    set_bit(DEVICE_CATEGORY_SOUND, dc->categories);
    dc->desc = OPL3_DESC;
    device_class_set_props(dc, opl3_properties);
}

static const TypeInfo opl3_info = {
    .name          = TYPE_CHIMERA_OPL3,
    .parent        = TYPE_ISA_DEVICE,
    .instance_size = sizeof(ChimeraOPL3State),
    .class_init    = opl3_class_init,
};

static void opl3_register_types(void)
{
    type_register_static(&opl3_info);
}

type_init(opl3_register_types)
