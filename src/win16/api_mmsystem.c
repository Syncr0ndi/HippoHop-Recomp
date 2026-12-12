/* MMSYSTEM: timers, wave output, MIDI output (native winmm), joystick, mmio file I/O, MCI.
 *
 * Wave output goes to an audio sink (set by the app; NULL = silent). Buffers complete at the
 * rate of their format, measured on the host clock, so the game's streaming behaves as on real
 * hardware even without sound. Timer and wave callbacks run at the CPU's sync points.
 */
#include "win16.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define C (a->c)

unsigned host_time_ms(void);
int host_midi_open(void);
void host_midi_short(unsigned msg);
void host_midi_reset(void);
void host_midi_close(void);
int dos_file_open(const char *path, int mode, int create);
void dos_file_close(int h);
FILE *dos_file(int h);

void (*mm_wave_sink)(const uint8_t *data, uint32_t bytes, int rate, int channels, int bits);
void (*mm_wave_flush)(void);     /* waveOutReset: drop queued host audio */

/* ---------------------------------------------------------------- timers */
typedef struct { int used; uint16_t id; uint32_t fn, user; uint32_t delay, next; int periodic; } MMTimer;
static MMTimer timers[16];
static uint16_t next_timer_id = 1;
static int in_callback;

static void TimeGetTime(ApiCall *a) { ret_l(a, host_time_ms()); }
static void TimeSetEvent(ApiCall *a) {
    uint16_t delay = arg_w(a); arg_w(a); uint32_t fn = arg_l(a), user = arg_l(a); uint16_t ev = arg_w(a);
    for (int i = 0; i < 16; i++) if (!timers[i].used) {
        MMTimer *t = &timers[i];
        t->used = 1; t->id = next_timer_id++; t->fn = fn; t->user = user;
        t->delay = delay ? delay : 1; t->next = host_time_ms() + t->delay; t->periodic = ev & 1;
        ret_w(a, t->id); return;
    }
    ret_w(a, 0);
}
static void TimeKillEvent(ApiCall *a) {
    uint16_t id = arg_w(a);
    for (int i = 0; i < 16; i++) if (timers[i].used && timers[i].id == id) { timers[i].used = 0; ret_w(a, 0); return; }
    ret_w(a, 97);   /* TIMERR_NOCANDO */
}

/* ---------------------------------------------------------------- wave out */
typedef struct {
    int open; uint32_t callback, inst, flags;
    int rate, channels, bits; uint32_t avg;
    uint32_t q[64]; int qn;           /* queued WAVEHDR far pointers */
    double play_end;                  /* host ms when the queued audio has finished */
    double head_end[64];
    int paused;
    uint16_t volume_l, volume_r;
} WaveDev;
static WaveDev wav;
#define WOM_OPEN 0x3BB
#define WOM_CLOSE 0x3BC
#define WOM_DONE 0x3BD

static void wave_notify(uint16_t msg, uint32_t p1) {
    uint32_t type = wav.flags & 0x70000;
    if (type == 0x30000 && wav.callback) {           /* CALLBACK_FUNCTION */
        uint16_t args[] = { 1, msg, (uint16_t)(wav.inst >> 16), (uint16_t)wav.inst,
                            (uint16_t)(p1 >> 16), (uint16_t)p1, 0, 0 };
        in_callback++;
        win16_callback(wav.callback, args, 8);
        in_callback--;
    } else if (type == 0x10000 && wav.callback) {    /* CALLBACK_WINDOW */
        win16_post_message((uint16_t)wav.callback, msg, 1, p1);
    }
}

