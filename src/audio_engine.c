#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif

#include "audio_engine.h"

#include <ctype.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <initguid.h>
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <avrt.h>
#include <mmreg.h>
#include <functiondiscoverykeys_devpkey.h>

#ifndef AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM
#define AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM 0x80000000
#endif
#ifndef AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY
#define AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY 0x08000000
#endif
#ifndef AUDCLNT_STREAMFLAGS_EVENTCALLBACK
#define AUDCLNT_STREAMFLAGS_EVENTCALLBACK 0x00040000
#endif
#ifndef WAVE_FORMAT_EXTENSIBLE
#define WAVE_FORMAT_EXTENSIBLE 0xFFFE
#endif
#ifndef WAVE_FORMAT_IEEE_FLOAT
#define WAVE_FORMAT_IEEE_FLOAT 0x0003
#endif
#else
#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>
#include <spa/param/audio/raw-utils.h>
#endif

#define RING_CAPACITY 48000       /* 1.0 second @ 48 kHz mono */
#define MAX_BUFFER_SAMPLES 4800   /* Cap latency at 100 ms by trimming oldest */
#define PREBUFFER_SAMPLES 960     /* Wait for 20 ms before starting playback after underrun */

struct AudioEngine {
#ifdef _WIN32
    pthread_t thread;
    bool thread_started;
    HANDLE stop_event;
    HANDLE audio_event;

    pthread_mutex_t init_lock;
    pthread_cond_t init_cond;
    bool init_done;
    bool init_ok;
    char init_err[256];
#else
    struct pw_thread_loop *loop;
    struct pw_stream *stream;
    struct spa_hook stream_listener;
#endif

    char selected_device_id[256];
    char active_device_name[256];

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

#ifdef _WIN32

static const GUID PHONEMIC_SUBTYPE_IEEE_FLOAT = {
    0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}
};
static const GUID PHONEMIC_SUBTYPE_PCM = {
    0x00000001, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}
};

static bool contains_icase(const char *haystack, const char *needle) {
    if (!haystack || !needle || !needle[0]) return false;
    size_t nlen = strlen(needle);
    for (const char *p = haystack; *p; p++) {
        size_t i = 0;
        while (i < nlen && p[i] &&
               tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) {
            i++;
        }
        if (i == nlen) return true;
    }
    return false;
}

static bool is_virtual_cable_name(const char *name) {
    return contains_icase(name, "cable input") ||
           contains_icase(name, "vb-audio") ||
           contains_icase(name, "voicemeeter") ||
           contains_icase(name, "virtual audio cable") ||
           contains_icase(name, "virtual cable") ||
           contains_icase(name, "hi-fi cable") ||
           contains_icase(name, "line 1") ||
           contains_icase(name, "phonemic");
}

static void wchar_to_utf8(const wchar_t *w, char *out, size_t out_len) {
    if (!out || out_len == 0) return;
    out[0] = '\0';
    if (!w) return;
    WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)out_len, NULL, NULL);
}

static void get_device_friendly_name(IMMDevice *dev, char *out, size_t out_len) {
    snprintf(out, out_len, "Unknown Audio Device");
    IPropertyStore *props = NULL;
    if (SUCCEEDED(IMMDevice_OpenPropertyStore(dev, STGM_READ, &props)) && props) {
        PROPVARIANT var;
        PropVariantInit(&var);
        if (SUCCEEDED(IPropertyStore_GetValue(props, &PKEY_Device_FriendlyName, &var))) {
            if (var.vt == VT_LPWSTR && var.pwszVal) {
                wchar_to_utf8(var.pwszVal, out, out_len);
            }
            PropVariantClear(&var);
        }
        IPropertyStore_Release(props);
    }
}

