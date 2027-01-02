/*
 * QTest for what the SPARCstation 5's CS4231 records of its input
 *
 * The audiodev's input is fed through the D-Bus display (the other
 * backends have no known signal to give): each Read is answered with a
 * steady value, another one for each channel, so silence that the codec
 * filled in shows in the recording, wherever it is. 0.4 s are recorded in
 * 16-bit stereo and mono at 8000 Hz, with and without the codec's output
 * mixer in use (AUX1 unmuted, as NetBSD leaves it, or the digital loopback
 * on), and once more with QEMU held up: the virtual machine is stopped
 * while its clock goes on for 12 ms and then continues, so the timers run
 * late, as on a busy host. The input then has one period for the whole
 * time, and the recording must not have silence for the rest. (The stop
 * also restarts the output's rate; its buffer is long enough here to take
 * what the mixer makes for all of the time, as when only the timers are
 * late.) In the cases "behind" it isn't, and the mixer has been held up
 * for longer than a second in all when the recording starts: that must not
 * matter then, for the input nor for the mixed output (with the input in
 * it through AUX1, at 0 dB).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qemu/sockets.h"
#include "qemu/dbus.h"
#include "qemu/thread.h"
#include "qemu/bswap.h"
#include <gio/gio.h>
#include <gio/gunixfdlist.h>
#include "libqtest.h"
#include "ui/dbus-display1.h"

/* SPARCstation 5 */
#define CS_BASE         0x6c000000ULL
#define IOMMU_BASE      0x10000000ULL
#define CS_IAR          (CS_BASE + 0x00)
#define CS_IDR          (CS_BASE + 0x04)
#define APC_CSR         (CS_BASE + 0x10)
#define APC_CC          (CS_BASE + 0x24)
#define APC_CNVA        (CS_BASE + 0x28)
#define APC_CNC         (CS_BASE + 0x2c)
#define APC_CMI         0x00000200
#define APC_CDMA_GO     0x00000004

#define CS_LADC         0
#define CS_RADC         1
#define CS_ADC_MIXED    0xc0            /* record the mixed output */
#define CS_LAUX1        2
#define CS_RAUX1        3
#define CS_PFMT         8
#define CS_ICONF        9
#define CS_CEN          0x02
#define CS_MODE         12
#define CS_MODE2        0x40
#define CS_LOOPBACK     13
#define CS_LBE          0x01
#define CS_CFMT         28
#define CS_FMT_S16BE    0xc0            /* 16-bit big endian, 8000 Hz */
#define CS_FMT_STEREO   0x10

#define IOPTE_TABLE     0x200000ULL
#define BUF_RAM         0x100000ULL
#define BUF_DVMA        0xff000000U
#define PAGE            0x1000
#define FRAMES          3200            /* 0.4 s at 8000 Hz */
#define SKIP            400             /* 50 ms: the voices start */

#define LEFT            8000            /* what the input gives */
#define RIGHT           (-4000)

typedef struct Input {
    QTestState *qts;
    GDBusConnection *conn;
    GThread *thread;
    GMainContext *context;
    GMainLoop *loop;
    QemuSemaphore ready;
    int fd;
} Input;

static GDBusConnection *p2p_from_fd(int fd)
{
    g_autoptr(GError) err = NULL;
    g_autoptr(GSocket) socket = NULL;
    g_autoptr(GSocketConnection) socketc = NULL;
    GDBusConnection *conn;

    socket = g_socket_new_from_fd(fd, &err);
    g_assert_no_error(err);
    socketc = g_socket_connection_factory_create_connection(socket);
    conn = g_dbus_connection_new_sync(
        G_IO_STREAM(socketc), NULL,
        G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT |
        G_DBUS_CONNECTION_FLAGS_DELAY_MESSAGE_PROCESSING,
        NULL, NULL, &err);
    g_assert_no_error(err);
    return conn;
}

static gboolean in_init(QemuDBusDisplay1AudioInListener *object,
                        GDBusMethodInvocation *inv, guint64 id, guchar bits,
                        gboolean is_signed, gboolean is_float, guint freq,
                        guchar nchannels, guint bytes_per_frame,
                        guint bytes_per_second, gboolean be, gpointer opaque)
{
    g_assert_cmpuint(bits, ==, 16);
    g_assert_true(is_signed);
    g_assert_cmpuint(nchannels, ==, 2);
    qemu_dbus_display1_audio_in_listener_complete_init(object, inv);
    return DBUS_METHOD_INVOCATION_HANDLED;
}

static gboolean in_enabled(QemuDBusDisplay1AudioInListener *object,
                           GDBusMethodInvocation *inv, guint64 id,
                           gboolean enabled, gpointer opaque)
{
    qemu_dbus_display1_audio_in_listener_complete_set_enabled(object, inv);
    return DBUS_METHOD_INVOCATION_HANDLED;
}

