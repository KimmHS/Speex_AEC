
#ifndef _WIN32
#include <stdint.h>
#ifndef __int16
#define __int16 int16_t
#endif
#endif

#ifdef __cplusplus
extern "C" {
#endif
   
	struct SpeexPreprocessState_;

	typedef struct SpeexPreprocessState_ SpeexPreprocessState;

	SpeexPreprocessState *speex_preprocess_state_init(int frame_size, int sampling_rate, void *ptr);

	void speex_preprocess_state_destroy(SpeexPreprocessState *st);

	int speex_preprocess_run(SpeexPreprocessState *st, __int16 *x);

#ifdef __cplusplus
}
#endif