size_t audio_engine_list_output_devices(AudioOutputDevice *out, size_t max_count) {
    if (!out || max_count == 0) return 0;

    HRESULT hr_com = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    bool com_init = SUCCEEDED(hr_com);

    IMMDeviceEnumerator *enumerator = NULL;
    HRESULT hr = CoCreateInstance(
        &CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL,
        &IID_IMMDeviceEnumerator, (void **)&enumerator);
    if (FAILED(hr) || !enumerator) {
        if (com_init) CoUninitialize();
        return 0;
    }

    IMMDeviceCollection *col = NULL;
    hr = IMMDeviceEnumerator_EnumAudioEndpoints(enumerator, eRender, DEVICE_STATE_ACTIVE, &col);
    if (FAILED(hr) || !col) {
        IMMDeviceEnumerator_Release(enumerator);
        if (com_init) CoUninitialize();
        return 0;
    }

    UINT count = 0;
    IMMDeviceCollection_GetCount(col, &count);

    AudioOutputDevice *tmp = calloc(count > 0 ? count : 1, sizeof(AudioOutputDevice));
    size_t valid = 0;
    if (tmp) {
        for (UINT i = 0; i < count; i++) {
            IMMDevice *dev = NULL;
            if (SUCCEEDED(IMMDeviceCollection_Item(col, i, &dev)) && dev) {
                LPWSTR wid = NULL;
                if (SUCCEEDED(IMMDevice_GetId(dev, &wid)) && wid) {
                    wchar_to_utf8(wid, tmp[valid].id, sizeof(tmp[valid].id));
                    CoTaskMemFree(wid);
                    get_device_friendly_name(dev, tmp[valid].name, sizeof(tmp[valid].name));
                    tmp[valid].is_virtual_cable = is_virtual_cable_name(tmp[valid].name);
                    valid++;
                }
                IMMDevice_Release(dev);
            }
        }
    }

    /* Put virtual cables first so auto-selection and UI dropdown prioritize them */
    size_t written = 0;
    for (int pass = 0; pass < 2 && written < max_count; pass++) {
        bool want_vc = (pass == 0);
        for (size_t i = 0; i < valid && written < max_count; i++) {
            if (tmp[i].is_virtual_cable == want_vc) {
                out[written++] = tmp[i];
            }
        }
    }

    free(tmp);
    IMMDeviceCollection_Release(col);
    IMMDeviceEnumerator_Release(enumerator);
    if (com_init) CoUninitialize();
    return written;
}

bool audio_engine_has_virtual_cable(void) {
    AudioOutputDevice devs[32];
    size_t n = audio_engine_list_output_devices(devs, 32);
    for (size_t i = 0; i < n; i++) {
        if (devs[i].is_virtual_cable) return true;
    }
    return false;
}

void audio_engine_set_output_device_id(AudioEngine *e, const char *device_id) {
    if (!e) return;
    if (device_id && device_id[0]) {
        snprintf(e->selected_device_id, sizeof(e->selected_device_id), "%s", device_id);
    } else {
        e->selected_device_id[0] = '\0';
    }
}

const char *audio_engine_get_active_device_name(const AudioEngine *e) {
    if (!e || !audio_engine_is_running(e)) return "Inactive";
    return e->active_device_name[0] ? e->active_device_name : "Virtual Cable";
}

typedef struct {
    bool is_float;
    uint16_t bits;
    uint16_t channels;
    uint32_t sample_rate;
    double phase;
    int16_t last_sample;
} MixConverter;

static void write_converted_frames(AudioEngine *e,
                                   MixConverter *conv,
                                   uint8_t *dst,
                                   uint32_t frames,
                                   bool muted) {
    if (muted) {
        size_t bytes = (size_t)frames * conv->channels * (conv->bits / 8);
        memset(dst, 0, bytes);
        return;
    }

    /* Fast path: exact 48 kHz mono S16_LE */
    if (!conv->is_float && conv->bits == 16 && conv->channels == 1 &&
        conv->sample_rate == PHONEMIC_SAMPLE_RATE) {
        ring_pop(e, (int16_t *)dst, frames);
        return;
    }

    /* Pull source 48kHz mono samples (with linear resampling if device rate != 48kHz) */
    int16_t src_buf[4096];
    uint32_t src_needed = frames;
    double step = 1.0;
    if (conv->sample_rate != PHONEMIC_SAMPLE_RATE) {
        step = (double)PHONEMIC_SAMPLE_RATE / (double)conv->sample_rate;
        src_needed = (uint32_t)ceil((double)frames * step) + 2;
    }
    if (src_needed > 4096) src_needed = 4096;

    ring_pop(e, src_buf, src_needed);

    for (uint32_t f = 0; f < frames; f++) {
        float s_norm = 0.0f;
        if (conv->sample_rate == PHONEMIC_SAMPLE_RATE) {
            uint32_t idx = f < src_needed ? f : (src_needed - 1);
            s_norm = (float)src_buf[idx] / 32768.0f;
        } else {
            uint32_t idx = (uint32_t)conv->phase;
            double frac = conv->phase - (double)idx;
            int16_t s0 = (idx == 0) ? conv->last_sample :
                         (idx - 1 < src_needed ? src_buf[idx - 1] : 0);
            int16_t s1 = (idx < src_needed) ? src_buf[idx] : 0;
            s_norm = ((float)s0 + (float)(s1 - s0) * (float)frac) / 32768.0f;
            conv->phase += step;
        }

        if (conv->is_float && conv->bits == 32) {
            float *fdst = (float *)dst + (size_t)f * conv->channels;
            for (uint16_t c = 0; c < conv->channels; c++) {
                fdst[c] = s_norm;
            }
        } else if (!conv->is_float && conv->bits == 16) {
            int16_t s16 = (int16_t)(s_norm * 32767.0f);
            int16_t *idst = (int16_t *)dst + (size_t)f * conv->channels;
            for (uint16_t c = 0; c < conv->channels; c++) {
                idst[c] = s16;
            }
        }
    }

    if (conv->sample_rate != PHONEMIC_SAMPLE_RATE && src_needed > 0) {
        uint32_t consumed = (uint32_t)conv->phase;
        if (consumed > 0 && consumed <= src_needed) {
            conv->last_sample = src_buf[consumed - 1];
            conv->phase -= (double)consumed;
        } else {
            conv->phase = 0.0;
        }
    }
}

