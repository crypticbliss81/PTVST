/* asio_host.h - ASIO host, copied from BlissDaw src/asio.h on 2026-12-22 (own interface description, no SDK)
 *
 * ASIO-Host (Audio Stream Input/Output, Steinberg)
 *
 * Eigene, schlanke Beschreibung der ASIO-Treiberschnittstelle (IASIO) und ein
 * Host, der einen Treiber oeffnet, ein Ausgangspaar bedient und bei jedem
 * Pufferwechsel die Engine rendern laesst.
 *
 * Dieser Teil kennt kein Windows: Den Treiber (COM-Objekt aus der Registry)
 * erzeugt win32_main.c und reicht nur den Zeiger herein. So laesst sich der
 * komplette Ablauf auf Linux mit einem nachgebauten Treiber testen.
 *
 * Alle Ganzzahlen der Schnittstelle sind 32 Bit (unter Windows "long").
 * ASIO ist eine Marke der Steinberg Media Technologies GmbH.
 */
#ifndef PTVST_ASIO_HOST_H
#define PTVST_ASIO_HOST_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef int32_t asio_bool;
typedef int32_t asio_error;
enum { ASE_OK = 0, ASE_SUCCESS = 0x3f4847a0, ASE_NotPresent = -1000, ASE_HWMalfunction, ASE_InvalidParameter, ASE_InvalidMode,
       ASE_SPNotAdvancing, ASE_NoClock, ASE_NoMemory };

/* Sampleformate */
enum {
    ASIOST_Int16MSB = 0, ASIOST_Int24MSB = 1, ASIOST_Int32MSB = 2, ASIOST_Float32MSB = 3, ASIOST_Float64MSB = 4,
    ASIOST_Int32MSB16 = 8, ASIOST_Int32MSB18 = 9, ASIOST_Int32MSB20 = 10, ASIOST_Int32MSB24 = 11,
    ASIOST_Int16LSB = 16, ASIOST_Int24LSB = 17, ASIOST_Int32LSB = 18, ASIOST_Float32LSB = 19, ASIOST_Float64LSB = 20,
    ASIOST_Int32LSB16 = 24, ASIOST_Int32LSB18 = 25, ASIOST_Int32LSB20 = 26, ASIOST_Int32LSB24 = 27
};

/* Nachrichten des Treibers an den Host */
enum { kAsioSelectorSupported = 1, kAsioEngineVersion, kAsioResetRequest, kAsioBufferSizeChange, kAsioResyncRequest,
       kAsioLatenciesChanged, kAsioSupportsTimeInfo, kAsioSupportsTimeCode };

typedef struct {
    int32_t channel;
    asio_bool isInput;
    asio_bool isActive;
    int32_t channelGroup;
    int32_t type;
    char name[32];
} asio_channel_info;

typedef struct {
    asio_bool isInput;
    int32_t channelNum;
    void *buffers[2];
} asio_buffer_info;

typedef struct {
    void (*bufferSwitch)(int32_t index, asio_bool directProcess);
    void (*sampleRateDidChange)(double rate);
    int32_t (*asioMessage)(int32_t selector, int32_t value, void *message, double *opt);
    void *(*bufferSwitchTimeInfo)(void *params, int32_t index, asio_bool directProcess);
} asio_callbacks;