/* All that is asked for, at once */
static gboolean in_read(QemuDBusDisplay1AudioInListener *object,
                        GDBusMethodInvocation *inv, guint64 id, guint64 size,
                        gpointer opaque)
{
    g_autofree int16_t *pcm = g_malloc(size);
    gsize i;

    for (i = 0; i < size / 2; i++) {
        pcm[i] = i & 1 ? RIGHT : LEFT;
    }
    qemu_dbus_display1_audio_in_listener_complete_read(
        object, inv, g_variant_new_fixed_array(G_VARIANT_TYPE_BYTE, pcm,
                                               size, 1));
    return DBUS_METHOD_INVOCATION_HANDLED;
}

/* QEMU waits for the answers in its main loop: they need their own thread */
static gpointer input_thread(gpointer opaque)
{
    Input *in = opaque;
    g_autoptr(GDBusConnection) conn = NULL;
    g_autoptr(GError) err = NULL;
    QemuDBusDisplay1AudioInListener *iface;

    g_main_context_push_thread_default(in->context);
    conn = p2p_from_fd(in->fd);
    iface = qemu_dbus_display1_audio_in_listener_skeleton_new();
    g_object_connect(iface,
                     "signal::handle-init", in_init, NULL,
                     "signal::handle-set-enabled", in_enabled, NULL,
                     "signal::handle-read", in_read, NULL,
                     NULL);
    g_dbus_interface_skeleton_export(G_DBUS_INTERFACE_SKELETON(iface), conn,
                                     DBUS_DISPLAY1_ROOT "/AudioInListener",
                                     &err);
    g_assert_no_error(err);
    g_dbus_connection_start_message_processing(conn);
    qemu_sem_post(&in->ready);
    g_main_loop_run(in->loop);
    g_dbus_interface_skeleton_unexport(G_DBUS_INTERFACE_SKELETON(iface));
    g_object_unref(iface);
    g_main_context_pop_thread_default(in->context);
    return NULL;
}

static void input_start(Input *in, const char *out)
{
    g_autoptr(GError) err = NULL;
    g_autoptr(GUnixFDList) fds = g_unix_fd_list_new();
    g_autoptr(QemuDBusDisplay1AudioProxy) audio = NULL;
    int pair[2], idx;

    in->qts = qtest_initf("-machine SS-5,audiodev=snd0 "
                          "-audiodev dbus,id=snd0%s "
                          "-display dbus,p2p=yes,audiodev=snd0", out);
    g_assert_cmpint(qemu_socketpair(AF_UNIX, SOCK_STREAM, 0, pair), ==, 0);
    qtest_qmp_add_client(in->qts, "@dbus-display", pair[1]);
    in->conn = p2p_from_fd(pair[0]);
    g_dbus_connection_start_message_processing(in->conn);

    audio = QEMU_DBUS_DISPLAY1_AUDIO_PROXY(
        qemu_dbus_display1_audio_proxy_new_sync(
            in->conn, G_DBUS_PROXY_FLAGS_NONE, NULL,
            DBUS_DISPLAY1_ROOT "/Audio", NULL, &err));
    g_assert_no_error(err);

    g_assert_cmpint(qemu_socketpair(AF_UNIX, SOCK_STREAM, 0, pair), ==, 0);
    idx = g_unix_fd_list_append(fds, pair[1], &err);
    g_assert_no_error(err);
    close(pair[1]);
    in->fd = pair[0];
    in->context = g_main_context_new();
    in->loop = g_main_loop_new(in->context, FALSE);
    qemu_sem_init(&in->ready, 0);
    in->thread = g_thread_new("input", input_thread, in);
    qemu_dbus_display1_audio_call_register_in_listener_sync(
        QEMU_DBUS_DISPLAY1_AUDIO(audio), g_variant_new_handle(idx),
        G_DBUS_CALL_FLAGS_NONE, -1, fds, NULL, NULL, &err);
    g_assert_no_error(err);
    qemu_sem_wait(&in->ready);
}

static void input_stop(Input *in)
{
    qtest_quit(in->qts);
    g_main_loop_quit(in->loop);
    g_thread_join(in->thread);
    g_main_loop_unref(in->loop);
    g_main_context_unref(in->context);
    qemu_sem_destroy(&in->ready);
    g_clear_object(&in->conn);
}

static void codec_write(QTestState *qts, uint8_t reg, uint8_t val)
{
    qtest_writeb(qts, CS_IAR, reg);
    qtest_writeb(qts, CS_IDR, val);
}

typedef struct Case {
    const char *name;
    uint8_t aux1, loopback;     /* I2 and I3, and I13 */
    uint8_t source;             /* I0 and I1 */
    int channels;
    bool late;                  /* the timers run late while it records */
    bool behind;                /* ... and long before */
} Case;

