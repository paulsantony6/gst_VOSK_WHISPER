/*
 * GStreamer Vosk STT Plugin with Configurable Communication Backend
 */

#include <gst/gst.h>
#include <gst/base/gstbasetransform.h>
#include <vosk_api.h>
#include <string.h>

// Communication backend
#include "../../com/comm.h"

GST_DEBUG_CATEGORY_STATIC(gst_vosk_stt_debug);
#define GST_CAT_DEFAULT gst_vosk_stt_debug

#define GST_TYPE_VOSK_STT (gst_vosk_stt_get_type())
#define GST_VOSK_STT(obj) (G_TYPE_CHECK_INSTANCE_CAST((obj),GST_TYPE_VOSK_STT,GstVoskSTT))
#define GST_VOSK_STT_CLASS(klass) (G_TYPE_CHECK_CLASS_CAST((klass),GST_TYPE_VOSK_STT,GstVoskSTTClass))

typedef struct _GstVoskSTT GstVoskSTT;
typedef struct _GstVoskSTTClass GstVoskSTTClass;

struct _GstVoskSTT {
    GstBaseTransform parent;
    
    // Vosk
    VoskModel *model;
    VoskRecognizer *recognizer;
    
    // Properties
    gchar *model_path;
    gboolean send_partials;
    
    // Communication backend
    CommBackend *comm_backend;
    
    // State
    gboolean model_loaded;
};

struct _GstVoskSTTClass {
    GstBaseTransformClass parent_class;
};

enum {
    PROP_0,
    PROP_MODEL,
    PROP_PARTIALS
};

