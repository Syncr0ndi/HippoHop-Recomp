/* Host (Win32) helpers, kept apart so the API files can use the Win16 function names. */
#include <stdlib.h>
#include <stdio.h>
#include <windows.h>

void host_full_path(const char *in, char *out, size_t n) {
    if (!GetFullPathNameA(in, (DWORD)n, out, NULL)) snprintf(out, n, "%s", in);
}
unsigned host_ini_int(const char *app, const char *key, int def, const char *file) {
    return GetPrivateProfileIntA(app, key, def, file);
}
unsigned host_ini_str(const char *app, const char *key, const char *def, char *buf, unsigned n, const char *file) {
    return GetPrivateProfileStringA(app, key, def, buf, n, file);
}
int host_ini_write(const char *app, const char *key, const char *val, const char *file) {
    return WritePrivateProfileStringA(app, key, val, file);
}
unsigned host_ticks(void) { return GetTickCount(); }

/* ---------------------------------------------------------------- native MIDI (winmm) */
#include <mmsystem.h>
static HMIDIOUT host_midi;
int host_midi_open(void) {
    if (host_midi) return 0;
    if (getenv("HIPPO_NOMIDI")) return -1;
    return midiOutOpen(&host_midi, MIDI_MAPPER, 0, 0, CALLBACK_NULL) == MMSYSERR_NOERROR ? 0 : -1;
}
void host_midi_short(unsigned msg) { if (host_midi) midiOutShortMsg(host_midi, msg); }
void host_midi_reset(void) { if (host_midi) midiOutReset(host_midi); }
void host_midi_close(void) { if (host_midi) { midiOutReset(host_midi); midiOutClose(host_midi); host_midi = 0; } }
unsigned host_time_ms(void) { return timeGetTime(); }
