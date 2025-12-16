/*
 * GStreamer Whisper STT Plugin
 * Supports both file transcription and live streaming
 */

#include <gst/gst.h>
#include <gst/base/gstbasetransform.h>
#include <string.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <vector>
#include <mutex>
#include <thread>
#include <cmath>
#include "comm.h"
// Whisper.cpp headers
#include "whisper.h"

GST_DEBUG_CATEGORY_STATIC(gst_whisper_stt_debug);
#define GST_CAT_DEFAULT gst_whisper_stt_debug

#define GST_TYPE_WHISPER_STT (gst_whisper_stt_get_type())
#define GST_WHISPER_STT(obj) (G_TYPE_CHECK_INSTANCE_CAST((obj),GST_TYPE_WHISPER_STT,GstWhisperSTT))
#define GST_WHISPER_STT_CLASS(klass) (G_TYPE_CHECK_CLASS_CAST((klass),GST_TYPE_WHISPER_STT,GstWhisperSTTClass))

typedef struct _GstWhisperSTT GstWhisperSTT;
typedef struct _GstWhisperSTTClass GstWhisperSTTClass;

struct _GstWhisperSTT {
    GstBaseTransform parent;
    
    // Whisper
    struct whisper_context *ctx;
    
    // Properties
    gchar *model_path;
   
    gint n_threads;
    gint step_ms;
    gint length_ms;
    gfloat vad_threshold;
    gboolean use_vad;
    
    // Audio buffer for streaming
    std::vector<float> *audio_buffer;
    std::vector<float> *pcmf32_old;
    std::mutex *buffer_mutex;
    
    gint n_samples_step;
    gint n_samples_len;
    gint n_samples_keep;
    CommBackend *comm_backend;

    
    // State
    gboolean model_loaded;
    gint segment_count;
};

struct _GstWhisperSTTClass {
    GstBaseTransformClass parent_class;
};

enum {
    PROP_0,
    PROP_MODEL,
    PROP_THREADS,
    PROP_STEP_MS,
    PROP_LENGTH_MS,
    PROP_VAD_THRESHOLD,
    PROP_USE_VAD
};

static GstStaticPadTemplate sink_template = GST_STATIC_PAD_TEMPLATE(
    "sink",
    GST_PAD_SINK,
    GST_PAD_ALWAYS,
    GST_STATIC_CAPS(
        "audio/x-raw, "
        "format = (string) F32LE, "
        "channels = (int) 1, "
        "rate = (int) 16000, "
        "layout = (string) interleaved"
    )
);

static GstStaticPadTemplate src_template = GST_STATIC_PAD_TEMPLATE(
    "src",
    GST_PAD_SRC,
    GST_PAD_ALWAYS,
    GST_STATIC_CAPS("ANY")
);

#define gst_whisper_stt_parent_class parent_class
G_DEFINE_TYPE(GstWhisperSTT, gst_whisper_stt, GST_TYPE_BASE_TRANSFORM);

// Simple VAD
static gboolean simple_vad(const std::vector<float> &pcm, gfloat threshold) {
    if (pcm.empty()) return FALSE;
    
    float energy = 0.0f;
    for (float sample : pcm) {
        energy += sample * sample;
    }
    energy = sqrtf(energy / pcm.size());
    
    return energy > threshold;
}


// Initialize
static void gst_whisper_stt_init(GstWhisperSTT *self) {
    self->ctx = NULL;
    self->model_path = g_strdup("models/ggml-model-q8_0.bin");
    self->n_threads = 4;
    self->step_ms = 3000;
    self->length_ms = 10000;
    self->vad_threshold = 0.01f;
    self->use_vad = FALSE;
    self->model_loaded = FALSE;
    self->segment_count = 0;
    
    self->comm_backend = NULL;

    self->audio_buffer = new std::vector<float>();
    self->pcmf32_old = new std::vector<float>();
    self->buffer_mutex = new std::mutex();
    

}