typedef struct iasio iasio;
typedef struct {
    int32_t (*QueryInterface)(iasio *self, const void *riid, void **ppv);
    uint32_t (*AddRef)(iasio *self);
    uint32_t (*Release)(iasio *self);
    asio_bool (*init)(iasio *self, void *sysHandle);
    void (*getDriverName)(iasio *self, char *name);
    int32_t (*getDriverVersion)(iasio *self);
    void (*getErrorMessage)(iasio *self, char *string);
    asio_error (*start)(iasio *self);
    asio_error (*stop)(iasio *self);
    asio_error (*getChannels)(iasio *self, int32_t *numIn, int32_t *numOut);
    asio_error (*getLatencies)(iasio *self, int32_t *inLat, int32_t *outLat);
    asio_error (*getBufferSize)(iasio *self, int32_t *minSize, int32_t *maxSize, int32_t *prefSize, int32_t *granularity);
    asio_error (*canSampleRate)(iasio *self, double rate);
    asio_error (*getSampleRate)(iasio *self, double *rate);
    asio_error (*setSampleRate)(iasio *self, double rate);
    asio_error (*getClockSources)(iasio *self, void *clocks, int32_t *num);
    asio_error (*setClockSource)(iasio *self, int32_t ref);
    asio_error (*getSamplePosition)(iasio *self, void *sPos, void *tStamp);
    asio_error (*getChannelInfo)(iasio *self, asio_channel_info *info);
    asio_error (*createBuffers)(iasio *self, asio_buffer_info *infos, int32_t num, int32_t bufferSize, asio_callbacks *cb);
    asio_error (*disposeBuffers)(iasio *self);
    asio_error (*controlPanel)(iasio *self);
    asio_error (*future)(iasio *self, int32_t selector, void *opt);
    asio_error (*outputReady)(iasio *self);
} iasio_vtbl;
struct iasio { const iasio_vtbl *v; };

/* ---------------- Host ---------------- */
#define ASIO_MAX_FRAMES 8192
#define ASIO_MAX_CH 64
#define ASIO_MAX_IN 8                /* so viele Eingaenge werden fuer die Aufnahme gelesen */

typedef struct {
    double rate;
    int32_t bufsize, in_lat, out_lat, nin, nout;
    int32_t bmin, bmax, bpref, bgran;  /* was der Treiber an Puffergroessen erlaubt (seit 0.99) */
    int pair;                        /* benutztes Ausgangspaar: 0 = Kanal 1/2 */
    int type;                        /* Sampleformat der Ausgaenge */
    int in_type, nin_used;           /* Format und Zahl der gelesenen Eingaenge */
    char name[64];                   /* Treibername */
    char err[160];                   /* Fehlertext, wenn das Oeffnen scheitert */
} asio_info;

/* render(in, nin, out, n, user): n Frames; in = nin Eingaenge verschachtelt (NULL wenn keine),
   out mit 2*n Werten (Stereo) fuellen */
typedef void (*asio_render_fn)(const float *in, int nin, float *out, int n, void *user);
/* notify(what): Treiber verlangt Neustart (1) oder Latenz hat sich geaendert (2).
   Wird aus dem Treiber-Thread gerufen: nur eine Nachricht ablegen. */
typedef void (*asio_notify_fn)(int what);
/* called once with the sample rate, before the driver starts (added for PTVST) */
typedef void (*asio_prepare_fn)(double rate, void *user);

/* Treiber oeffnen und starten. drv gehoert danach dem Host (Release beim Schliessen).
   latency: 0 klein, 1 normal, 2 gross, ab 16: genau diese Puffergroesse (seit 0.99). out_pair: 0 = 1/2, 1 = 3/4, ...
   1 = laeuft, 0 = Fehler (info->err), drv ist dann schon freigegeben. */
int asio_host_open(iasio *drv, void *syshandle, int latency, int out_pair, asio_prepare_fn prepare, asio_render_fn render, void *user,
                   asio_notify_fn notify, asio_info *info);
void asio_host_close(void);
int asio_host_running(void);
const asio_info *asio_host_info(void);
int asio_host_channel_name(int out_ch, char *buf, int n);   /* Ausgangskanal 0.. */
int asio_host_channel_name2(int ch, int input, char *buf, int n);
void asio_host_control_panel(void);
void asio_host_refresh_latency(void);

/* Hilfen (getestet) */
int asio_choose_bufsize(int32_t mn, int32_t mx, int32_t pref, int32_t gran, int latency);   /* latency >= 16: diese Groesse (die naechste erlaubte) */
int asio_buf_sizes(int32_t mn, int32_t mx, int32_t pref, int32_t gran, int *out, int max);   /* erlaubte Groessen fuer die Auswahl */
int asio_sample_bytes(int type);
/* frames Werte aus src (Abstand stride Floats) im Format type nach dst schreiben */
void asio_write_samples(int type, void *dst, const float *src, int stride, int frames);
/* und zurueck: frames Werte im Format type lesen, als Float nach dst (Abstand stride) */
void asio_read_samples(int type, const void *src, float *dst, int stride, int frames);

#ifdef __cplusplus
}
#endif
#endif
