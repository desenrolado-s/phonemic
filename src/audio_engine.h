#ifndef PHONEMIC_AUDIO_ENGINE_H
#define PHONEMIC_AUDIO_ENGINE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PHONEMIC_SAMPLE_RATE 48000
#define PHONEMIC_CHANNELS 1

typedef struct AudioEngine AudioEngine;

typedef struct {
    char id[256];
    char name[256];
    bool is_virtual_cable;
} AudioOutputDevice;

AudioEngine *audio_engine_new(void);
void audio_engine_free(AudioEngine *engine);

/* Starts the virtual microphone node (PipeWire on Linux, WASAPI virtual cable on Windows). */
bool audio_engine_start(AudioEngine *engine, char *err_buf, size_t err_len);
void audio_engine_stop(AudioEngine *engine);
bool audio_engine_is_running(const AudioEngine *engine);

/* Output device selection (Windows WASAPI; stubs on Linux) */
size_t audio_engine_list_output_devices(AudioOutputDevice *out, size_t max_count);
void audio_engine_set_output_device_id(AudioEngine *engine, const char *device_id);
const char *audio_engine_get_active_device_name(const AudioEngine *engine);
bool audio_engine_has_virtual_cable(void);

/* Push S16_LE mono 48kHz samples from network thread into the virtual mic ring buffer. */
void audio_engine_push_samples(AudioEngine *engine, const int16_t *samples, size_t count);

/* Thread-safe controls & metering */
void audio_engine_set_gain(AudioEngine *engine, float gain);
float audio_engine_get_gain(const AudioEngine *engine);

void audio_engine_set_muted(AudioEngine *engine, bool muted);
bool audio_engine_is_muted(const AudioEngine *engine);

void audio_engine_set_noise_gate(AudioEngine *engine, float threshold);
float audio_engine_get_noise_gate(const AudioEngine *engine);

float audio_engine_get_rms_level(const AudioEngine *engine);
float audio_engine_get_peak_level(const AudioEngine *engine);
uint32_t audio_engine_get_buffer_ms(const AudioEngine *engine);
uint64_t audio_engine_get_overruns(const AudioEngine *engine);
uint64_t audio_engine_get_underruns(const AudioEngine *engine);

#endif /* PHONEMIC_AUDIO_ENGINE_H */