// Properties
static void gst_whisper_stt_set_property(GObject *object, guint prop_id,
                                          const GValue *value, GParamSpec *pspec) {
    GstWhisperSTT *self = GST_WHISPER_STT(object);
    
    switch (prop_id) {
        case PROP_MODEL:
            g_free(self->model_path);
            self->model_path = g_value_dup_string(value);
            break;
        case PROP_THREADS:
            self->n_threads = g_value_get_int(value);
            break;
        case PROP_STEP_MS:
            self->step_ms = g_value_get_int(value);
            break;
        case PROP_LENGTH_MS:
            self->length_ms = g_value_get_int(value);
            break;
        case PROP_VAD_THRESHOLD:
            self->vad_threshold = g_value_get_float(value);
            break;
        case PROP_USE_VAD:
            self->use_vad = g_value_get_boolean(value);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
            break;
    }
}

static void gst_whisper_stt_get_property(GObject *object, guint prop_id,
                                          GValue *value, GParamSpec *pspec) {
    GstWhisperSTT *self = GST_WHISPER_STT(object);
    
    switch (prop_id) {
        case PROP_MODEL:
            g_value_set_string(value, self->model_path);
            break;
        case PROP_THREADS:
            g_value_set_int(value, self->n_threads);
            break;
        case PROP_STEP_MS:
            g_value_set_int(value, self->step_ms);
            break;
        case PROP_LENGTH_MS:
            g_value_set_int(value, self->length_ms);
            break;
        case PROP_VAD_THRESHOLD:
            g_value_set_float(value, self->vad_threshold);
            break;
        case PROP_USE_VAD:
            g_value_set_boolean(value, self->use_vad);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
            break;
    }
}

// Start: Load model
static gboolean gst_whisper_stt_start(GstBaseTransform *trans) {
    GstWhisperSTT *self = GST_WHISPER_STT(trans);
    
    GST_INFO_OBJECT(self, "Loading Whisper model: %s", self->model_path);
    
    struct whisper_context_params cparams = whisper_context_default_params();
    cparams.use_gpu = true;
    cparams.flash_attn = true;
    
    self->ctx = whisper_init_from_file_with_params(self->model_path, cparams);
    if (!self->ctx) {
        GST_ERROR_OBJECT(self, "Failed to load Whisper model");
        return FALSE;
    }
    
    // Calculate buffer sizes
    self->n_samples_step = (self->step_ms * 16000) / 1000;
    self->n_samples_len = (self->length_ms * 16000) / 1000;
    self->n_samples_keep = (200 * 16000) / 1000;  // Keep 200ms
    
    self->model_loaded = TRUE;
    GST_INFO_OBJECT(self, "Whisper model loaded (step=%dms, len=%dms)", 
                   self->step_ms, self->length_ms);
    self->comm_backend = create_comm_backend("whisperstt");
    if (self->comm_backend) {
        self->comm_backend->start();
    }
    
    return TRUE;
}

// Stop: Cleanup
static gboolean gst_whisper_stt_stop(GstBaseTransform *trans) {
    GstWhisperSTT *self = GST_WHISPER_STT(trans);
    
    if (self->ctx) {
        whisper_free(self->ctx);
        self->ctx = NULL;
    }
    
    self->audio_buffer->clear();
    self->pcmf32_old->clear();
    self->model_loaded = FALSE;
    
     if (self->comm_backend) {
        self->comm_backend->stop();
        delete self->comm_backend;
        self->comm_backend = NULL;
    }

    return TRUE;
}

