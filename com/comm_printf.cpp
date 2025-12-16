/*
 * Printf (Console) Communication Backend
 */

#include "comm.h"
#include <stdio.h>
#include <string>

class PrintfBackend : public CommBackend {
private:
    gboolean running;
    std::string plugin_name;
    
public:
    PrintfBackend(const char *name = "STT") : running(FALSE), plugin_name(name) {}
    
    ~PrintfBackend() { stop(); }
    
    gboolean start() override {
        running = TRUE;
        g_info("[PRINTF] Console output enabled for %s", plugin_name.c_str());
        printf("\n========================================\n");
        printf("[%s] Output Mode: CONSOLE\n", plugin_name.c_str());
        printf("========================================\n\n");
        return TRUE;
    }
    
    void stop() override {
        if (!running) return;
        
        printf("\n========================================\n");
        printf("[%s] Console output stopped\n", plugin_name.c_str());
        printf("========================================\n\n");
        
        running = FALSE;
    }
    
    void send(const char *message) override {
        if (!running) return;
        
        printf("[%s] %s\n", plugin_name.c_str(), message);
        fflush(stdout);
    }
    
    gboolean is_running() const override {
        return running;
    }
};

#ifdef COMM_BACKEND_PRINTF
CommBackend* create_comm_backend(const char *plugin_name) {
    g_info("[COMM] Using Printf backend for %s", plugin_name);
    return new PrintfBackend(plugin_name);
}
#endif