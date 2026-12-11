#define _POSIX_C_SOURCE 200809L

#include "audio_engine.h"

#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>
#include <spa/param/audio/raw-utils.h>

#define RING_CAPACITY 48000       /* 1.0 second @ 48 kHz mono */
#define MAX_BUFFER_SAMPLES 4800   /* Cap latency at 100 ms by trimming oldest */
#define PREBUFFER_SAMPLES 960     /* Wait for 20 ms before starting playback after underrun */

struct AudioEngine {
    struct pw_thread_loop *loop;
    struct pw_stream *stream;
    struct spa_hook stream_listener;

    pthread_mutex_t ring_lock;
    int16_t ring[RING_CAPACITY];
    size_t read_pos;
    size_t write_pos;
    size_t available;
    bool prebuffering;

    atomic_bool running;
    atomic_bool muted;
    _Atomic float gain;
    _Atomic float noise_gate;
    _Atomic float rms_level;
    _Atomic float peak_level;
    _Atomic uint64_t overruns;
    _Atomic uint64_t underruns;
};

static pthread_once_t pw_init_once = PTHREAD_ONCE_INIT;

static void init_pipewire_once(void) {
    pw_init(NULL, NULL);
}

static size_t ring_pop(AudioEngine *e, int16_t *dst, size_t count) {
    pthread_mutex_lock(&e->ring_lock);

    if (e->prebuffering) {
        if (e->available < PREBUFFER_SAMPLES) {
            pthread_mutex_unlock(&e->ring_lock);
            memset(dst, 0, count * sizeof(int16_t));
            return 0;
        }
        e->prebuffering = false;
    }

    size_t to_read = count < e->available ? count : e->available;
    if (to_read == 0) {
        e->prebuffering = true;
        pthread_mutex_unlock(&e->ring_lock);
        memset(dst, 0, count * sizeof(int16_t));
        atomic_fetch_add_explicit(&e->underruns, 1, memory_order_relaxed);
        return 0;
    }

    size_t first = RING_CAPACITY - e->read_pos;
    if (first > to_read) first = to_read;
    memcpy(dst, &e->ring[e->read_pos], first * sizeof(int16_t));
    if (to_read > first) {
        memcpy(dst + first, &e->ring[0], (to_read - first) * sizeof(int16_t));
    }
    e->read_pos = (e->read_pos + to_read) % RING_CAPACITY;
    e->available -= to_read;

    if (to_read < count) {
        memset(dst + to_read, 0, (count - to_read) * sizeof(int16_t));
        e->prebuffering = true;
        atomic_fetch_add_explicit(&e->underruns, 1, memory_order_relaxed);
    }

    pthread_mutex_unlock(&e->ring_lock);
    return to_read;
}

static void on_stream_process(void *userdata) {
    AudioEngine *e = userdata;
    struct pw_buffer *b = pw_stream_dequeue_buffer(e->stream);
    if (!b) return;

    struct spa_buffer *buf = b->buffer;
    int16_t *dst = buf->datas[0].data;
    if (!dst) {
        pw_stream_queue_buffer(e->stream, b);
        return;
    }

    uint32_t stride = sizeof(int16_t) * PHONEMIC_CHANNELS;
    uint32_t n_frames = buf->datas[0].maxsize / stride;
    if (b->requested > 0 && b->requested < n_frames) {
        n_frames = (uint32_t)b->requested;
    }
    if (n_frames == 0) n_frames = 480;

    ring_pop(e, dst, n_frames);

    if (atomic_load_explicit(&e->muted, memory_order_relaxed)) {
        memset(dst, 0, n_frames * stride);
    }

    buf->datas[0].chunk->offset = 0;
    buf->datas[0].chunk->stride = stride;
    buf->datas[0].chunk->size = n_frames * stride;

    pw_stream_queue_buffer(e->stream, b);
}

