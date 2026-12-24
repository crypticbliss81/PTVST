/* asio_host.c - ASIO host (see asio_host.h), copied from BlissDaw src/asio.c on 2026-12-22 */
#include "asio_host.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static iasio *D;
static asio_info I;
static asio_buffer_info bi[2 + ASIO_MAX_IN];
static int nbuf;                     /* 2 = Stereopaar, 1 = Geraet mit nur einem Ausgang */
static int nin_buf;                  /* benutzte Eingaenge (hinter den Ausgaengen in bi) */
static float inbuf[ASIO_MAX_IN * ASIO_MAX_FRAMES];
static int post_output;              /* Treiber kennt outputReady */
static int running;
static asio_render_fn render_fn;
static void *render_user;
static asio_notify_fn notify_fn;
static float fbuf[2 * ASIO_MAX_FRAMES];
static float mono[ASIO_MAX_FRAMES];
static asio_callbacks cbs;

/* ---------------- Sampleformate ---------------- */
int asio_sample_bytes(int type)
{
    switch (type) {
    case ASIOST_Int16MSB: case ASIOST_Int16LSB: return 2;
    case ASIOST_Int24MSB: case ASIOST_Int24LSB: return 3;
    case ASIOST_Int32MSB: case ASIOST_Int32LSB: case ASIOST_Float32MSB: case ASIOST_Float32LSB:
    case ASIOST_Int32MSB16: case ASIOST_Int32MSB18: case ASIOST_Int32MSB20: case ASIOST_Int32MSB24:
    case ASIOST_Int32LSB16: case ASIOST_Int32LSB18: case ASIOST_Int32LSB20: case ASIOST_Int32LSB24: return 4;
    case ASIOST_Float64MSB: case ASIOST_Float64LSB: return 8;
    }
    return 0;
}

static void put_bytes(uint8_t *d, uint64_t v, int nbytes, int msb)
{
    for (int i = 0; i < nbytes; i++) {
        uint8_t b = (uint8_t)(v >> (8 * i));
        if (msb) d[nbytes - 1 - i] = b;
        else d[i] = b;
    }
}

void asio_write_samples(int type, void *dst, const float *src, int stride, int frames)
{
    uint8_t *d = (uint8_t *)dst;
    int nb = asio_sample_bytes(type);
    if (!nb) return;
    int msb = type < 16;
    int base = type % 16;            /* LSB-Typen = MSB-Typ + 16 */
    for (int i = 0; i < frames; i++, d += nb) {
        double x = src[(long)i * stride];
        if (x > 1.0) x = 1.0;
        if (x < -1.0) x = -1.0;
        uint64_t v;
        switch (base) {
        case ASIOST_Int16MSB: v = (uint64_t)(int64_t)floor(x * 32767.0 + 0.5); break;
        case ASIOST_Int24MSB: v = (uint64_t)(int64_t)floor(x * 8388607.0 + 0.5); break;
        case ASIOST_Int32MSB: v = (uint64_t)(int64_t)floor(x * 2147483647.0 + 0.5); break;
        case ASIOST_Float32MSB: { float f = (float)x; uint32_t u; memcpy(&u, &f, 4); v = u; break; }
        case ASIOST_Float64MSB: memcpy(&v, &x, 8); break;
        case ASIOST_Int32MSB16: v = (uint64_t)(int64_t)floor(x * 32767.0 + 0.5); break;
        case ASIOST_Int32MSB18: v = (uint64_t)(int64_t)floor(x * 131071.0 + 0.5); break;
        case ASIOST_Int32MSB20: v = (uint64_t)(int64_t)floor(x * 524287.0 + 0.5); break;
        case ASIOST_Int32MSB24: v = (uint64_t)(int64_t)floor(x * 8388607.0 + 0.5); break;
        default: v = 0;
        }
        put_bytes(d, v, nb, msb);
    }
}

