/*
 * MQTT Communication Backend - FIXED VERSION
 * Supports configurable broker IP/port from meson build options
 */

#include "comm.h"
#include <mosquitto.h>
#include <string>
#include <atomic>

// These will be defined by meson build system from meson_options.txt
#ifndef MQTT_BROKER
#define MQTT_BROKER "localhost"
#endif

#ifndef MQTT_PORT
#define MQTT_PORT 1883
#endif

class MqttBackend : public CommBackend {
private:
    struct mosquitto *mosq;
    std::string broker;
    gint port;
    std::string topic;
    std::atomic<bool> running;
    std::atomic<bool> connected;
    
    // Callback for connection status
    static void on_connect(struct mosquitto *mosq, void *obj, int rc) {
        MqttBackend *self = (MqttBackend*)obj;
        if (rc == 0) {
            self->connected = true;
            g_info("[MQTT] Successfully connected to %s:%d, topic=%s", 
                   self->broker.c_str(), self->port, self->topic.c_str());
        } else {
            self->connected = false;
            g_error("[MQTT] Connection failed: %s", mosquitto_strerror(rc));
        }
    }
    
    // Callback for disconnection
    static void on_disconnect(struct mosquitto *mosq, void *obj, int rc) {
        MqttBackend *self = (MqttBackend*)obj;
        self->connected = false;
        if (rc != 0) {
            g_warning("[MQTT] Unexpected disconnection: %s", mosquitto_strerror(rc));
        }
    }
    
    // Callback for publish status
    static void on_publish(struct mosquitto *mosq, void *obj, int mid) {
        g_debug("[MQTT] Message %d published successfully", mid);
    }
    
public:
    MqttBackend(const char *mqtt_broker, gint mqtt_port, const char *plugin_name)
        : mosq(NULL), broker(mqtt_broker), port(mqtt_port), 
          running(false), connected(false) {
        // Set topic immediately in constructor
        topic = std::string("gstreamer/stt/") + plugin_name;
        g_info("[MQTT] Initializing with broker=%s, port=%d, topic=%s", 
               mqtt_broker, mqtt_port, topic.c_str());
    }
    
    ~MqttBackend() { 
        stop(); 
    }
    
    gboolean start() override {
        if (topic.empty()) {
            g_error("[MQTT] Cannot start - topic not set!");
            return FALSE;
        }
        
        mosquitto_lib_init();
        
        mosq = mosquitto_new(NULL, true, this);
        if (!mosq) {
            g_error("[MQTT] Failed to create mosquitto instance");
            return FALSE;
        }
        
        // Set callbacks
        mosquitto_connect_callback_set(mosq, on_connect);
        mosquitto_disconnect_callback_set(mosq, on_disconnect);
        mosquitto_publish_callback_set(mosq, on_publish);
        
        g_info("[MQTT] Connecting to broker %s:%d...", broker.c_str(), port);
        
        int rc = mosquitto_connect(mosq, broker.c_str(), port, 60);
        if (rc != MOSQ_ERR_SUCCESS) {
            g_error("[MQTT] Failed to connect to %s:%d - %s", 
                   broker.c_str(), port, mosquitto_strerror(rc));
            mosquitto_destroy(mosq);
            mosq = NULL;
            return FALSE;
        }
        
        rc = mosquitto_loop_start(mosq);
        if (rc != MOSQ_ERR_SUCCESS) {
            g_error("[MQTT] Failed to start loop: %s", mosquitto_strerror(rc));
            mosquitto_destroy(mosq);
            mosq = NULL;
            return FALSE;
        }
        
        running = true;
        
        // Wait a bit for connection to establish (max 2 seconds)
        for (int i = 0; i < 20 && !connected; i++) {
            g_usleep(100000); // 100ms
        }
        
        if (!connected) {
            g_warning("[MQTT] Started but not connected yet to %s:%d", 
                     broker.c_str(), port);
        }
        
        g_info("[MQTT] Backend started - broker=%s:%d, topic=%s", 
               broker.c_str(), port, topic.c_str());
        return TRUE;
    }
    
    void stop() override {
        if (!running) return;
        
        running = false;
        connected = false;
        
        if (mosq) {
            mosquitto_loop_stop(mosq, false);
            mosquitto_disconnect(mosq);
            mosquitto_destroy(mosq);
            mosq = NULL;
        }
        
        mosquitto_lib_cleanup();
        g_info("[MQTT] Disconnected");
    }
    
    void send(const char *message) override {
        if (!running || !mosq) {
            g_warning("[MQTT] Cannot send - backend not running");
            return;
        }
        
        if (!connected) {
            g_warning("[MQTT] Cannot send - not connected to broker");
            return;
        }
        
        if (topic.empty()) {
            g_warning("[MQTT] Cannot send - topic not set");
            return;
        }
        
        int rc = mosquitto_publish(mosq, NULL, topic.c_str(), 
                                  strlen(message), message, 0, false);
        if (rc != MOSQ_ERR_SUCCESS) {
            g_warning("[MQTT] Publish failed to topic '%s': %s", 
                     topic.c_str(), mosquitto_strerror(rc));
        } else {
            g_debug("[MQTT] Published to %s: %s", topic.c_str(), message);
        }
    }
    
    gboolean is_running() const override {
        return running;
    }
};

#ifdef COMM_BACKEND_MQTT
CommBackend* create_comm_backend(const char *plugin_name) {
    // Use meson build options for broker and port
    const char *broker = MQTT_BROKER;
    gint port = MQTT_PORT;
    
    g_info("[COMM] Creating MQTT backend for %s (broker=%s:%d)", 
           plugin_name, broker, port);
    
    // Pass plugin_name to constructor so topic is set immediately
    MqttBackend *backend = new MqttBackend(broker, port, plugin_name);
    return backend;
}
#endif