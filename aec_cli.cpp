#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "echo.h"
#include "preprocess.h"

namespace {

struct WavFormat {
  uint16_t audio_format = 0;   // 1 = PCM
  uint16_t num_channels = 0;
  uint32_t sample_rate = 0;
  uint32_t byte_rate = 0;
  uint16_t block_align = 0;
  uint16_t bits_per_sample = 0;
};

static bool ReadLE16(FILE* file, uint16_t& out) {
  uint8_t b[2];
  if (fread(b, 1, 2, file) != 2) return false;
  out = static_cast<uint16_t>(b[0] | (static_cast<uint16_t>(b[1]) << 8));
  return true;
}

static bool ReadLE32(FILE* file, uint32_t& out) {
  uint8_t b[4];
  if (fread(b, 1, 4, file) != 4) return false;
  out = static_cast<uint32_t>(b[0] | (static_cast<uint32_t>(b[1]) << 8) |
                              (static_cast<uint32_t>(b[2]) << 16) |
                              (static_cast<uint32_t>(b[3]) << 24));
  return true;
}

static bool WriteLE16(FILE* file, uint16_t value) {
  uint8_t b[2] = {static_cast<uint8_t>(value & 0xFF),
                  static_cast<uint8_t>((value >> 8) & 0xFF)};
  return fwrite(b, 1, 2, file) == 2;
}

static bool WriteLE32(FILE* file, uint32_t value) {
  uint8_t b[4] = {static_cast<uint8_t>(value & 0xFF),
                  static_cast<uint8_t>((value >> 8) & 0xFF),
                  static_cast<uint8_t>((value >> 16) & 0xFF),
                  static_cast<uint8_t>((value >> 24) & 0xFF)};
  return fwrite(b, 1, 4, file) == 4;
}

static bool ReadTag(FILE* file, char (&tag)[4]) {
  return fread(tag, 1, 4, file) == 4;
}

static bool TagEq(const char (&tag)[4], const char* lit4) {
  return std::memcmp(tag, lit4, 4) == 0;
}

static bool ParseWavHeader(FILE* file,
                           WavFormat& fmt,
                           long& data_offset,
                           uint32_t& data_size_bytes) {
  char riff[4];
  if (!ReadTag(file, riff) || !TagEq(riff, "RIFF")) return false;

  uint32_t riff_size = 0;
  if (!ReadLE32(file, riff_size)) return false;

  char wave[4];
  if (!ReadTag(file, wave) || !TagEq(wave, "WAVE")) return false;

  bool have_fmt = false;
  bool have_data = false;
  data_offset = 0;
  data_size_bytes = 0;

  while (!have_fmt || !have_data) {
    char chunk_id[4];
    if (!ReadTag(file, chunk_id)) break;

    uint32_t chunk_size = 0;
    if (!ReadLE32(file, chunk_size)) return false;

    if (TagEq(chunk_id, "fmt ")) {
      uint16_t audio_format = 0;
      uint16_t num_channels = 0;
      uint32_t sample_rate = 0;
      uint32_t byte_rate = 0;
      uint16_t block_align = 0;
      uint16_t bits_per_sample = 0;
      if (!ReadLE16(file, audio_format)) return false;
      if (!ReadLE16(file, num_channels)) return false;
      if (!ReadLE32(file, sample_rate)) return false;
      if (!ReadLE32(file, byte_rate)) return false;
      if (!ReadLE16(file, block_align)) return false;
      if (!ReadLE16(file, bits_per_sample)) return false;

      fmt.audio_format = audio_format;
      fmt.num_channels = num_channels;
      fmt.sample_rate = sample_rate;
      fmt.byte_rate = byte_rate;
      fmt.block_align = block_align;
      fmt.bits_per_sample = bits_per_sample;

      have_fmt = true;

      const uint32_t already_read = 16;
      if (chunk_size > already_read) {
        if (fseek(file, static_cast<long>(chunk_size - already_read), SEEK_CUR) !=
            0) {
          return false;
        }
      }
    } else if (TagEq(chunk_id, "data")) {
      data_offset = ftell(file);
      data_size_bytes = chunk_size;
      if (fseek(file, static_cast<long>(chunk_size), SEEK_CUR) != 0) return false;
      have_data = true;
    } else {
      if (fseek(file, static_cast<long>(chunk_size), SEEK_CUR) != 0) return false;
    }

    if (chunk_size & 1) {
      if (fseek(file, 1, SEEK_CUR) != 0) return false;
    }
  }

  return have_fmt && have_data;
}

static bool WritePcm16WavHeader(FILE* file,
                               uint16_t num_channels,
                               uint32_t sample_rate,
                               uint32_t num_frames,
                               uint32_t* out_data_size_bytes) {
  const uint16_t bits_per_sample = 16;
  const uint16_t block_align = static_cast<uint16_t>(num_channels * 2);
  const uint32_t byte_rate = sample_rate * block_align;
  const uint32_t data_size_bytes = num_frames * block_align;
  const uint32_t riff_size = 4 + (8 + 16) + (8 + data_size_bytes);

  if (out_data_size_bytes) *out_data_size_bytes = data_size_bytes;

  if (fwrite("RIFF", 1, 4, file) != 4) return false;
  if (!WriteLE32(file, riff_size)) return false;
  if (fwrite("WAVE", 1, 4, file) != 4) return false;

  if (fwrite("fmt ", 1, 4, file) != 4) return false;
  if (!WriteLE32(file, 16)) return false;
  if (!WriteLE16(file, 1)) return false;  // PCM
  if (!WriteLE16(file, num_channels)) return false;
  if (!WriteLE32(file, sample_rate)) return false;
  if (!WriteLE32(file, byte_rate)) return false;
  if (!WriteLE16(file, block_align)) return false;
  if (!WriteLE16(file, bits_per_sample)) return false;

  if (fwrite("data", 1, 4, file) != 4) return false;
  if (!WriteLE32(file, data_size_bytes)) return false;

  return true;
}

static void PrintUsage(const char* argv0) {
  std::fprintf(
      stderr,
      "Usage:\n"
      "  %s <input.wav> <output.wav> [--mic0 N] [--mic1 N] [--ref N] [--frame N]\n"
      "\n"
      "Assumptions:\n"
      "  - Input is PCM16 WAV with >= 3 channels.\n"
      "  - Channel indices are 0-based; default: mic0=0 mic1=1 ref=2.\n"
      "  - Output is 2-channel PCM16 WAV (AEC(mic0,ref), AEC(mic1,ref)).\n",
      argv0);
}

static bool ParseIntArg(const char* s, int& out) {
  if (!s || !*s) return false;
  char* end = nullptr;
  long v = std::strtol(s, &end, 10);
  if (!end || *end != '\0') return false;
  if (v < -2147483648L || v > 2147483647L) return false;
  out = static_cast<int>(v);
  return true;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 3) {
    PrintUsage(argv[0]);
    return 2;
  }