// Process audio chunk with Whisper
static void process_whisper_chunk(GstWhisperSTT *self, const std::vector<float> &pcm) {
    if (pcm.empty() || !self->ctx) return;
    
    // Check VAD if enabled
    if (self->use_vad && !simple_vad(pcm, self->vad_threshold)) {
        return;
    }
    
    // Setup Whisper parameters
    struct whisper_full_params wparams = whisper_full_default_params(WHISPER_SAMPLING_GREEDY);
    wparams.print_progress = false;
    wparams.print_special = false;
    wparams.print_realtime = false;
    wparams.print_timestamps = true;
    wparams.single_segment = !self->use_vad;
    wparams.n_threads = self->n_threads;
    wparams.token_timestamps = true;
    
    // Run inference
    if (whisper_full(self->ctx, wparams, pcm.data(), pcm.size()) != 0) {
        GST_WARNING_OBJECT(self, "Whisper inference failed");
        return;
    }
    
    // Get results
    const int n_segments = whisper_full_n_segments(self->ctx);
    if (n_segments == 0) return;
    
    // Build JSON output
    GString *json = g_string_new("{\"segments\":[");
    
    for (int i = 0; i < n_segments; i++) {
        const char *text = whisper_full_get_segment_text(self->ctx, i);
        const int64_t t0 = whisper_full_get_segment_t0(self->ctx, i);
        const int64_t t1 = whisper_full_get_segment_t1(self->ctx, i);
        
        if (i > 0) g_string_append(json, ",");
        g_string_append_printf(json, 
            "{\"start\":%.2f,\"end\":%.2f,\"text\":\"%s\"}",
            t0 / 100.0, t1 / 100.0, text);
        
        GST_INFO_OBJECT(self, "[%.2f -> %.2f] %s", t0/100.0, t1/100.0, text);
    }
    
    g_string_append(json, "]}");
    
    if (self->comm_backend) {
        self->comm_backend->send(json->str);
    }
    // Post bus message
    GstStructure *s = gst_structure_new("whisper-result",
                                        "json", G_TYPE_STRING, json->str,
                                        "segment_count", G_TYPE_INT, n_segments,
                                        NULL);
    GstMessage *msg = gst_message_new_element(GST_OBJECT(self), s);
    gst_element_post_message(GST_ELEMENT(self), msg);
    
    g_string_free(json, TRUE);
    self->segment_count++;
}

// Transform: Process audio
static GstFlowReturn gst_whisper_stt_transform_ip(GstBaseTransform *trans, GstBuffer *buf) {
    GstWhisperSTT *self = GST_WHISPER_STT(trans);
    
    if (!self->model_loaded) return GST_FLOW_OK;
    
    GstMapInfo map;
    if (!gst_buffer_map(buf, &map, GST_MAP_READ)) {
        GST_ERROR_OBJECT(self, "Failed to map buffer");
        return GST_FLOW_ERROR;
    }
    
    // Convert to float samples
    const float *samples = (const float*)map.data;
    gsize n_samples = map.size / sizeof(float);
    
    self->buffer_mutex->lock();
    
    // Add new samples to buffer
    for (gsize i = 0; i < n_samples; i++) {
        self->audio_buffer->push_back(samples[i]);
    }
    
    // Check if we have enough samples to process
    if ((gint)self->audio_buffer->size() >= self->n_samples_step) {
        // Take samples for processing
        std::vector<float> process_buffer;
        
        gint n_samples_take = std::min((gint)self->pcmf32_old->size(), 
                                      std::max(0, self->n_samples_keep + self->n_samples_len - (gint)self->audio_buffer->size()));
        
        // Add old samples for context
        for (gint i = 0; i < n_samples_take; i++) {
            process_buffer.push_back((*self->pcmf32_old)[self->pcmf32_old->size() - n_samples_take + i]);
        }
        
        // Add new samples
        process_buffer.insert(process_buffer.end(), 
                            self->audio_buffer->begin(), 
                            self->audio_buffer->end());
        
        // Keep for next iteration
        *self->pcmf32_old = *self->audio_buffer;
        self->audio_buffer->clear();
        
        self->buffer_mutex->unlock();
        
        // Process the chunk
        process_whisper_chunk(self, process_buffer);
    } else {
        self->buffer_mutex->unlock();
    }
    
    gst_buffer_unmap(buf, &map);
    return GST_FLOW_OK;
}