static void on_stream_state_changed(void *userdata,
                                    enum pw_stream_state old,
                                    enum pw_stream_state state,
                                    const char *error) {
    (void)old;
    AudioEngine *e = userdata;
    if (state == PW_STREAM_STATE_ERROR) {
        fprintf(stderr, "[audio] PipeWire stream error: %s\n", error ? error : "unknown");
        atomic_store_explicit(&e->running, false, memory_order_release);
    }
}

static const struct pw_stream_events stream_events = {
    PW_VERSION_STREAM_EVENTS,
    .state_changed = on_stream_state_changed,
    .process = on_stream_process,
};

AudioEngine *audio_engine_new(void) {
    pthread_once(&pw_init_once, init_pipewire_once);

    AudioEngine *e = calloc(1, sizeof(AudioEngine));
    if (!e) return NULL;

    pthread_mutex_init(&e->ring_lock, NULL);
    e->prebuffering = true;
    atomic_init(&e->running, false);
    atomic_init(&e->muted, false);
    atomic_init(&e->gain, 1.0f);
    atomic_init(&e->noise_gate, 0.0f);
    atomic_init(&e->rms_level, 0.0f);
    atomic_init(&e->peak_level, 0.0f);
    atomic_init(&e->overruns, 0);
    atomic_init(&e->underruns, 0);
    return e;
}

void audio_engine_free(AudioEngine *e) {
    if (!e) return;
    audio_engine_stop(e);
    pthread_mutex_destroy(&e->ring_lock);
    free(e);
}

bool audio_engine_start(AudioEngine *e, char *err_buf, size_t err_len) {
    if (!e) return false;
    if (atomic_load_explicit(&e->running, memory_order_acquire)) return true;

    pthread_mutex_lock(&e->ring_lock);
    e->read_pos = 0;
    e->write_pos = 0;
    e->available = 0;
    e->prebuffering = true;
    pthread_mutex_unlock(&e->ring_lock);
    atomic_store_explicit(&e->overruns, 0, memory_order_relaxed);
    atomic_store_explicit(&e->underruns, 0, memory_order_relaxed);

    e->loop = pw_thread_loop_new("phonemic-audio", NULL);
    if (!e->loop) {
        if (err_buf) snprintf(err_buf, err_len, "Falha ao criar pw_thread_loop");
        return false;
    }

    struct pw_properties *props = pw_properties_new(
        PW_KEY_MEDIA_TYPE, "Audio",
        PW_KEY_MEDIA_CATEGORY, "Source",
        PW_KEY_MEDIA_CLASS, "Audio/Source",
        PW_KEY_NODE_NAME, "phonemic-mic",
        PW_KEY_NODE_DESCRIPTION, "PhoneMic (Virtual Microphone)",
        PW_KEY_NODE_NICK, "PhoneMic",
        PW_KEY_NODE_ALWAYS_PROCESS, "true",
        PW_KEY_NODE_LATENCY, "480/48000",
        NULL);

    pw_thread_loop_lock(e->loop);

    e->stream = pw_stream_new_simple(
        pw_thread_loop_get_loop(e->loop),
        "PhoneMic",
        props,
        &stream_events,
        e);

    if (!e->stream) {
        pw_thread_loop_unlock(e->loop);
        pw_thread_loop_destroy(e->loop);
        e->loop = NULL;
        if (err_buf) snprintf(err_buf, err_len, "PipeWire indisponível ou falhou ao criar stream");
        return false;
    }

    uint8_t buffer[1024];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(buffer, sizeof(buffer));
    struct spa_audio_info_raw raw_info = {
        .format = SPA_AUDIO_FORMAT_S16_LE,
        .channels = PHONEMIC_CHANNELS,
        .rate = PHONEMIC_SAMPLE_RATE,
        .position = { SPA_AUDIO_CHANNEL_MONO },
    };
    const struct spa_pod *params[1];
    params[0] = spa_format_audio_raw_build(&b, SPA_PARAM_EnumFormat, &raw_info);

    int res = pw_stream_connect(
        e->stream,
        PW_DIRECTION_OUTPUT,
        PW_ID_ANY,
        PW_STREAM_FLAG_AUTOCONNECT |
        PW_STREAM_FLAG_MAP_BUFFERS |
        PW_STREAM_FLAG_RT_PROCESS,
        params, 1);

    if (res < 0) {
        pw_stream_destroy(e->stream);
        e->stream = NULL;
        pw_thread_loop_unlock(e->loop);
        pw_thread_loop_destroy(e->loop);
        e->loop = NULL;
        if (err_buf) snprintf(err_buf, err_len, "Erro ao conectar stream no PipeWire (%d)", res);
        return false;
    }

    pw_thread_loop_unlock(e->loop);

    if (pw_thread_loop_start(e->loop) < 0) {
        pw_thread_loop_lock(e->loop);
        pw_stream_destroy(e->stream);
        e->stream = NULL;
        pw_thread_loop_unlock(e->loop);
        pw_thread_loop_destroy(e->loop);
        e->loop = NULL;
        if (err_buf) snprintf(err_buf, err_len, "Falha ao iniciar thread do PipeWire");
        return false;
    }

    atomic_store_explicit(&e->running, true, memory_order_release);
    return true;
}

