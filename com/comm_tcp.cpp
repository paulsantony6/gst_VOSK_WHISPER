/*
 * TCP JSON Communication Backend
 */

#include "comm.h"
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <vector>
#include <mutex>
#include <thread>
#include <cstring>

class TcpBackend : public CommBackend {
private:
    gint server_fd;
    gint port;
    gboolean running;
    std::vector<int> clients;
    std::mutex clients_mutex;
    GThread *accept_thread;
    gboolean accept_running;
    
    static gpointer accept_thread_func(gpointer data) {
        TcpBackend *self = (TcpBackend*)data;
        
        while (self->accept_running) {
            struct sockaddr_in client_addr;
            socklen_t client_len = sizeof(client_addr);
            
            int client_fd = accept(self->server_fd, (struct sockaddr*)&client_addr, &client_len);
            if (client_fd < 0) {
                if (self->accept_running) {
                    g_warning("[TCP] Accept failed");
                }
                continue;
            }
            
            g_info("[TCP] Client connected: %s:%d",
                   inet_ntoa(client_addr.sin_addr),
                   ntohs(client_addr.sin_port));
            
            self->clients_mutex.lock();
            self->clients.push_back(client_fd);
            self->clients_mutex.unlock();
        }
        return NULL;
    }
    
public:
    TcpBackend(gint tcp_port = 9999) : server_fd(-1), port(tcp_port), 
                                       running(FALSE), accept_thread(NULL), 
                                       accept_running(FALSE) {}
    
    ~TcpBackend() { stop(); }
    
    gboolean start() override {
        if (port <= 0) return TRUE;
        
        server_fd = socket(AF_INET, SOCK_STREAM, 0);
        if (server_fd < 0) {
            g_error("[TCP] Failed to create socket");
            return FALSE;
        }
        
        int opt = 1;
        setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
        
        struct sockaddr_in server_addr;
        memset(&server_addr, 0, sizeof(server_addr));
        server_addr.sin_family = AF_INET;
        server_addr.sin_addr.s_addr = INADDR_ANY;
        server_addr.sin_port = htons(port);
        
        if (bind(server_fd, (struct sockaddr*)&server_addr, sizeof(server_addr)) < 0) {
            g_error("[TCP] Failed to bind to port %d", port);
            close(server_fd);
            return FALSE;
        }
        
        if (listen(server_fd, 5) < 0) {
            g_error("[TCP] Failed to listen on port %d", port);
            close(server_fd);
            return FALSE;
        }
        
        running = TRUE;
        g_info("[TCP] Server started on port %d", port);
        
        accept_running = TRUE;
        accept_thread = g_thread_new("tcp-accept", accept_thread_func, this);
        return TRUE;
    }
    
    void stop() override {
        if (!running) return;
        
        accept_running = FALSE;
        
        if (server_fd >= 0) {
            shutdown(server_fd, SHUT_RDWR);
            close(server_fd);
            server_fd = -1;
        }
        
        if (accept_thread) {
            g_thread_join(accept_thread);
            accept_thread = NULL;
        }
        
        clients_mutex.lock();
        for (int fd : clients) {
            close(fd);
        }
        clients.clear();
        clients_mutex.unlock();
        
        running = FALSE;
    }
    
    void send(const char *message) override {
        if (!running) return;
        
        std::string msg = std::string(message) + "\n";
        
        clients_mutex.lock();
        auto it = clients.begin();
        while (it != clients.end()) {
            ssize_t sent = ::send(*it, msg.c_str(), msg.length(), MSG_NOSIGNAL);
            if (sent < 0) {
                g_debug("[TCP] Client disconnected (fd: %d)", *it);
                close(*it);
                it = clients.erase(it);
            } else {
                ++it;
            }
        }
        clients_mutex.unlock();
    }
    
    gboolean is_running() const override {
        return running;
    }
};

#ifdef COMM_BACKEND_TCP
CommBackend* create_comm_backend(const char *plugin_name) {
    g_info("[COMM] Using TCP backend for %s", plugin_name);
    return new TcpBackend();
}
#endif