static void WaveOutGetDevCaps(ApiCall *a) {
    uint16_t id = arg_w(a); uint8_t *p = arg_p(a); uint16_t sz = arg_w(a);
    (void)id;
    uint8_t caps[48] = { 0 };
    caps[0] = 1; caps[2] = 1; caps[4] = 0; caps[5] = 1;
    strcpy((char *)caps + 6, "HippoHop Wave Out");
    uint32_t formats = 0xFFF;  /* all 11/22/44 kHz mono/stereo 8/16-bit formats */
    memcpy(caps + 38, &formats, 4);
    caps[42] = 2;              /* channels */
    uint32_t support = 0x0C;   /* WAVECAPS_VOLUME | WAVECAPS_LRVOLUME */
    memcpy(caps + 44, &support, 4);
    if (p) memcpy(p, caps, sz < 48 ? sz : 48);
    ret_w(a, 0);
}
static void WaveOutOpen(ApiCall *a) {
    uint32_t ph = arg_l(a); uint16_t id = arg_w(a); uint8_t *fmt = arg_p(a);
    uint32_t cb = arg_l(a), inst = arg_l(a), flags = arg_l(a);
    (void)id;
    uint16_t tag = (uint16_t)(fmt[0] | (fmt[1] << 8));
    if (tag != 1) { ret_w(a, 32); return; }       /* WAVERR_BADFORMAT */
    if (flags & 1) { ret_w(a, 0); return; }       /* WAVE_FORMAT_QUERY */
    if (wav.open) { ret_w(a, 4); return; }        /* MMSYSERR_ALLOCATED */
    memset(&wav, 0, sizeof wav);
    wav.open = 1; wav.callback = cb; wav.inst = inst; wav.flags = flags;
    wav.channels = fmt[2] | (fmt[3] << 8);
    memcpy(&wav.rate, fmt + 4, 4); memcpy(&wav.avg, fmt + 8, 4);
    wav.bits = fmt[14] | (fmt[15] << 8);
    if (!wav.avg) wav.avg = (uint32_t)(wav.rate * wav.channels * (wav.bits / 8));
    wav.volume_l = wav.volume_r = 0xFFFF;
    if (ph) lwr16(C, x86_far(C, ph), 1);
    wave_notify(WOM_OPEN, 0);
    ret_w(a, 0);
}
static void WaveOutClose(ApiCall *a) {
    arg_w(a);
    if (wav.qn) { ret_w(a, 33); return; }          /* WAVERR_STILLPLAYING */
    wave_notify(WOM_CLOSE, 0);
    wav.open = 0;
    ret_w(a, 0);
}
static void WaveOutPrepareHeader(ApiCall *a) {
    arg_w(a); uint8_t *h = arg_p(a); arg_w(a);
    uint32_t f; memcpy(&f, h + 16, 4); f |= 2; memcpy(h + 16, &f, 4);
    ret_w(a, 0);
}
static void WaveOutUnprepareHeader(ApiCall *a) {
    arg_w(a); uint8_t *h = arg_p(a); arg_w(a);
    uint32_t f; memcpy(&f, h + 16, 4);
    if (f & 0x10) { ret_w(a, 33); return; }
    f &= ~2u; memcpy(h + 16, &f, 4);
    ret_w(a, 0);
}
static void WaveOutWrite(ApiCall *a) {
    arg_w(a); uint32_t hp = arg_l(a); arg_w(a);
    uint8_t *h = x86_farptr(C, hp);
    uint32_t data, len, f;
    memcpy(&data, h, 4); memcpy(&len, h + 4, 4); memcpy(&f, h + 16, 4);
    if (wav.qn == 64) { ret_w(a, 11); return; }
    f = (f & ~1u) | 0x10; memcpy(h + 16, &f, 4);
    double now = host_time_ms();
    if (wav.play_end < now) wav.play_end = now;
    wav.play_end += 1000.0 * len / (wav.avg ? wav.avg : 22050);
    wav.head_end[wav.qn] = wav.play_end;
    wav.q[wav.qn++] = hp;
    if (mm_wave_sink && data) mm_wave_sink(x86_farptr(C, data), len, wav.rate, wav.channels, wav.bits);
    ret_w(a, 0);
}
static void wave_complete(int n) {
    for (int i = 0; i < n; i++) {
        uint32_t hp = wav.q[0];
        memmove(wav.q, wav.q + 1, (size_t)(wav.qn - 1) * sizeof wav.q[0]);
        memmove(wav.head_end, wav.head_end + 1, (size_t)(wav.qn - 1) * sizeof wav.head_end[0]);
        wav.qn--;
        uint8_t *h = x86_farptr(W.c, hp);
        uint32_t f; memcpy(&f, h + 16, 4); f = (f & ~0x10u) | 1; memcpy(h + 16, &f, 4);
        wave_notify(WOM_DONE, hp);
    }
}
static void WaveOutReset(ApiCall *a) { arg_w(a); wav.play_end = 0; if (mm_wave_flush) mm_wave_flush(); wave_complete(wav.qn); ret_w(a, 0); }
static void WaveOutPause(ApiCall *a) { arg_w(a); wav.paused = 1; ret_w(a, 0); }
static void WaveOutRestart(ApiCall *a) { arg_w(a); wav.paused = 0; ret_w(a, 0); }
static void WaveOutGetVolume(ApiCall *a) {
    arg_w(a); uint32_t p = arg_l(a);
    if (p) lwr32(C, x86_far(C, p), ((uint32_t)wav.volume_r << 16) | wav.volume_l);
    ret_w(a, 0);
}
static void WaveOutSetVolume(ApiCall *a) { arg_w(a); uint32_t v = arg_l(a); wav.volume_l = (uint16_t)v; wav.volume_r = (uint16_t)(v >> 16); ret_w(a, 0); }
static void WaveOutGetID(ApiCall *a) { arg_w(a); uint32_t p = arg_l(a); if (p) lwr16(C, x86_far(C, p), 0); ret_w(a, 0); }