static void signal_wasapi_init(AudioEngine *e, bool ok, const char *err_msg) {
    pthread_mutex_lock(&e->init_lock);
    e->init_ok = ok;
    if (err_msg && err_msg[0]) {
        snprintf(e->init_err, sizeof(e->init_err), "%s", err_msg);
    } else {
        e->init_err[0] = '\0';
    }
    e->init_done = true;
    pthread_cond_signal(&e->init_cond);
    pthread_mutex_unlock(&e->init_lock);
}

static void *wasapi_thread_fn(void *arg) {
    AudioEngine *e = arg;
    HRESULT hr_com = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    bool com_init = SUCCEEDED(hr_com);

    IMMDeviceEnumerator *enumerator = NULL;
    IMMDevice *device = NULL;
    IAudioClient *client = NULL;
    IAudioRenderClient *render = NULL;
    WAVEFORMATEX *mix_fmt = NULL;
    HANDLE mmcss = NULL;

    HRESULT hr = CoCreateInstance(
        &CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL,
        &IID_IMMDeviceEnumerator, (void **)&enumerator);
    if (FAILED(hr) || !enumerator) {
        signal_wasapi_init(e, false, "Failed to initialize Windows Audio (MMDeviceEnumerator)");
        goto cleanup;
    }

    if (e->selected_device_id[0]) {
        wchar_t wid[256] = {0};
        MultiByteToWideChar(CP_UTF8, 0, e->selected_device_id, -1, wid, 255);
        hr = IMMDeviceEnumerator_GetDevice(enumerator, wid, &device);
        if (FAILED(hr) || !device) {
            signal_wasapi_init(e, false, "Selected audio output device is unavailable");
            goto cleanup;
        }
    } else {
        AudioOutputDevice devs[32];
        size_t n = audio_engine_list_output_devices(devs, 32);
        const char *vc_id = NULL;
        for (size_t i = 0; i < n; i++) {
            if (devs[i].is_virtual_cable) {
                vc_id = devs[i].id;
                break;
            }
        }
        if (!vc_id) {
            signal_wasapi_init(
                e, false,
                "No virtual audio cable found (e.g. VB-CABLE). Install VB-CABLE so apps see a microphone, or select an Output Device.");
            goto cleanup;
        }
        wchar_t wid[256] = {0};
        MultiByteToWideChar(CP_UTF8, 0, vc_id, -1, wid, 255);
        hr = IMMDeviceEnumerator_GetDevice(enumerator, wid, &device);
        if (FAILED(hr) || !device) {
            signal_wasapi_init(e, false, "Failed to open virtual audio cable device");
            goto cleanup;
        }
    }

    char dev_name[256];
    get_device_friendly_name(device, dev_name, sizeof(dev_name));
    if (contains_icase(dev_name, "cable input")) {
        snprintf(e->active_device_name, sizeof(e->active_device_name),
                 "CABLE Input (Mic: CABLE Output)");
    } else {
        snprintf(e->active_device_name, sizeof(e->active_device_name), "%s", dev_name);
    }

    hr = IMMDevice_Activate(device, &IID_IAudioClient, CLSCTX_ALL, NULL, (void **)&client);
    if (FAILED(hr) || !client) {
        signal_wasapi_init(e, false, "Failed to activate WASAPI audio client");
        goto cleanup;
    }

    WAVEFORMATEX target_wfx = {0};
    target_wfx.wFormatTag = WAVE_FORMAT_PCM;
    target_wfx.nChannels = PHONEMIC_CHANNELS;
    target_wfx.nSamplesPerSec = PHONEMIC_SAMPLE_RATE;
    target_wfx.wBitsPerSample = 16;
    target_wfx.nBlockAlign = (target_wfx.nChannels * target_wfx.wBitsPerSample) / 8;
    target_wfx.nAvgBytesPerSec = target_wfx.nSamplesPerSec * target_wfx.nBlockAlign;

    MixConverter conv = {
        .is_float = false,
        .bits = 16,
        .channels = PHONEMIC_CHANNELS,
        .sample_rate = PHONEMIC_SAMPLE_RATE,
        .phase = 0.0,
        .last_sample = 0,
    };

    bool use_event = true;
    REFERENCE_TIME dur = 200000; /* 20 ms */
    hr = IAudioClient_Initialize(
        client,
        AUDCLNT_SHAREMODE_SHARED,
        AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
        AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
        AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
        dur, 0, &target_wfx, NULL);

    if (FAILED(hr)) {
        use_event = false;
        hr = IAudioClient_Initialize(
            client,
            AUDCLNT_SHAREMODE_SHARED,
            AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
            AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
            dur, 0, &target_wfx, NULL);
    }

    if (FAILED(hr)) {
        hr = IAudioClient_GetMixFormat(client, &mix_fmt);
        if (FAILED(hr) || !mix_fmt) {
            signal_wasapi_init(e, false, "Failed to query WASAPI device mix format");
            goto cleanup;
        }
        conv.channels = mix_fmt->nChannels;
        conv.sample_rate = mix_fmt->nSamplesPerSec;
        conv.bits = mix_fmt->wBitsPerSample;
        if (mix_fmt->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) {
            conv.is_float = true;
        } else if (mix_fmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE &&
                   mix_fmt->cbSize >= 22) {
            const WAVEFORMATEXTENSIBLE *ext = (const WAVEFORMATEXTENSIBLE *)mix_fmt;
            conv.is_float = IsEqualGUID(&ext->SubFormat, &PHONEMIC_SUBTYPE_IEEE_FLOAT);
            if (!conv.is_float && !IsEqualGUID(&ext->SubFormat, &PHONEMIC_SUBTYPE_PCM)) {
                signal_wasapi_init(e, false, "Unsupported audio device sample format");
                goto cleanup;
            }
        }

        use_event = true;
        hr = IAudioClient_Initialize(
            client, AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
            dur, 0, mix_fmt, NULL);
        if (FAILED(hr)) {
            use_event = false;
            hr = IAudioClient_Initialize(
                client, AUDCLNT_SHAREMODE_SHARED, 0,
                dur, 0, mix_fmt, NULL);
        }
        if (FAILED(hr)) {
            signal_wasapi_init(e, false, "Failed to initialize WASAPI audio stream");
            goto cleanup;
        }
    }

    if (use_event) {
        hr = IAudioClient_SetEventHandle(client, e->audio_event);
        if (FAILED(hr)) use_event = false;
    }

    UINT32 buf_frames = 0;
    hr = IAudioClient_GetBufferSize(client, &buf_frames);
    if (FAILED(hr) || buf_frames == 0) {
        signal_wasapi_init(e, false, "Failed to get WASAPI buffer size");
        goto cleanup;
    }

    hr = IAudioClient_GetService(client, &IID_IAudioRenderClient, (void **)&render);
    if (FAILED(hr) || !render) {
        signal_wasapi_init(e, false, "Failed to get WASAPI render service");
        goto cleanup;
    }

    BYTE *init_data = NULL;
    if (SUCCEEDED(IAudioRenderClient_GetBuffer(render, buf_frames, &init_data)) && init_data) {
        IAudioRenderClient_ReleaseBuffer(render, buf_frames, AUDCLNT_BUFFERFLAGS_SILENT);
    }

    hr = IAudioClient_Start(client);
    if (FAILED(hr)) {
        signal_wasapi_init(e, false, "Failed to start WASAPI audio stream");
        goto cleanup;
    }

    DWORD task_idx = 0;
    mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task_idx);

    atomic_store_explicit(&e->running, true, memory_order_release);
    signal_wasapi_init(e, true, NULL);

    HANDLE handles[2] = {e->stop_event, e->audio_event};
    while (atomic_load_explicit(&e->running, memory_order_acquire)) {
        DWORD wait_res = WaitForMultipleObjects(
            use_event ? 2 : 1, handles, FALSE, use_event ? 50 : 5);
        if (wait_res == WAIT_OBJECT_0 ||
            !atomic_load_explicit(&e->running, memory_order_acquire)) {
            break;
        }

        UINT32 padding = 0;
        if (FAILED(IAudioClient_GetCurrentPadding(client, &padding))) continue;
        if (padding >= buf_frames) continue;

        UINT32 frames_avail = buf_frames - padding;
        if (frames_avail == 0) continue;

        BYTE *dst = NULL;
        hr = IAudioRenderClient_GetBuffer(render, frames_avail, &dst);
        if (SUCCEEDED(hr) && dst) {
            bool muted = atomic_load_explicit(&e->muted, memory_order_relaxed);
            write_converted_frames(e, &conv, dst, frames_avail, muted);
            IAudioRenderClient_ReleaseBuffer(render, frames_avail, 0);
        }
    }

    IAudioClient_Stop(client);