/* The host does something else for a while */
static void hold_up(QTestState *qts, int ms)
{
    qtest_qmp_assert_success(qts, "{ 'execute': 'stop' }");
    qtest_clock_step(qts, ms * 1000 * 1000);
    qtest_qmp_assert_success(qts, "{ 'execute': 'cont' }");
}

/* Record FRAMES frames */
static void test_case(const void *data)
{
    const Case *c = data;
    int channels = c->channels;
    g_autofree uint8_t *raw = NULL;
    uint32_t len = FRAMES * channels * 2;
    Input in = { };
    QTestState *qts;
    int i, ch, silent = 0, ms;

    input_start(&in, c->behind ? "" : ",out.buffer-length=500000");
    qts = in.qts;
    for (i = 0; i < DIV_ROUND_UP(len, PAGE); i++) {
        qtest_writel(qts, IOPTE_TABLE + 4 * i,
                     ((BUF_RAM + i * PAGE) >> 4) | 0x6);
    }
    qtest_writel(qts, IOMMU_BASE + 4, IOPTE_TABLE >> 4);
    qtest_writel(qts, IOMMU_BASE, 0x1);

    codec_write(qts, CS_MODE, CS_MODE2);
    codec_write(qts, CS_PFMT, CS_FMT_S16BE | CS_FMT_STEREO);
    codec_write(qts, CS_CFMT,
                CS_FMT_S16BE | (channels == 2 ? CS_FMT_STEREO : 0));
    codec_write(qts, CS_LADC, c->source);
    codec_write(qts, CS_RADC, c->source);
    codec_write(qts, CS_LAUX1, c->aux1);
    codec_write(qts, CS_RAUX1, c->aux1);
    codec_write(qts, CS_LOOPBACK, c->loopback);
    for (i = 0; c->behind && i < 100; i++) {
        hold_up(qts, 40);
        qtest_clock_step(qts, 10 * 1000 * 1000);
    }

    qtest_writel(qts, APC_CNVA, BUF_DVMA);
    qtest_writel(qts, APC_CNC, len);
    qtest_writel(qts, APC_CSR, APC_CDMA_GO);
    codec_write(qts, CS_ICONF, CS_CEN);

    for (ms = 0; !(qtest_readl(qts, APC_CSR) & APC_CMI); ms++) {
        g_assert_cmpint(ms, <, 4 * FRAMES / 8);
        if (c->late && ms % 10 == 9) {
            hold_up(qts, 12);
        }
        qtest_clock_step(qts, 1000 * 1000);
    }

    raw = g_malloc(len);
    qtest_memread(qts, BUF_RAM, raw, len);
    for (i = SKIP; i < FRAMES; i++) {
        for (ch = 0; ch < channels; ch++) {
            int16_t v = lduw_be_p(raw + 2 * (i * channels + ch));

            silent += v == 0;
            if (v && (channels == 2 || c->aux1 < 0x80 || c->loopback)) {
                /* mono without the mixer: whatever QEMU makes of the two */
                g_assert_cmpint(abs(v - (ch ? RIGHT : LEFT)), <=, 2);
            }
        }
    }
    g_test_message("%d of %d samples silent, %d ms", silent,
                   (FRAMES - SKIP) * channels, ms);
    g_assert_cmpint(silent, ==, 0);
    input_stop(&in);
}

int main(int argc, char **argv)
{
    static const Case cases[] = {
        { "plain", 0x88, 0, 0, 2 },
        { "plain-late", 0x88, 0, 0, 2, .late = true },
        { "plain-late-mono", 0x88, 0, 0, 1, .late = true },
        { "aux1", 0x08, 0, 0, 2 },
        { "aux1-late", 0x08, 0, 0, 2, .late = true },
        { "aux1-late-mono", 0x08, 0, 0, 1, .late = true },
        { "aux1-behind", 0x08, 0, 0, 2, .late = true, .behind = true },
        { "loopback", 0x88, 13 << 2 | CS_LBE, 0, 2 },
        { "loopback-late", 0x88, 13 << 2 | CS_LBE, 0, 2, .late = true },
        { "mixed", 0x08, 0, CS_ADC_MIXED, 2 },
        { "mixed-behind", 0x08, 0, CS_ADC_MIXED, 2, .late = true,
          .behind = true },
    };
    int i;

    g_test_init(&argc, &argv, NULL);
    for (i = 0; i < ARRAY_SIZE(cases); i++) {
        g_autofree char *path = g_strdup_printf("sun4m-cs4231-record/%s",
                                                cases[i].name);

        qtest_add_data_func(path, &cases[i], test_case);
    }
    return g_test_run();
}
