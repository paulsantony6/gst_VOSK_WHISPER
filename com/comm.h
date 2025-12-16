/*
 * Common Communication Interface
 */

#ifndef COMM_H
#define COMM_H

#include <glib.h>

class CommBackend {
public:
    virtual ~CommBackend() {}
    virtual gboolean start() = 0;
    virtual void stop() = 0;
    virtual void send(const char *message) = 0;
    virtual gboolean is_running() const = 0;
};

CommBackend* create_comm_backend(const char *plugin_name);

#endif