void audio_engine_stop(AudioEngine *e) {
    if (!e) return;
    atomic_store_explicit(&e->running, false, memory_order_release);

    if (e->loop) {
        pw_thread_loop_stop(e->loop);
        if (e->stream) {
            pw_stream_destroy(e->stream);
            e->stream = NULL;
        }
        pw_thread_loop_destroy(e->loop);
        e->loop = NULL;
    }

    atomic_store_explicit(&e->rms_level, 0.0f, memory_order_relaxed);
    atomic_store_explicit(&e->peak_level, 0.0f, memory_order_relaxed);
}

bool audio_engine_is_running(const AudioEngine *e) {
    return e && atomic_load_explicit(&e->running, memory_order_acquire);
}

void audio_engine_push_samples(AudioEngine *e, const int16_t *samples, size_t count) {
    if (!e || !samples || count == 0) return;

    float gain = atomic_load_explicit(&e->gain, memory_order_relaxed);
    float gate = atomic_load_explicit(&e->noise_gate, memory_order_relaxed);
    bool muted = atomic_load_explicit(&e->muted, memory_order_relaxed);

    /* Process in stack chunks so we apply gain/gate and compute RMS/Peak without extra heap alloc */
    int16_t proc[1024];
    size_t offset = 0;
    double sum_sq = 0.0;
    float max_abs = 0.0f;

    while (offset < count) {
        size_t chunk = count - offset;
        if (chunk > 1024) chunk = 1024;

        for (size_t i = 0; i < chunk; i++) {
            float s = (float)samples[offset + i] / 32768.0f;
            s *= gain;
            float a = fabsf(s);
            if (gate > 0.0f && a < gate) {
                s = 0.0f;
                a = 0.0f;
            }
            if (s > 1.0f) s = 1.0f;
            if (s < -1.0f) s = -1.0f;

            if (muted) {
                proc[i] = 0;
            } else {
                proc[i] = (int16_t)(s * 32767.0f);
                sum_sq += (double)s * (double)s;
                if (a > max_abs) max_abs = a;
            }
        }

        if (atomic_load_explicit(&e->running, memory_order_acquire)) {
            pthread_mutex_lock(&e->ring_lock);

            if (e->available + chunk > MAX_BUFFER_SAMPLES) {
                size_t drop = (e->available + chunk) - MAX_BUFFER_SAMPLES;
                e->read_pos = (e->read_pos + drop) % RING_CAPACITY;
                e->available -= drop;
                atomic_fetch_add_explicit(&e->overruns, 1, memory_order_relaxed);
            }

            size_t first = RING_CAPACITY - e->write_pos;
            if (first > chunk) first = chunk;
            memcpy(&e->ring[e->write_pos], proc, first * sizeof(int16_t));
            if (chunk > first) {
                memcpy(&e->ring[0], proc + first, (chunk - first) * sizeof(int16_t));
            }
            e->write_pos = (e->write_pos + chunk) % RING_CAPACITY;
            e->available += chunk;

            pthread_mutex_unlock(&e->ring_lock);
        }

        offset += chunk;
    }

    float rms = muted ? 0.0f : (float)sqrt(sum_sq / (double)count);
    if (rms > 1.0f) rms = 1.0f;
    if (max_abs > 1.0f) max_abs = 1.0f;

    float prev_rms = atomic_load_explicit(&e->rms_level, memory_order_relaxed);
    float smooth_rms = rms > prev_rms ? rms : (prev_rms * 0.72f + rms * 0.28f);
    atomic_store_explicit(&e->rms_level, smooth_rms, memory_order_relaxed);

    float prev_peak = atomic_load_explicit(&e->peak_level, memory_order_relaxed);
    float smooth_peak = max_abs > prev_peak ? max_abs : (prev_peak * 0.85f + max_abs * 0.15f);
    atomic_store_explicit(&e->peak_level, smooth_peak, memory_order_relaxed);
}