static GstStaticPadTemplate sink_template = GST_STATIC_PAD_TEMPLATE(
    "sink",
    GST_PAD_SINK,
    GST_PAD_ALWAYS,
    GST_STATIC_CAPS(
        "audio/x-raw, "
        "format = (string) S16LE, "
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

#define gst_vosk_stt_parent_class parent_class
G_DEFINE_TYPE(GstVoskSTT, gst_vosk_stt, GST_TYPE_BASE_TRANSFORM);

// Extract text from JSON
static gchar* extract_json_text(const gchar *json, const gchar *key) {
    gchar search[64];
    g_snprintf(search, sizeof(search), "\"%s\"", key);
    const gchar *pos = strstr(json, search);
    if (!pos) return NULL;
    
    pos = strchr(pos, ':');
    if (!pos) return NULL;
    
    pos = strchr(pos, '\"');
    if (!pos) return NULL;
    pos++;
    
    const gchar *end = strchr(pos, '\"');
    if (!end) return NULL;
    
    return g_strndup(pos, end - pos);
}

// Initialize
static void gst_vosk_stt_init(GstVoskSTT *self) {
    self->model = NULL;
    self->recognizer = NULL;
    self->model_path = g_strdup("models/vosk_model");
    self->send_partials = TRUE;
    self->model_loaded = FALSE;
    self->comm_backend = NULL;
    
    vosk_set_log_level(-1);
}

// Properties
static void gst_vosk_stt_set_property(GObject *object, guint prop_id,
                                       const GValue *value, GParamSpec *pspec) {
    GstVoskSTT *self = GST_VOSK_STT(object);
    
    switch (prop_id) {
        case PROP_MODEL:
            g_free(self->model_path);
            self->model_path = g_value_dup_string(value);
            break;
        case PROP_PARTIALS:
            self->send_partials = g_value_get_boolean(value);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
            break;
    }
}

static void gst_vosk_stt_get_property(GObject *object, guint prop_id,
                                       GValue *value, GParamSpec *pspec) {
    GstVoskSTT *self = GST_VOSK_STT(object);
    
    switch (prop_id) {
        case PROP_MODEL:
            g_value_set_string(value, self->model_path);
            break;
        case PROP_PARTIALS:
            g_value_set_boolean(value, self->send_partials);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
            break;
    }
}

// Start: Load model and start communication
static gboolean gst_vosk_stt_start(GstBaseTransform *trans) {
    GstVoskSTT *self = GST_VOSK_STT(trans);
    
    GST_INFO_OBJECT(self, "Loading Vosk model: %s", self->model_path);
    self->model = vosk_model_new(self->model_path);
    if (!self->model) {
        GST_ERROR_OBJECT(self, "Failed to load model");
        return FALSE;
    }
    
    self->recognizer = vosk_recognizer_new(self->model, 16000.0);
    if (!self->recognizer) {
        GST_ERROR_OBJECT(self, "Failed to create recognizer");
        vosk_model_free(self->model);
        self->model = NULL;
        return FALSE;
    }
    
    self->model_loaded = TRUE;
    GST_INFO_OBJECT(self, "Vosk model loaded");
    
    // Start communication backend
    self->comm_backend = create_comm_backend("voskstt");
    if (self->comm_backend) {
        self->comm_backend->start();
    }
    
    return TRUE;
}

// Stop: Cleanup
static gboolean gst_vosk_stt_stop(GstBaseTransform *trans) {
    GstVoskSTT *self = GST_VOSK_STT(trans);
    
    // Stop communication
    if (self->comm_backend) {
        self->comm_backend->stop();
        delete self->comm_backend;
        self->comm_backend = NULL;
    }
    
    if (self->recognizer) {
        vosk_recognizer_free(self->recognizer);
        self->recognizer = NULL;
    }
    
    if (self->model) {
        vosk_model_free(self->model);
        self->model = NULL;
    }
    
    self->model_loaded = FALSE;
    return TRUE;
}

// Transform: Process audio
static GstFlowReturn gst_vosk_stt_transform_ip(GstBaseTransform *trans, GstBuffer *buf) {
    GstVoskSTT *self = GST_VOSK_STT(trans);
    
    if (!self->model_loaded) return GST_FLOW_OK;
    
    GstMapInfo map;
    if (!gst_buffer_map(buf, &map, GST_MAP_READ)) {
        GST_ERROR_OBJECT(self, "Failed to map buffer");
        return GST_FLOW_ERROR;
    }
    
    int final = vosk_recognizer_accept_waveform(self->recognizer,
                                                 (const char*)map.data,
                                                 map.size);
    
    if (final) {
        const char *result_json = vosk_recognizer_result(self->recognizer);
        gchar *text = extract_json_text(result_json, "text");
        
        if (text && strlen(text) > 0) {
            GST_INFO_OBJECT(self, "FINAL: %s", text);
            
            // Send to communication backend
            if (self->comm_backend) {
                self->comm_backend->send(result_json);
            }
            
            // Post bus message
            GstStructure *s = gst_structure_new("vosk-final",
                                                "text", G_TYPE_STRING, text,
                                                "json", G_TYPE_STRING, result_json,
                                                NULL);
            GstMessage *msg = gst_message_new_element(GST_OBJECT(self), s);
            gst_element_post_message(GST_ELEMENT(self), msg);
            
            g_free(text);
        }
    } else if (self->send_partials) {
        const char *partial_json = vosk_recognizer_partial_result(self->recognizer);
        gchar *partial_text = extract_json_text(partial_json, "partial");
        
        if (partial_text && strlen(partial_text) > 0) {
            // Send partials to communication backend
            if (self->comm_backend) {
                self->comm_backend->send(partial_json);
            }
            
            g_free(partial_text);
        }
    }
    
    gst_buffer_unmap(buf, &map);
    return GST_FLOW_OK;
}

// Finalize
static void gst_vosk_stt_finalize(GObject *object) {
    GstVoskSTT *self = GST_VOSK_STT(object);
    
    g_free(self->model_path);
    
    G_OBJECT_CLASS(parent_class)->finalize(object);
}

// Class init
static void gst_vosk_stt_class_init(GstVoskSTTClass *klass) {
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);
    GstBaseTransformClass *trans_class = GST_BASE_TRANSFORM_CLASS(klass);
    
    gobject_class->set_property = gst_vosk_stt_set_property;
    gobject_class->get_property = gst_vosk_stt_get_property;
    gobject_class->finalize = gst_vosk_stt_finalize;
    
    g_object_class_install_property(gobject_class, PROP_MODEL,
        g_param_spec_string("model", "Model Path",
                           "Path to Vosk model directory",
                           "models/vosk_model",
                           (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS)));
    
    g_object_class_install_property(gobject_class, PROP_PARTIALS,
        g_param_spec_boolean("partials", "Send Partials",
                            "Send partial recognition results",
                            TRUE,
                            (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS)));
    
    gst_element_class_set_static_metadata(element_class,
        "Vosk Speech-to-Text",
        "Audio/Filter",
        "Speech recognition using Vosk with configurable output",
        "STT Plugin Developer");
    
    gst_element_class_add_static_pad_template(element_class, &sink_template);
    gst_element_class_add_static_pad_template(element_class, &src_template);
    
    trans_class->start = GST_DEBUG_FUNCPTR(gst_vosk_stt_start);
    trans_class->stop = GST_DEBUG_FUNCPTR(gst_vosk_stt_stop);
    trans_class->transform_ip = GST_DEBUG_FUNCPTR(gst_vosk_stt_transform_ip);
    trans_class->passthrough_on_same_caps = TRUE;
}

// Plugin init
static gboolean plugin_init(GstPlugin *plugin) {
    GST_DEBUG_CATEGORY_INIT(gst_vosk_stt_debug, "voskstt", 0,
                           "Vosk Speech Recognition");
    
    return gst_element_register(plugin, "voskstt", GST_RANK_NONE,
                               GST_TYPE_VOSK_STT);
}

#ifndef PACKAGE
#define PACKAGE "voskstt"
#endif

GST_PLUGIN_DEFINE(
    GST_VERSION_MAJOR,
    GST_VERSION_MINOR,
    voskstt,
    "Vosk speech-to-text plugin",
    plugin_init,
    "1.0.0",
    "LGPL",
    PACKAGE,
    "https://github.com/alphacep/vosk-api"
)