/* frames Werte im Format type aus src lesen, als Float nach dst (Abstand stride) */
static uint64_t get_bytes(const uint8_t *d, int nbytes, int msb)
{
    uint64_t v = 0;
    for (int i = 0; i < nbytes; i++) v |= (uint64_t)(msb ? d[nbytes - 1 - i] : d[i]) << (8 * i);
    return v;
}
void asio_read_samples(int type, const void *src, float *dst, int stride, int frames)
{
    const uint8_t *d = (const uint8_t *)src;
    int nb = asio_sample_bytes(type);
    if (!nb) { for (int i = 0; i < frames; i++) dst[(long)i * stride] = 0; return; }
    int msb = type < 16, base = type % 16;
    for (int i = 0; i < frames; i++, d += nb) {
        uint64_t v = get_bytes(d, nb, msb);
        double x;
        switch (base) {
        case ASIOST_Int16MSB: x = (int16_t)v / 32768.0; break;
        case ASIOST_Int24MSB: x = (double)((int32_t)((uint32_t)v << 8) >> 8) / 8388608.0; break;
        case ASIOST_Int32MSB: x = (int32_t)v / 2147483648.0; break;
        case ASIOST_Float32MSB: { uint32_t u = (uint32_t)v; float f; memcpy(&f, &u, 4); x = f; break; }
        case ASIOST_Float64MSB: memcpy(&x, &v, 8); break;
        case ASIOST_Int32MSB16: x = (int32_t)v / 32768.0; break;
        case ASIOST_Int32MSB18: x = (int32_t)v / 131072.0; break;
        case ASIOST_Int32MSB20: x = (int32_t)v / 524288.0; break;
        case ASIOST_Int32MSB24: x = (int32_t)v / 8388608.0; break;
        default: x = 0;
        }
        dst[(long)i * stride] = (float)x;
    }
}

/* Puffergroesse: klein = halbe bevorzugte, normal = bevorzugte, gross = doppelte,
   passend zu Minimum, Maximum und Schrittweite des Treibers */
int asio_buf_sizes(int32_t mn, int32_t mx, int32_t pref, int32_t gran, int *out, int max)
{
    if (mn <= 0) mn = pref > 0 ? pref : 512;
    if (mx < mn) mx = mn;
    if (mx > ASIO_MAX_FRAMES) mx = ASIO_MAX_FRAMES;
    int n = 0;
    if (gran == -1) { for (long b = 1; b <= mx && n < max; b *= 2) if (b >= mn) out[n++] = (int)b; }
    else if (gran > 0) {
        long cnt = (mx - mn) / gran + 1, step = 1;
        while (cnt / step > max) step *= 2;                   /* sehr feine Schritte: ausduennen */
        for (long b = mn; b <= mx && n < max; b += (long)gran * step) out[n++] = (int)b;
        if (n && n < max && out[n - 1] != mx && (mx - mn) % gran == 0) out[n++] = (int)mx;
    } else out[n++] = (int)(pref >= mn && pref <= mx ? pref : mn);
    return n;
}
int asio_choose_bufsize(int32_t mn, int32_t mx, int32_t pref, int32_t gran, int latency)
{
    if (mn <= 0) mn = pref > 0 ? pref : 512;
    if (mx < mn) mx = mn;
    if (pref < mn || pref > mx) pref = mn;
    if (latency >= 16) {                                      /* feste Wahl: die naechste erlaubte Groesse */
        int sz[64], n = asio_buf_sizes(mn, mx, pref, gran, sz, 64), best = n ? sz[0] : pref;
        for (int i = 0; i < n; i++) { long d1 = (long)sz[i] - latency, d0 = (long)best - latency; if ((d1 < 0 ? -d1 : d1) < (d0 < 0 ? -d0 : d0)) best = sz[i]; }
        return best;
    }
    long target = latency == 0 ? pref / 2 : latency == 2 ? (long)pref * 2 : pref;
    long b;
    if (gran == -1) {                /* nur Zweierpotenzen */
        b = 1;
        while (b * 2 <= target) b *= 2;
        if (target - b > b * 2 - target) b *= 2;
    } else if (gran > 0) {
        b = mn + (target - mn + gran / 2) / gran * gran;
    } else b = pref;                 /* feste Groesse */
    if (b < mn) b = mn;
    if (b > mx) b = mx;
    if (b > ASIO_MAX_FRAMES) {
        b = ASIO_MAX_FRAMES;
        if (gran > 0) b = mn + (b - mn) / gran * gran;
    }
    return (int)b;
}