  std::string in_path = argv[1];
  std::string out_path = argv[2];

  int mic0_ch = 0;
  int mic1_ch = 1;
  int ref_ch = 2;
  int frame_size = 256;

  for (int i = 3; i < argc; i++) {
    const char* key = argv[i];
    auto need_value = [&](int& dst) -> bool {
      if (i + 1 >= argc) return false;
      return ParseIntArg(argv[++i], dst);
    };

    if (std::strcmp(key, "--mic0") == 0) {
      if (!need_value(mic0_ch)) return (PrintUsage(argv[0]), 2);
    } else if (std::strcmp(key, "--mic1") == 0) {
      if (!need_value(mic1_ch)) return (PrintUsage(argv[0]), 2);
    } else if (std::strcmp(key, "--ref") == 0) {
      if (!need_value(ref_ch)) return (PrintUsage(argv[0]), 2);
    } else if (std::strcmp(key, "--frame") == 0) {
      if (!need_value(frame_size)) return (PrintUsage(argv[0]), 2);
    } else {
      std::fprintf(stderr, "Unknown arg: %s\n", key);
      PrintUsage(argv[0]);
      return 2;
    }
  }

  if (frame_size <= 0) {
    std::fprintf(stderr, "Invalid --frame: %d\n", frame_size);
    return 2;
  }

  FILE* fin = std::fopen(in_path.c_str(), "rb");
  if (!fin) {
    std::perror(("fopen: " + in_path).c_str());
    return 1;
  }

  WavFormat fmt;
  long data_offset = 0;
  uint32_t data_size_bytes = 0;
  if (!ParseWavHeader(fin, fmt, data_offset, data_size_bytes)) {
    std::fprintf(stderr, "Failed to parse WAV header: %s\n", in_path.c_str());
    std::fclose(fin);
    return 1;
  }

  if (fmt.audio_format != 1 || fmt.bits_per_sample != 16 || fmt.block_align != fmt.num_channels * 2) {
    std::fprintf(stderr,
                 "Unsupported WAV format (need PCM16): format=%u bps=%u ch=%u block_align=%u\n",
                 fmt.audio_format, fmt.bits_per_sample, fmt.num_channels, fmt.block_align);
    std::fclose(fin);
    return 1;
  }

  if (fmt.num_channels < 3) {
    std::fprintf(stderr, "Need >=3 channels (mic0,mic1,ref). Got %u\n", fmt.num_channels);
    std::fclose(fin);
    return 1;
  }

  if (mic0_ch < 0 || mic1_ch < 0 || ref_ch < 0 ||
      mic0_ch >= static_cast<int>(fmt.num_channels) ||
      mic1_ch >= static_cast<int>(fmt.num_channels) ||
      ref_ch >= static_cast<int>(fmt.num_channels)) {
    std::fprintf(stderr, "Channel index out of range for input with %u channels\n", fmt.num_channels);
    std::fclose(fin);
    return 1;
  }