cleanup:
    if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
    if (mix_fmt) CoTaskMemFree(mix_fmt);
    if (render) IAudioRenderClient_Release(render);
    if (client) IAudioClient_Release(client);
    if (device) IMMDevice_Release(device);
    if (enumerator) IMMDeviceEnumerator_Release(enumerator);
    if (com_init) CoUninitialize();
    return NULL;
}

AudioEngine *audio_engine_new(void) {
    AudioEngine *e = calloc(1, sizeof(AudioEngine));
    if (!e) return NULL;

    pthread_mutex_init(&e->ring_lock, NULL);
    pthread_mutex_init(&e->init_lock, NULL);
    pthread_cond_init(&e->init_cond, NULL);
    e->stop_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    e->audio_event = CreateEventW(NULL, FALSE, FALSE, NULL);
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
    if (e->stop_event) CloseHandle(e->stop_event);
    if (e->audio_event) CloseHandle(e->audio_event);
    pthread_cond_destroy(&e->init_cond);
    pthread_mutex_destroy(&e->init_lock);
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

    if (e->stop_event) ResetEvent(e->stop_event);
    if (e->audio_event) ResetEvent(e->audio_event);

    pthread_mutex_lock(&e->init_lock);
    e->init_done = false;
    e->init_ok = false;
    e->init_err[0] = '\0';
    pthread_mutex_unlock(&e->init_lock);

    if (pthread_create(&e->thread, NULL, wasapi_thread_fn, e) != 0) {
        if (err_buf) snprintf(err_buf, err_len, "Failed to create WASAPI audio thread");
        return false;
    }
    e->thread_started = true;

    pthread_mutex_lock(&e->init_lock);
    while (!e->init_done) {
        pthread_cond_wait(&e->init_cond, &e->init_lock);
    }
    bool ok = e->init_ok;
    if (!ok && err_buf) {
        snprintf(err_buf, err_len, "%s", e->init_err);
    }
    pthread_mutex_unlock(&e->init_lock);

    if (!ok) {
        audio_engine_stop(e);
        return false;
    }
    return true;
}