/* ---------------- Rueckrufe des Treibers ---------------- */
static void buffer_switch(int32_t index, asio_bool direct)
{
    (void)direct;
    if (!running || index < 0 || index > 1) return;
    int n = I.bufsize;
    for (int c = 0; c < nin_buf; c++) asio_read_samples(I.in_type, bi[nbuf + c].buffers[index], inbuf + c, nin_buf, n);
    render_fn(nin_buf ? inbuf : NULL, nin_buf, fbuf, n, render_user);
    if (nbuf == 2) {
        asio_write_samples(I.type, bi[0].buffers[index], fbuf, 2, n);
        asio_write_samples(I.type, bi[1].buffers[index], fbuf + 1, 2, n);
    } else {
        for (int i = 0; i < n; i++) mono[i] = 0.5f * (fbuf[2 * i] + fbuf[2 * i + 1]);
        asio_write_samples(I.type, bi[0].buffers[index], mono, 1, n);
    }
    if (post_output) D->v->outputReady(D);
}

static void *buffer_switch_time_info(void *params, int32_t index, asio_bool direct)
{
    buffer_switch(index, direct);
    return params;
}

static void rate_changed(double rate)
{
    (void)rate;
    if (notify_fn) notify_fn(1);     /* neu oeffnen, damit die Engine die neue Rate bekommt */
}

static int32_t asio_message(int32_t sel, int32_t value, void *msg, double *opt)
{
    (void)msg; (void)opt;
    switch (sel) {
    case kAsioSelectorSupported:
        return value == kAsioEngineVersion || value == kAsioResetRequest || value == kAsioBufferSizeChange ||
               value == kAsioResyncRequest || value == kAsioLatenciesChanged;
    case kAsioEngineVersion: return 2;
    case kAsioResetRequest:
    case kAsioBufferSizeChange:
        if (notify_fn) notify_fn(1);
        return 1;
    case kAsioResyncRequest: return 1;   /* bleibt der Treiber danach stehen, oeffnet der Waechter in win32_main.c neu */
    case kAsioLatenciesChanged:
        if (notify_fn) notify_fn(2);
        return 1;
    }
    return 0;                        /* auch kAsioSupportsTimeInfo: wir nutzen bufferSwitch */
}

/* ---------------- Oeffnen / Schliessen ---------------- */
static int fail(const char *msg)
{
    snprintf(I.err, sizeof I.err, "%s", msg);
    return 0;
}

