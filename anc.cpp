#define _CRT_SECURE_NO_WARNINGS
#define _USE_MATH_DEFINES
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <stdint.h>
#include <string.h>

#include <sys/types.h>
#include <sys/stat.h>
#include <fcntl.h>
#include "echo.h"
#include "preprocess.h"


#define mdf_blocknum		8

// wav header ����ü
// NOTE: The original code used Windows `long` (4 bytes). On Linux, `long` is 8 bytes,
// which corrupts WAV header parsing and can make `iter` huge (very slow/never finishing).
#pragma pack(push, 1)
typedef struct
{
	char	riff_id[4];
	uint32_t riff_size;
	char	wave_id[4];
	char	format_id[4];
	uint32_t format_size;
	uint16_t format_type;
	uint16_t ChannelNo;
	uint32_t SamplePerSec;
	uint32_t AvgBytesPerSec;
	uint16_t BytesPerSample;
	uint16_t BitsPerSample;
	char	data_id[4];
	uint32_t data_size;
}  WAVEHEADER;
#pragma pack(pop)

static const char *basename_no_ext(const char *path)
{
	const char *base = path;
	const char *s1 = strrchr(path, '/');
	const char *s2 = strrchr(path, '\\');
	if (s1 && s1 + 1 > base) base = s1 + 1;
	if (s2 && s2 + 1 > base) base = s2 + 1;

	// Strip ".wav" (case-insensitive) for nicer default output names.
	{
		size_t n = strlen(base);
		if (n >= 4) {
			const char *ext = base + (n - 4);
			if ((ext[0] == '.' ) &&
				(ext[1] == 'w' || ext[1] == 'W') &&
				(ext[2] == 'a' || ext[2] == 'A') &&
				(ext[3] == 'v' || ext[3] == 'V')) {
				return base; // caller can handle stripping by length if needed
			}
		}
	}
	return base;
}

static int parse_int_env(const char *name, int *out_value)
{
	const char *v = getenv(name);
	if (!v || !*v) return 0;
	*out_value = atoi(v);
	return 1;
}

static int choose_channel(int channels, const char *env_name, int default_value)
{
	int v;
	if (parse_int_env(env_name, &v)) return v;
	return default_value;
}

static int wav_is_supported(const WAVEHEADER *hdr)
{
	return memcmp(hdr->riff_id, "RIFF", 4) == 0 &&
		   memcmp(hdr->wave_id, "WAVE", 4) == 0 &&
		   memcmp(hdr->format_id, "fmt ", 4) == 0 &&
		   memcmp(hdr->data_id, "data", 4) == 0 &&
		   hdr->format_type == 1 &&
		   hdr->BitsPerSample == 16 &&
		   hdr->ChannelNo >= 2 &&
		   hdr->SamplePerSec != 0;
}

static int load_filter_state(SpeexEchoState *st, const char *path)
{
	FILE *fp = fopen(path, "rb");
	if (!fp) return -1;
	fseek(fp, 0, SEEK_END);
	long sz = ftell(fp);
	fseek(fp, 0, SEEK_SET);
	if (sz <= 0 || sz > 128 * 1024 * 1024) {
		fclose(fp);
		return -1;
	}
	void *buf = malloc((size_t)sz);
	if (!buf) {
		fclose(fp);
		return -1;
	}
	if (fread(buf, 1, (size_t)sz, fp) != (size_t)sz) {
		free(buf);
		fclose(fp);
		return -1;
	}
	fclose(fp);

	int rc = speex_echo_import_filter_state(st, buf, (int)sz);
	free(buf);
	return rc;
}

