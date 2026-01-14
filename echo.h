

#ifndef _WIN32
#include <stdint.h>
#ifndef __int16
#define __int16 int16_t
#endif
#ifndef __int32
#define __int32 int32_t
#endif
#endif

#ifdef __cplusplus
extern "C" {
#endif


struct SpeexEchoState_;

typedef struct SpeexEchoState_ SpeexEchoState;

SpeexEchoState *speex_echo_state_init(int frame_size, int filter_length, int sampleRate);

void speex_echo_state_destroy(SpeexEchoState *st);

void speex_echo_cancellation(SpeexEchoState *st, const __int16 *rec, const __int16 *play, __int16 *out);

void speex_echo_state_reset(SpeexEchoState *st);

int speex_echo_ctl(SpeexEchoState *st, int request, void *ptr);

/* Export/import a converged filter state (weights + key adaptation params).
   The format is a small binary blob meant for reuse on the same architecture. */
int speex_echo_get_filter_state_size(const SpeexEchoState *st);
int speex_echo_export_filter_state(const SpeexEchoState *st, void *out, int out_bytes);
int speex_echo_import_filter_state(SpeexEchoState *st, const void *in, int in_bytes);


#ifdef __cplusplus
}
#endif