/* ---------------------------------------------------------------- MIDI out (host synthesizer) */
static int midi_open;
static uint32_t midi_volume = 0xFFFFFFFFu;
static void MidiOutGetDevCaps(ApiCall *a) {
    arg_w(a); uint8_t *p = arg_p(a); uint16_t sz = arg_w(a);
    uint8_t caps[52] = { 0 };
    caps[0] = 1; caps[2] = 1; caps[5] = 1;
    strcpy((char *)caps + 6, "MIDI Mapper");
    caps[38] = 5;              /* MOD_MAPPER... wTechnology: MOD_SYNTH 2? use MOD_MAPPER 5 */
    caps[40] = 32; caps[42] = 32;
    caps[44] = 0xFF; caps[45] = 0xFF;
    uint32_t support = 1;      /* MIDICAPS_VOLUME */
    memcpy(caps + 46, &support, 4);
    if (p) memcpy(p, caps, sz < 52 ? sz : 52);
    ret_w(a, 0);
}
static void MidiOutOpen(ApiCall *a) {
    uint32_t ph = arg_l(a); arg_w(a); arg_l(a); arg_l(a); arg_l(a);
    host_midi_open();
    midi_open = 1;
    if (ph) lwr16(C, x86_far(C, ph), 2);
    ret_w(a, 0);
}
static void MidiOutClose(ApiCall *a) { arg_w(a); midi_open = 0; host_midi_reset(); ret_w(a, 0); }
static void MidiOutShortMsg(ApiCall *a) { arg_w(a); uint32_t m = arg_l(a); host_midi_short(m); ret_w(a, 0); }
static void MidiOutReset(ApiCall *a) { arg_w(a); host_midi_reset(); ret_w(a, 0); }
static void MidiOutGetVolume(ApiCall *a) { arg_w(a); uint32_t p = arg_l(a); if (p) lwr32(C, x86_far(C, p), midi_volume); ret_w(a, 0); }
static void MidiOutSetVolume(ApiCall *a) { arg_w(a); midi_volume = arg_l(a); ret_w(a, 0); }
static void MidiOutGetID(ApiCall *a) { arg_w(a); uint32_t p = arg_l(a); if (p) lwr16(C, x86_far(C, p), 0xFFFF); ret_w(a, 0); }

/* ---------------------------------------------------------------- aux (CD audio volume): none */
static void AuxGetNumDevs(ApiCall *a) { ret_w(a, 0); }
static void AuxGetDevCaps(ApiCall *a) { arg_w(a); arg_l(a); arg_w(a); ret_w(a, 2); }   /* MMSYSERR_BADDEVICEID */
static void AuxGetVolume(ApiCall *a) { arg_w(a); arg_l(a); ret_w(a, 2); }
static void AuxSetVolume(ApiCall *a) { arg_w(a); arg_l(a); ret_w(a, 2); }

/* ---------------------------------------------------------------- joystick: none plugged in */
static void JoyGetPos(ApiCall *a) { arg_w(a); arg_l(a); ret_w(a, 167); }       /* JOYERR_UNPLUGGED */
static void JoySetCapture(ApiCall *a) { arg_w(a); arg_w(a); arg_w(a); arg_w(a); ret_w(a, 167); }
static void JoyReleaseCapture(ApiCall *a) { arg_w(a); ret_w(a, 0); }

/* ---------------------------------------------------------------- mmio (plain files) */
static void MmioOpen(ApiCall *a) {
    const char *name = arg_p(a); uint8_t *info = arg_p(a); uint32_t fl = arg_l(a);
    (void)info;
    if (!name) { ret_w(a, 0); return; }
    if (fl & 0x100) { ret_w(a, 1); return; }          /* MMIO_PARSE: the name is already a full path */
    if (fl & 0x4000) {                                 /* MMIO_EXIST */
        int h = dos_file_open(name, 0, 0);
        if (h >= 0) dos_file_close(h);
        ret_w(a, h >= 0); return;
    }
    int h = dos_file_open(name, (fl & 3) ? 2 : 0, (fl & 0x1000) != 0);
    ret_w(a, h < 0 ? 0 : (uint16_t)(h + 0x100));
}
static void MmioClose(ApiCall *a) { uint16_t h = arg_w(a); arg_w(a); dos_file_close(h - 0x100); ret_w(a, 0); }
static void MmioRead(ApiCall *a) {
    uint16_t h = arg_w(a); uint32_t buf = arg_l(a); int32_t n = (int32_t)arg_l(a);
    FILE *f = dos_file(h - 0x100);
    if (!f || n < 0) { ret_l(a, 0xFFFFFFFFu); return; }
    if (x86_watch_len) x86_watch_check(C, x86_far(C, buf), (uint32_t)n);
    if (W.trace_api || getenv("HIPPO_MEMCHECK")) {
        uint16_t sel = (uint16_t)(buf >> 16), h = global_handle(sel);
        uint32_t lin = x86_far(C, buf), base = h ? global_base(h) : 0, size = h ? global_size(h) : 0;
        if (!h || lin + (uint32_t)n > base + size)
            fprintf(stderr, "[memcheck] mmioRead %04X:%04X len %X overruns block %04X (base %X size %X, over by %X)\n",
                    sel, (uint16_t)buf, n, h, base, size, lin + (uint32_t)n - base - size);
    }
    ret_l(a, (uint32_t)fread(x86_farptr(C, buf), 1, (size_t)n, f));
}
static void MmioWrite(ApiCall *a) {
    uint16_t h = arg_w(a); uint32_t buf = arg_l(a); int32_t n = (int32_t)arg_l(a);
    FILE *f = dos_file(h - 0x100);
    if (!f || n < 0) { ret_l(a, 0xFFFFFFFFu); return; }
    ret_l(a, (uint32_t)fwrite(x86_farptr(C, buf), 1, (size_t)n, f));
}
static void MmioSeek(ApiCall *a) {
    uint16_t h = arg_w(a); int32_t off = (int32_t)arg_l(a); int org = arg_sw(a);
    FILE *f = dos_file(h - 0x100);
    if (!f || fseek(f, off, org == 0 ? SEEK_SET : org == 1 ? SEEK_CUR : SEEK_END)) { ret_l(a, 0xFFFFFFFFu); return; }
    ret_l(a, (uint32_t)ftell(f));
}