static int save_filter_state(const SpeexEchoState *st, const char *path)
{
	int sz = speex_echo_get_filter_state_size(st);
	if (sz <= 0) return -1;
	void *buf = malloc((size_t)sz);
	if (!buf) return -1;
	int written = speex_echo_export_filter_state(st, buf, sz);
	if (written <= 0) {
		free(buf);
		return -1;
	}

	FILE *fp = fopen(path, "wb");
	if (!fp) {
		free(buf);
		return -1;
	}
	if (fwrite(buf, 1, (size_t)written, fp) != (size_t)written) {
		free(buf);
		fclose(fp);
		return -1;
	}
	free(buf);
	fclose(fp);
	return 0;
}

static int run_aec_on_wav(
	SpeexEchoState *st,
	SpeexPreprocessState *den,
	const char *wav_path,
	int sampleRate,
	int Nshift,
	int use_preprocess,
	int mic_ch_override,
	int ref_ch_override,
	int ref_delay_samples,
	FILE *fp_out_or_null,
	uint32_t *out_processed_frames_or_null)
{
	WAVEHEADER hdr;
	FILE *fp_in = fopen(wav_path, "rb");
	if (!fp_in) {
		fprintf(stderr, "Failed to open input wav: %s\n", wav_path);
		return -1;
	}
	if (fread(&hdr, sizeof(WAVEHEADER), 1, fp_in) != 1) {
		fprintf(stderr, "Failed to read wav header: %s\n", wav_path);
		fclose(fp_in);
		return -1;
	}
	if (!wav_is_supported(&hdr)) {
		fprintf(stderr, "Unsupported wav (need PCM16, >=2ch, RIFF/WAVE): %s\n", wav_path);
		fclose(fp_in);
		return -1;
	}
	if ((int)hdr.SamplePerSec != sampleRate) {
		fprintf(stderr, "Sample rate mismatch: wav=%u, algo=%d (%s)\n", hdr.SamplePerSec, sampleRate, wav_path);
		fclose(fp_in);
		return -1;
	}

	const int channels = (int)hdr.ChannelNo;
	const int default_mic = 0;
	const int default_ref = (channels == 2) ? 1 : 2;
	const int mic_ch = (mic_ch_override >= 0) ? mic_ch_override : default_mic;
	const int ref_ch = (ref_ch_override >= 0) ? ref_ch_override : default_ref;
	if (mic_ch < 0 || mic_ch >= channels || ref_ch < 0 || ref_ch >= channels || mic_ch == ref_ch) {
		fprintf(stderr, "Invalid channel selection (mic=%d ref=%d) for %dch wav: %s\n",
			mic_ch, ref_ch, channels, wav_path);
		fclose(fp_in);
		return -1;
	}

	uint32_t input_frames = hdr.data_size / (uint32_t)(hdr.ChannelNo * sizeof(short));
	uint32_t output_frames = input_frames;
	int mic_lead_samples = 0;
	if (ref_delay_samples < 0) {
		mic_lead_samples = -ref_delay_samples;
		if (input_frames > (uint32_t)mic_lead_samples) output_frames = input_frames - (uint32_t)mic_lead_samples;
		else output_frames = 0;
	}
	output_frames = (output_frames / (uint32_t)Nshift) * (uint32_t)Nshift;
	const int iter = (int)(output_frames / (uint32_t)Nshift);

	if (output_frames == 0) {
		if (out_processed_frames_or_null) *out_processed_frames_or_null = 0;
		fclose(fp_in);
		return 0;
	}

	short *d_frame = (short *)calloc(Nshift, sizeof(short));
	short *x_frame = (short *)calloc(Nshift, sizeof(short));
	short *y_frame = (short *)calloc(Nshift, sizeof(short));
	short *x_frame_used = x_frame;
	short *ref_delay_buf = NULL;
	int ref_delay_pos = 0;
	short *mic_lead_buf = NULL;
	int mic_lead_pos = 0;
	short *frame_buf = (short *)calloc((size_t)channels, sizeof(short));
	if (!d_frame || !x_frame || !y_frame || !frame_buf) {
		fprintf(stderr, "Out of memory\n");
		fclose(fp_in);
		free(d_frame); free(x_frame); free(y_frame); free(frame_buf);
		return -1;
	}

	if (ref_delay_samples > 0) {
		ref_delay_buf = (short *)calloc(ref_delay_samples, sizeof(short));
		if (!ref_delay_buf) {
			fprintf(stderr, "Out of memory\n");
			fclose(fp_in);
			free(d_frame); free(x_frame); free(y_frame); free(frame_buf);
			return -1;
		}
		x_frame_used = (short *)calloc(Nshift, sizeof(short));
		if (!x_frame_used) {
			fprintf(stderr, "Out of memory\n");
			fclose(fp_in);
			free(ref_delay_buf);
			free(d_frame); free(x_frame); free(y_frame); free(frame_buf);
			return -1;
		}
	}

	if (mic_lead_samples > 0) {
		mic_lead_buf = (short *)calloc(mic_lead_samples, sizeof(short));
		if (!mic_lead_buf) {
			fprintf(stderr, "Out of memory\n");
			fclose(fp_in);
			free(ref_delay_buf);
			if (x_frame_used != x_frame) free(x_frame_used);
			free(d_frame); free(x_frame); free(y_frame); free(frame_buf);
			return -1;
		}
		for (int i = 0; i < mic_lead_samples; i++) {
			size_t got = fread(frame_buf, sizeof(short), (size_t)channels, fp_in);
			if (got != (size_t)channels) memset(frame_buf, 0, (size_t)channels * sizeof(short));
			mic_lead_buf[i] = frame_buf[mic_ch]; /* keep mic */
			/* drop ref by virtue of advancing the file pointer */
		}
		mic_lead_pos = 0;
	}

	for (int i = 0; i < iter; i++) {
		for (int j = 0; j < Nshift; j++) {
			size_t got = fread(frame_buf, sizeof(short), (size_t)channels, fp_in);
			if (got != (size_t)channels) memset(frame_buf, 0, (size_t)channels * sizeof(short));

			short mic_read = frame_buf[mic_ch];
			short ref_read = frame_buf[ref_ch];

			if (mic_lead_samples > 0) {
				short mic_used = mic_lead_buf[mic_lead_pos];
				mic_lead_buf[mic_lead_pos] = mic_read;
				mic_lead_pos++;
				if (mic_lead_pos >= mic_lead_samples) mic_lead_pos = 0;
				d_frame[j] = mic_used;
			} else {
				d_frame[j] = mic_read;
			}
			x_frame[j] = ref_read;
			y_frame[j] = 0;
		}

		if (ref_delay_samples > 0) {
			for (int j = 0; j < Nshift; j++) {
				short delayed = ref_delay_buf[ref_delay_pos];
				ref_delay_buf[ref_delay_pos] = x_frame[j];
				ref_delay_pos++;
				if (ref_delay_pos >= ref_delay_samples) ref_delay_pos = 0;
				x_frame_used[j] = delayed;
			}
		}

		speex_echo_cancellation(st, d_frame, x_frame_used, y_frame);
		if (use_preprocess && den) speex_preprocess_run(den, y_frame);

		if (fp_out_or_null) {
			fwrite(y_frame, sizeof(short), (size_t)Nshift, fp_out_or_null);
		}
	}

	if (out_processed_frames_or_null) *out_processed_frames_or_null = output_frames;

	fclose(fp_in);
	free(d_frame);
	free(x_frame);
	free(y_frame);
	free(frame_buf);
	if (ref_delay_buf) free(ref_delay_buf);
	if (x_frame_used != x_frame) free(x_frame_used);
	if (mic_lead_buf) free(mic_lead_buf);
	return 0;
}