void audio_engine_stop(AudioEngine *e) {
    if (!e) return;
    atomic_store_explicit(&e->running, false, memory_order_release);
    if (e->stop_event) SetEvent(e->stop_event);
    if (e->thread_started) {
        pthread_join(e->thread, NULL);
        e->thread_started = false;
    }
    e->active_device_name[0] = '\0';
    atomic_store_explicit(&e->rms_level, 0.0f, memory_order_relaxed);
    atomic_store_explicit(&e->peak_level, 0.0f, memory_order_relaxed);
}

#else /* Linux PipeWire */

static pthread_once_t pw_init_once = PTHREAD_ONCE_INIT;

static void init_pipewire_once(void) {
    pw_init(NULL, NULL);
}

size_t audio_engine_list_output_devices(AudioOutputDevice *out, size_t max_count) {
    (void)out; (void)max_count;
    return 0;
}

void audio_engine_set_output_device_id(AudioEngine *e, const char *device_id) {
    (void)e; (void)device_id;
}

const char *audio_engine_get_active_device_name(const AudioEngine *e) {
    return (e && audio_engine_is_running(e)) ? "PhoneMic (Virtual Microphone)" : "Inactive";
}

bool audio_engine_has_virtual_cable(void) {
    return true;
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
        if (err_buf) snprintf(err_buf, err_len, "Failed to create pw_thread_loop");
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
        if (err_buf) snprintf(err_buf, err_len, "PipeWire unavailable or failed to create stream");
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
        if (err_buf) snprintf(err_buf, err_len, "Failed to connect PipeWire stream (%d)", res);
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
        if (err_buf) snprintf(err_buf, err_len, "Failed to start PipeWire thread");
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

#endif /* _WIN32 */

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