// Finalize
static void gst_whisper_stt_finalize(GObject *object) {
    GstWhisperSTT *self = GST_WHISPER_STT(object);
    
    g_free(self->model_path);
    delete self->audio_buffer;
    delete self->pcmf32_old;
    delete self->buffer_mutex;
    
    G_OBJECT_CLASS(parent_class)->finalize(object);
}

// Class init
static void gst_whisper_stt_class_init(GstWhisperSTTClass *klass) {
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);
    GstBaseTransformClass *trans_class = GST_BASE_TRANSFORM_CLASS(klass);
    
    gobject_class->set_property = gst_whisper_stt_set_property;
    gobject_class->get_property = gst_whisper_stt_get_property;
    gobject_class->finalize = gst_whisper_stt_finalize;
    
    g_object_class_install_property(gobject_class, PROP_MODEL,
        g_param_spec_string("model", "Model Path",
                           "Path to Whisper GGML model",
                           "models/ggml-model-q8_0.bin",
                           (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS)));
    

    
    g_object_class_install_property(gobject_class, PROP_THREADS,
        g_param_spec_int("threads", "Threads",
                        "Number of threads for inference",
                        1, 16, 4,
                        (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS)));
    
    g_object_class_install_property(gobject_class, PROP_STEP_MS,
        g_param_spec_int("step-ms", "Step MS",
                        "Audio step size in milliseconds",
                        500, 10000, 3000,
                        (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS)));
    
    g_object_class_install_property(gobject_class, PROP_LENGTH_MS,
        g_param_spec_int("length-ms", "Length MS",
                        "Audio buffer length in milliseconds",
                        1000, 30000, 10000,
                        (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS)));
    
    g_object_class_install_property(gobject_class, PROP_VAD_THRESHOLD,
        g_param_spec_float("vad-threshold", "VAD Threshold",
                          "Voice activity detection threshold",
                          0.0f, 1.0f, 0.01f,
                          (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS)));
    
    g_object_class_install_property(gobject_class, PROP_USE_VAD,
        g_param_spec_boolean("use-vad", "Use VAD",
                            "Enable voice activity detection",
                            FALSE,
                            (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS)));
    
    gst_element_class_set_static_metadata(element_class,
        "Whisper Speech-to-Text",
        "Audio/Filter",
        "Speech recognition using Whisper.cpp ",
        "Your Name <your@email.com>");
    
    gst_element_class_add_static_pad_template(element_class, &sink_template);
    gst_element_class_add_static_pad_template(element_class, &src_template);
    
    trans_class->start = GST_DEBUG_FUNCPTR(gst_whisper_stt_start);
    trans_class->stop = GST_DEBUG_FUNCPTR(gst_whisper_stt_stop);
    trans_class->transform_ip = GST_DEBUG_FUNCPTR(gst_whisper_stt_transform_ip);
    trans_class->passthrough_on_same_caps = TRUE;
}

// Plugin init
static gboolean plugin_init(GstPlugin *plugin) {
    GST_DEBUG_CATEGORY_INIT(gst_whisper_stt_debug, "whisperstt", 0,
                           "Whisper Speech Recognition");
    
    return gst_element_register(plugin, "whisperstt", GST_RANK_NONE,
                               GST_TYPE_WHISPER_STT);
}

#ifndef PACKAGE
#define PACKAGE "whisperstt"
#endif

GST_PLUGIN_DEFINE(
    GST_VERSION_MAJOR,
    GST_VERSION_MINOR,
    whisperstt,
    "Whisper.cpp speech-to-text plugin ",
    plugin_init,
    "1.0.0",
    "LGPL",
    PACKAGE,
    "http://your-domain.com"
)