void audio_engine_set_gain(AudioEngine *e, float gain) {
    if (!e) return;
    if (gain < 0.0f) gain = 0.0f;
    if (gain > 3.0f) gain = 3.0f;
    atomic_store_explicit(&e->gain, gain, memory_order_relaxed);
}

float audio_engine_get_gain(const AudioEngine *e) {
    return e ? atomic_load_explicit(&e->gain, memory_order_relaxed) : 1.0f;
}

void audio_engine_set_muted(AudioEngine *e, bool muted) {
    if (!e) return;
    atomic_store_explicit(&e->muted, muted, memory_order_relaxed);
    if (muted) {
        atomic_store_explicit(&e->rms_level, 0.0f, memory_order_relaxed);
        atomic_store_explicit(&e->peak_level, 0.0f, memory_order_relaxed);
    }
}

bool audio_engine_is_muted(const AudioEngine *e) {
    return e && atomic_load_explicit(&e->muted, memory_order_relaxed);
}

void audio_engine_set_noise_gate(AudioEngine *e, float threshold) {
    if (!e) return;
    if (threshold < 0.0f) threshold = 0.0f;
    if (threshold > 0.2f) threshold = 0.2f;
    atomic_store_explicit(&e->noise_gate, threshold, memory_order_relaxed);
}

float audio_engine_get_noise_gate(const AudioEngine *e) {
    return e ? atomic_load_explicit(&e->noise_gate, memory_order_relaxed) : 0.0f;
}

float audio_engine_get_rms_level(const AudioEngine *e) {
    return e ? atomic_load_explicit(&e->rms_level, memory_order_relaxed) : 0.0f;
}

float audio_engine_get_peak_level(const AudioEngine *e) {
    return e ? atomic_load_explicit(&e->peak_level, memory_order_relaxed) : 0.0f;
}

uint32_t audio_engine_get_buffer_ms(const AudioEngine *e) {
    if (!e) return 0;
    pthread_mutex_lock((pthread_mutex_t *)&e->ring_lock);
    size_t avail = e->available;
    pthread_mutex_unlock((pthread_mutex_t *)&e->ring_lock);
    return (uint32_t)((avail * 1000ULL) / PHONEMIC_SAMPLE_RATE);
}

uint64_t audio_engine_get_overruns(const AudioEngine *e) {
    return e ? atomic_load_explicit(&e->overruns, memory_order_relaxed) : 0;
}

uint64_t audio_engine_get_underruns(const AudioEngine *e) {
    return e ? atomic_load_explicit(&e->underruns, memory_order_relaxed) : 0;
}