  const uint32_t total_frames =
      data_size_bytes / static_cast<uint32_t>(fmt.block_align);

  if (fseek(fin, data_offset, SEEK_SET) != 0) {
    std::perror("fseek(data)");
    std::fclose(fin);
    return 1;
  }

  FILE* fout = std::fopen(out_path.c_str(), "wb");
  if (!fout) {
    std::perror(("fopen: " + out_path).c_str());
    std::fclose(fin);
    return 1;
  }

  if (!WritePcm16WavHeader(fout, 2, fmt.sample_rate, total_frames, nullptr)) {
    std::fprintf(stderr, "Failed to write WAV header: %s\n", out_path.c_str());
    std::fclose(fin);
    std::fclose(fout);
    return 1;
  }

  const int filter_blocks = 8;
  const int filter_length = frame_size * filter_blocks;

  SpeexEchoState* st0 = speex_echo_state_init(frame_size, filter_length, static_cast<int>(fmt.sample_rate));
  SpeexEchoState* st1 = speex_echo_state_init(frame_size, filter_length, static_cast<int>(fmt.sample_rate));
  SpeexPreprocessState* den0 = speex_preprocess_state_init(frame_size, static_cast<int>(fmt.sample_rate), st0);
  SpeexPreprocessState* den1 = speex_preprocess_state_init(frame_size, static_cast<int>(fmt.sample_rate), st1);

  std::vector<int16_t> in_interleaved(static_cast<size_t>(frame_size) * fmt.num_channels);
  std::vector<int16_t> mic0(static_cast<size_t>(frame_size));
  std::vector<int16_t> mic1(static_cast<size_t>(frame_size));
  std::vector<int16_t> ref(static_cast<size_t>(frame_size));
  std::vector<int16_t> out0(static_cast<size_t>(frame_size));
  std::vector<int16_t> out1(static_cast<size_t>(frame_size));
  std::vector<int16_t> out_interleaved(static_cast<size_t>(frame_size) * 2);

  uint32_t processed = 0;
  while (processed < total_frames) {
    const uint32_t remaining = total_frames - processed;
    const uint32_t want = remaining < static_cast<uint32_t>(frame_size)
                              ? remaining
                              : static_cast<uint32_t>(frame_size);

    const size_t want_samples = static_cast<size_t>(want) * fmt.num_channels;
    const size_t got = fread(in_interleaved.data(), sizeof(int16_t), want_samples, fin);
    if (got != want_samples) {
      std::fprintf(stderr, "Short read: expected %zu samples, got %zu\n", want_samples, got);
      break;
    }

    for (uint32_t i = 0; i < want; i++) {
      mic0[i] = in_interleaved[static_cast<size_t>(i) * fmt.num_channels + static_cast<size_t>(mic0_ch)];
      mic1[i] = in_interleaved[static_cast<size_t>(i) * fmt.num_channels + static_cast<size_t>(mic1_ch)];
      ref[i] = in_interleaved[static_cast<size_t>(i) * fmt.num_channels + static_cast<size_t>(ref_ch)];
    }
    for (uint32_t i = want; i < static_cast<uint32_t>(frame_size); i++) {
      mic0[i] = 0;
      mic1[i] = 0;
      ref[i] = 0;
    }

    speex_echo_cancellation(st0, reinterpret_cast<const __int16*>(mic0.data()),
                            reinterpret_cast<const __int16*>(ref.data()),
                            reinterpret_cast<__int16*>(out0.data()));
    speex_echo_cancellation(st1, reinterpret_cast<const __int16*>(mic1.data()),
                            reinterpret_cast<const __int16*>(ref.data()),
                            reinterpret_cast<__int16*>(out1.data()));
    speex_preprocess_run(den0, reinterpret_cast<__int16*>(out0.data()));
    speex_preprocess_run(den1, reinterpret_cast<__int16*>(out1.data()));

    for (uint32_t i = 0; i < want; i++) {
      out_interleaved[static_cast<size_t>(i) * 2 + 0] = out0[i];
      out_interleaved[static_cast<size_t>(i) * 2 + 1] = out1[i];
    }

    if (fwrite(out_interleaved.data(), sizeof(int16_t), static_cast<size_t>(want) * 2, fout) !=
        static_cast<size_t>(want) * 2) {
      std::perror("fwrite");
      break;
    }

    processed += want;
  }

  speex_preprocess_state_destroy(den0);
  speex_preprocess_state_destroy(den1);
  speex_echo_state_destroy(st0);
  speex_echo_state_destroy(st1);

  std::fclose(fin);
  std::fclose(fout);

  if (processed != total_frames) {
    std::fprintf(stderr, "Processing incomplete: %u/%u frames\n", processed, total_frames);
    return 1;
  }

  return 0;
}