/* ---------------------------------------------------------------- MCI: no CD audio device */
static void MciSendCommand(ApiCall *a) { arg_w(a); arg_w(a); arg_l(a); arg_l(a); ret_l(a, 306); }  /* MCIERR_DEVICE_NOT_INSTALLED */

/* ---------------------------------------------------------------- sync point work */
void mm_poll(void) {
    if (in_callback) return;
    uint32_t now = host_time_ms();
    for (int i = 0; i < 16; i++) {
        MMTimer *t = &timers[i];
        if (!t->used || (int32_t)(now - t->next) < 0) continue;
        uint32_t fn = t->fn, user = t->user; uint16_t id = t->id;
        if (t->periodic) { t->next += t->delay; if ((int32_t)(now - t->next) > 200) t->next = now + t->delay; }
        else t->used = 0;
        uint16_t args[] = { id, 0, (uint16_t)(user >> 16), (uint16_t)user, 0, 0, 0, 0 };
        in_callback++;
        win16_callback(fn, args, 8);
        in_callback--;
    }
    if (wav.open && !wav.paused) {
        int n = 0;
        while (n < wav.qn && wav.head_end[n] <= now) n++;
        if (n) { in_callback++; in_callback--; wave_complete(n); }
    }
}

static const ApiReg mm_regs[] = {
    { "timeGetTime", TimeGetTime }, { "timeSetEvent", TimeSetEvent }, { "timeKillEvent", TimeKillEvent },
    { "waveOutGetDevCaps", WaveOutGetDevCaps }, { "waveOutOpen", WaveOutOpen }, { "waveOutClose", WaveOutClose },
    { "waveOutPrepareHeader", WaveOutPrepareHeader }, { "waveOutUnprepareHeader", WaveOutUnprepareHeader },
    { "waveOutWrite", WaveOutWrite }, { "waveOutReset", WaveOutReset }, { "waveOutPause", WaveOutPause },
    { "waveOutRestart", WaveOutRestart }, { "waveOutGetVolume", WaveOutGetVolume },
    { "waveOutSetVolume", WaveOutSetVolume }, { "waveOutGetID", WaveOutGetID },
    { "midiOutGetDevCaps", MidiOutGetDevCaps }, { "midiOutOpen", MidiOutOpen }, { "midiOutClose", MidiOutClose },
    { "midiOutShortMsg", MidiOutShortMsg }, { "midiOutReset", MidiOutReset },
    { "midiOutGetVolume", MidiOutGetVolume }, { "midiOutSetVolume", MidiOutSetVolume }, { "midiOutGetID", MidiOutGetID },
    { "auxGetNumDevs", AuxGetNumDevs }, { "auxGetDevCaps", AuxGetDevCaps }, { "auxGetVolume", AuxGetVolume },
    { "auxSetVolume", AuxSetVolume },
    { "joyGetPos", JoyGetPos }, { "joySetCapture", JoySetCapture }, { "joyReleaseCapture", JoyReleaseCapture },
    { "mmioOpen", MmioOpen }, { "mmioClose", MmioClose }, { "mmioRead", MmioRead }, { "mmioWrite", MmioWrite },
    { "mmioSeek", MmioSeek }, { "mciSendCommand", MciSendCommand },
    { 0, 0 }
};

void api_mmsystem_register(void) {
    win16_register_all("MMSYSTEM", mm_regs);
    (void)midi_open;
}