//#####################
//# Signal Processing #
//#####################
void SignalProcessing(char *inFileName)
{
	SpeexEchoState *st;
	SpeexPreprocessState *den;
	int sampleRate = 8000;
	int use_preprocess = 1;

	WAVEHEADER hdr;
	FILE *fp_in, *fp_out;
	int Nshift = 128;
	int filter_len;
	uint32_t input_frames = 0;
	uint32_t output_frames = 0;
	int ref_delay_samples = 0;
	int mic_ch = -1;
	int ref_ch = -1;
	const char *out_wav_path = NULL;
	char out_wav_path_buf[1024];
	const char *filter_load_path = NULL;
	const char *filter_save_path = NULL;
	const char *pretrain_wav_path = NULL;
	int pretrain_only = 0;
	
	// input, output ���� ����
	fp_in = fopen(inFileName, "rb");
	if (!fp_in) {
		fprintf(stderr, "Failed to open input wav: %s\n", inFileName);
		return;
	}

	// input wav header �о output ����(mono)������ header ����
	if (fread(&hdr, sizeof(WAVEHEADER), 1, fp_in) != 1) {
		fclose(fp_in);
		return;
	}

	// Minimal format validation for this sample code (PCM16, >=2ch).
	if (!wav_is_supported(&hdr)) {
		fprintf(stderr, "Unsupported wav (need PCM16, >=2ch, RIFF/WAVE): %s\n", inFileName);
		fclose(fp_in);
		return;
	}

	// Algorithm configuration:
	// - Default to the input WAV sample rate, but allow overrides via env vars.
	//   AEC_ALGO_SR: algorithm sampling rate (e.g., 16000)
	//   AEC_NSHIFT:  frame size in samples (e.g., 256 at 16 kHz for ~16 ms)
	{
		const char *env_sr = getenv("AEC_ALGO_SR");
		if (env_sr && *env_sr) {
			int v = atoi(env_sr);
			if (v > 0) sampleRate = v;
		} else {
			sampleRate = (int)hdr.SamplePerSec;
		}
	}
	{
		const char *env_nshift = getenv("AEC_NSHIFT");
		if (env_nshift && *env_nshift) {
			int v = atoi(env_nshift);
			if (v > 0) Nshift = v;
		} else {
			Nshift = (sampleRate >= 16000) ? 256 : 128;
		}
	}
	// Filter length (in samples). Default matches the legacy code: Nshift * mdf_blocknum.
	// The notebook often uses filter_length=1024 with frame_size=128.
	filter_len = Nshift * mdf_blocknum;
	{
		const char *env_flen = getenv("AEC_FILTER_LENGTH");
		if (env_flen && *env_flen) {
			int v = atoi(env_flen);
			if (v > 0) filter_len = v;
		}
	}

	// Optional ref delay (in samples). Positive value delays the ref signal.
	// Useful when the echo observed in the mic is delayed relative to the playback ref.
	{
		const char *env_delay = getenv("AEC_REF_DELAY_SAMPLES");
		if (env_delay && *env_delay) {
			int v = atoi(env_delay);
			if (v != 0) ref_delay_samples = v;
		}
	}

	// Mic/ref channel selection (0-based).
	// Defaults: mic=0, ref=1 for 2ch; mic=0, ref=2 for >=3ch (matches the notebook convention).
	{
		const int channels = (int)hdr.ChannelNo;
		const int default_mic = 0;
		const int default_ref = (channels == 2) ? 1 : 2;
		mic_ch = choose_channel(channels, "AEC_MIC_CH", default_mic);
		ref_ch = choose_channel(channels, "AEC_REF_CH", default_ref);
		if (mic_ch < 0 || mic_ch >= channels || ref_ch < 0 || ref_ch >= channels || mic_ch == ref_ch) {
			fprintf(stderr, "Invalid channel selection (mic=%d ref=%d) for %dch wav: %s\n",
				mic_ch, ref_ch, channels, inFileName);
			fclose(fp_in);
			return;
		}
	}

	// Optional filter load/save + optional pretrain file.
	filter_load_path = getenv("AEC_FILTER_LOAD_PATH");
	filter_save_path = getenv("AEC_FILTER_SAVE_PATH");
	pretrain_wav_path = getenv("AEC_PRETRAIN_WAV");
	{
		const char *env_pretrain_only = getenv("AEC_PRETRAIN_ONLY");
		if (env_pretrain_only && *env_pretrain_only) pretrain_only = (atoi(env_pretrain_only) != 0);
	}

	// Output path:
	// - AEC_OUT_WAV: full output filepath
	// - AEC_OUT_DIR: directory; output becomes <dir>/<input_stem>_result.wav
	out_wav_path = getenv("AEC_OUT_WAV");
	if (!out_wav_path || !*out_wav_path) {
		const char *out_dir = getenv("AEC_OUT_DIR");
		if (out_dir && *out_dir) {
			const char *base = basename_no_ext(inFileName);
			size_t base_len = strlen(base);
			if (base_len >= 4) {
				const char *ext = base + (base_len - 4);
				if ((ext[0] == '.') &&
					(ext[1] == 'w' || ext[1] == 'W') &&
					(ext[2] == 'a' || ext[2] == 'A') &&
					(ext[3] == 'v' || ext[3] == 'V')) {
					base_len -= 4;
				}
			}
			snprintf(out_wav_path_buf, sizeof(out_wav_path_buf), "%s/%.*s_result.wav",
				out_dir, (int)base_len, base);
			out_wav_path = out_wav_path_buf;
		} else {
			out_wav_path = "result.wav";
		}
	}

	// Optional preprocess toggle (default: enabled).
	// Set AEC_USE_PREPROCESS=0 to match "AEC only" output (e.g., the notebook pipeline).
	{
		const char *env_pre = getenv("AEC_USE_PREPROCESS");
		if (env_pre && *env_pre) {
			int v = atoi(env_pre);
			use_preprocess = (v != 0);
		}
	}

	// Determine input/output length (in frames).
	// Frames = data_size / (channels * 2 bytes).
	input_frames = hdr.data_size / (uint32_t)(hdr.ChannelNo * sizeof(short));
	if (ref_delay_samples < 0) {
		int mic_lead_samples = -ref_delay_samples;
		if (input_frames > (uint32_t)mic_lead_samples) {
			output_frames = input_frames - (uint32_t)mic_lead_samples;
		} else {
			output_frames = 0;
		}
	} else {
		output_frames = input_frames;
	}

	// Only process full frames.
	output_frames = (output_frames / (uint32_t)Nshift) * (uint32_t)Nshift;

	// Write mono output header (safer than halving fields).
	if (output_frames == 0) {
		fclose(fp_in);
		return;
	}

	fclose(fp_in); /* will re-open via run_aec_on_wav */

	fprintf(stderr,
		"[AEC] in=%s out=%s sr=%d frame=%d flen=%d mic_ch=%d ref_ch=%d delay=%d preprocess=%d\n",
		inFileName, out_wav_path, sampleRate, Nshift, filter_len, mic_ch, ref_ch, ref_delay_samples, use_preprocess);

	st = speex_echo_state_init(Nshift, filter_len, sampleRate);
	den = NULL;

	// 1) Optionally load a pre-converged filter state.
	int have_filter = 0;
	if (filter_load_path && *filter_load_path) {
		if (load_filter_state(st, filter_load_path) == 0) {
			have_filter = 1;
			fprintf(stderr, "[AEC] loaded filter: %s\n", filter_load_path);
		} else {
			fprintf(stderr, "[AEC] failed to load filter: %s\n", filter_load_path);
		}
	}

	// 2) If no filter loaded, optionally pretrain on a separate wav (e.g., Echoonly_60dB.wav).
	if (!have_filter && pretrain_wav_path && *pretrain_wav_path) {
		int pretrain_delay = ref_delay_samples;
		int pretrain_mic_ch = -1;
		int pretrain_ref_ch = -1;
		parse_int_env("AEC_PRETRAIN_REF_DELAY_SAMPLES", &pretrain_delay);
		parse_int_env("AEC_PRETRAIN_MIC_CH", &pretrain_mic_ch);
		parse_int_env("AEC_PRETRAIN_REF_CH", &pretrain_ref_ch);

		fprintf(stderr, "[AEC] pretrain wav=%s (mic_ch=%d ref_ch=%d delay=%d)\n",
			pretrain_wav_path, pretrain_mic_ch, pretrain_ref_ch, pretrain_delay);

		if (run_aec_on_wav(st, NULL, pretrain_wav_path, sampleRate, Nshift, 0,
			pretrain_mic_ch, pretrain_ref_ch, pretrain_delay, NULL, NULL) == 0) {
			have_filter = 1;

			// Save the converged filter if requested.
			if (filter_save_path && *filter_save_path) {
				if (save_filter_state(st, filter_save_path) == 0)
					fprintf(stderr, "[AEC] saved filter: %s\n", filter_save_path);
				else
					fprintf(stderr, "[AEC] failed to save filter: %s\n", filter_save_path);
			}

			// Reset buffers for the next file while keeping the trained weights.
			int sz = speex_echo_get_filter_state_size(st);
			if (sz > 0) {
				void *buf = malloc((size_t)sz);
				if (buf && speex_echo_export_filter_state(st, buf, sz) > 0) {
					speex_echo_state_reset(st);
					if (speex_echo_import_filter_state(st, buf, sz) != 0) {
						fprintf(stderr, "[AEC] warning: failed to re-import filter after reset\n");
					}
				}
				if (buf) free(buf);
			}
		} else {
			fprintf(stderr, "[AEC] pretrain failed\n");
		}
	}

	// If filter was loaded and the user also asked to save, allow exporting it.
	if (have_filter && filter_save_path && *filter_save_path && !(pretrain_wav_path && *pretrain_wav_path)) {
		if (save_filter_state(st, filter_save_path) == 0)
			fprintf(stderr, "[AEC] saved filter: %s\n", filter_save_path);
		else
			fprintf(stderr, "[AEC] failed to save filter: %s\n", filter_save_path);
	}

	if (pretrain_only) {
		speex_echo_state_destroy(st);
		return;
	}

	// Preprocess state is only needed for the main run (doesn't affect filter adaptation).
	if (use_preprocess) {
		den = speex_preprocess_state_init(Nshift, sampleRate, st);
	}

	fp_out = fopen(out_wav_path, "wb");
	if (!fp_out) {
		fprintf(stderr, "Failed to open output wav: %s\n", out_wav_path);
		speex_echo_state_destroy(st);
		if (use_preprocess) speex_preprocess_state_destroy(den);
		return;
	}

	// Write mono output header (safer than halving fields).
	{
		WAVEHEADER out_hdr = hdr;
		out_hdr.ChannelNo = 1;
		out_hdr.BytesPerSample = (uint16_t)(out_hdr.ChannelNo * (out_hdr.BitsPerSample / 8)); // block align
		out_hdr.AvgBytesPerSec = out_hdr.SamplePerSec * out_hdr.BytesPerSample;
		out_hdr.data_size = output_frames * out_hdr.BytesPerSample;
		out_hdr.riff_size = 36 + out_hdr.data_size;
		fwrite(&out_hdr, sizeof(WAVEHEADER), 1, fp_out);
	}

	uint32_t processed = 0;
	if (run_aec_on_wav(st, den, inFileName, sampleRate, Nshift, use_preprocess,
		mic_ch, ref_ch, ref_delay_samples, fp_out, &processed) != 0) {
		fprintf(stderr, "[AEC] main processing failed\n");
	}
	fclose(fp_out);

	speex_echo_state_destroy(st);
	if (use_preprocess) speex_preprocess_state_destroy(den);
}