int asio_host_open(iasio *drv, void *syshandle, int latency, int out_pair, asio_prepare_fn prepare, asio_render_fn render, void *user,
                   asio_notify_fn notify, asio_info *info)
{
    asio_host_close();
    memset(&I, 0, sizeof I);
    int ok = 0, buffers = 0;
    D = drv;
    render_fn = render;
    render_user = user;
    notify_fn = notify;
    if (!D) { fail("No driver"); goto out; }
    if (!D->v->init(D, syshandle)) {
        char m[124] = "";
        D->v->getErrorMessage(D, m);
        m[sizeof m - 1] = 0;
        snprintf(I.err, sizeof I.err, "Driver does not start%s%s", m[0] ? ": " : "", m);
        goto out;
    }
    {
        char nm[64] = "";
        D->v->getDriverName(D, nm);
        nm[sizeof nm - 1] = 0;
        snprintf(I.name, sizeof I.name, "%s", nm);
    }
    if (D->v->getChannels(D, &I.nin, &I.nout) != ASE_OK || I.nout < 1) { fail("Driver reports no outputs"); goto out; }
    /* Abtastrate: die aktuelle des Treibers behalten, die Engine passt sich an */
    double r = 0;
    if (D->v->getSampleRate(D, &r) != ASE_OK || r < 8000 || r > 384000) {
        static const double want[] = {48000, 44100, 96000};
        r = 0;
        for (int i = 0; i < 3 && !r; i++)
            if (D->v->canSampleRate(D, want[i]) == ASE_OK && D->v->setSampleRate(D, want[i]) == ASE_OK) r = want[i];
        if (!r) { fail("No usable sample rate"); goto out; }
    }
    I.rate = r;
    int32_t mn = 0, mx = 0, pref = 0, gran = 0;
    if (D->v->getBufferSize(D, &mn, &mx, &pref, &gran) != ASE_OK) { fail("Buffer size unknown"); goto out; }
    I.bufsize = asio_choose_bufsize(mn, mx, pref, gran, latency);
    I.bmin = mn; I.bmax = mx; I.bpref = pref; I.bgran = gran;
    /* Ausgangspaar */
    nbuf = I.nout >= 2 ? 2 : 1;
    if (out_pair < 0 || out_pair * 2 + nbuf > I.nout) out_pair = 0;
    I.pair = out_pair;
    asio_channel_info ci;
    memset(&ci, 0, sizeof ci);
    ci.channel = out_pair * 2;
    ci.isInput = 0;
    if (D->v->getChannelInfo(D, &ci) != ASE_OK) { fail("No channel info"); goto out; }
    I.type = ci.type;
    if (!asio_sample_bytes(I.type)) { snprintf(I.err, sizeof I.err, "Sample format %d is not supported", I.type); goto out; }
    /* Eingaenge (fuer die Aufnahme): die ersten ASIO_MAX_IN, Format vom ersten */
    nin_buf = I.nin > ASIO_MAX_IN ? ASIO_MAX_IN : I.nin > 0 ? I.nin : 0;
    if (nin_buf) {
        memset(&ci, 0, sizeof ci);
        ci.channel = 0;
        ci.isInput = 1;
        if (D->v->getChannelInfo(D, &ci) != ASE_OK || !asio_sample_bytes(ci.type)) nin_buf = 0;
        else I.in_type = ci.type;
    }
    cbs.bufferSwitch = buffer_switch;
    cbs.sampleRateDidChange = rate_changed;
    cbs.asioMessage = asio_message;
    cbs.bufferSwitchTimeInfo = buffer_switch_time_info;
    for (int attempt = 0; attempt < 2 && !buffers; attempt++) {
        memset(bi, 0, sizeof bi);
        for (int k = 0; k < nbuf; k++) { bi[k].isInput = 0; bi[k].channelNum = out_pair * 2 + k; }
        for (int c = 0; c < nin_buf; c++) { bi[nbuf + c].isInput = 1; bi[nbuf + c].channelNum = c; }
        if (D->v->createBuffers(D, bi, nbuf + nin_buf, I.bufsize, &cbs) == ASE_OK) buffers = 1;
        else nin_buf = 0;                                  /* ohne Eingaenge noch einmal versuchen */
    }
    if (!buffers) { fail("Cannot create buffers"); goto out; }
    I.nin_used = nin_buf;
    for (int k = 0; k < nbuf; k++)
        for (int h = 0; h < 2; h++)
            if (bi[k].buffers[h]) memset(bi[k].buffers[h], 0, (size_t)I.bufsize * (size_t)asio_sample_bytes(I.type));
    D->v->getLatencies(D, &I.in_lat, &I.out_lat);
    post_output = D->v->outputReady(D) == ASE_OK;
    if (prepare) prepare(I.rate, user);
    running = 1;
    if (D->v->start(D) != ASE_OK) { running = 0; fail("Driver refuses to start"); goto out; }
    ok = 1;
out:
    if (!ok) {
        if (D) {
            if (buffers) D->v->disposeBuffers(D);
            D->v->Release(D);
        }
        D = NULL;
        running = 0;
    }
    if (info) *info = I;
    return ok;
}

void asio_host_close(void)
{
    if (!D) return;
    if (running) D->v->stop(D);
    running = 0;
    D->v->disposeBuffers(D);
    D->v->Release(D);
    D = NULL;
}

int asio_host_running(void) { return D && running; }
const asio_info *asio_host_info(void) { return &I; }

int asio_host_channel_name(int out_ch, char *buf, int n) { return asio_host_channel_name2(out_ch, 0, buf, n); }
int asio_host_channel_name2(int ch, int input, char *buf, int n)
{
    if (!D || ch < 0 || ch >= (input ? I.nin : I.nout)) return 0;
    asio_channel_info ci;
    memset(&ci, 0, sizeof ci);
    ci.channel = ch;
    ci.isInput = input;
    if (D->v->getChannelInfo(D, &ci) != ASE_OK) return 0;
    ci.name[31] = 0;
    snprintf(buf, (size_t)n, "%s", ci.name);
    return 1;
}

void asio_host_control_panel(void) { if (D) D->v->controlPanel(D); }

void asio_host_refresh_latency(void) { if (D) D->v->getLatencies(D, &I.in_lat, &I.out_lat); }
