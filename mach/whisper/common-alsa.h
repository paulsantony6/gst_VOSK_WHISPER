// ALSA-based audio capture for embedded systems
// Replacement for common-sdl.h

#pragma once

#include <alsa/asoundlib.h>
#include <thread>
#include <vector>
#include <mutex>
#include <atomic>
#include <cstring>

// Simple audio capture class using ALSA
class audio_async {
public:
    audio_async(int len_ms) : m_len_ms(len_ms) {}

    ~audio_async() {
        if (m_running) {
            m_running = false;
            if (m_worker.joinable()) {
                m_worker.join();
            }
        }
        if (m_pcm_handle) {
            snd_pcm_close(m_pcm_handle);
        }
    }

    bool init(int capture_id, int sample_rate) {
        const char* device = capture_id >= 0 ? 
            (std::string("hw:") + std::to_string(capture_id) + ",0").c_str() : 
            "default";
        
        int err;
        
        // Open PCM device for capture
        if ((err = snd_pcm_open(&m_pcm_handle, device, SND_PCM_STREAM_CAPTURE, 0)) < 0) {
            fprintf(stderr, "Cannot open audio device %s (%s)\n", device, snd_strerror(err));
            return false;
        }

        // Allocate hardware parameters object
        snd_pcm_hw_params_t* hw_params;
        snd_pcm_hw_params_alloca(&hw_params);
        snd_pcm_hw_params_any(m_pcm_handle, hw_params);

        // Set parameters
        snd_pcm_hw_params_set_access(m_pcm_handle, hw_params, SND_PCM_ACCESS_RW_INTERLEAVED);
        snd_pcm_hw_params_set_format(m_pcm_handle, hw_params, SND_PCM_FORMAT_S16_LE);
        snd_pcm_hw_params_set_channels(m_pcm_handle, hw_params, 1);
        
        unsigned int rate = sample_rate;
        snd_pcm_hw_params_set_rate_near(m_pcm_handle, hw_params, &rate, 0);

        // Set period size (buffer size)
        snd_pcm_uframes_t period_size = 1024;
        snd_pcm_hw_params_set_period_size_near(m_pcm_handle, hw_params, &period_size, 0);

        // Apply parameters
        if ((err = snd_pcm_hw_params(m_pcm_handle, hw_params)) < 0) {
            fprintf(stderr, "Cannot set hw parameters (%s)\n", snd_strerror(err));
            return false;
        }

        // Prepare device
        if ((err = snd_pcm_prepare(m_pcm_handle)) < 0) {
            fprintf(stderr, "Cannot prepare audio interface (%s)\n", snd_strerror(err));
            return false;
        }

        m_sample_rate = rate;
        fprintf(stderr, "ALSA: Initialized capture on %s at %d Hz\n", device, rate);
        return true;
    }

    void resume() {
        if (m_running) return;
        
        m_running = true;
        m_worker = std::thread([this]() { this->worker_thread(); });
    }

    void pause() {
        m_running = false;
        if (m_worker.joinable()) {
            m_worker.join();
        }
    }

    void get(int ms, std::vector<float>& audio) {
        std::lock_guard<std::mutex> lock(m_mutex);
        
        if (ms <= 0) {
            audio = m_audio;
            return;
        }

        int n_samples = (m_sample_rate * ms) / 1000;
        if (n_samples > (int)m_audio.size()) {
            n_samples = m_audio.size();
        }

        audio.resize(n_samples);
        std::copy(m_audio.end() - n_samples, m_audio.end(), audio.begin());
    }

    void clear() {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_audio.clear();
    }

private:
    void worker_thread() {
        const int buffer_size = 1024;
        std::vector<int16_t> buffer(buffer_size);
        std::vector<float> audio_buffer;
        
        const int max_audio_sec = 30;
        const int max_audio_samples = m_sample_rate * max_audio_sec;

        while (m_running) {
            // Read from ALSA
            int frames = snd_pcm_readi(m_pcm_handle, buffer.data(), buffer_size);
            
            if (frames < 0) {
                frames = snd_pcm_recover(m_pcm_handle, frames, 0);
                if (frames < 0) {
                    fprintf(stderr, "ALSA read error: %s\n", snd_strerror(frames));
                    break;
                }
                continue;
            }

            if (frames > 0 && frames <= buffer_size) {
                // Convert int16 to float [-1, 1]
                audio_buffer.resize(frames);
                for (int i = 0; i < frames; i++) {
                    audio_buffer[i] = (float)buffer[i] / 32768.0f;
                }

                // Append to main buffer
                {
                    std::lock_guard<std::mutex> lock(m_mutex);
                    m_audio.insert(m_audio.end(), audio_buffer.begin(), audio_buffer.end());
                    
                    // Keep only last max_audio_sec seconds
                    if ((int)m_audio.size() > max_audio_samples) {
                        m_audio.erase(m_audio.begin(), m_audio.end() - max_audio_samples);
                    }
                }
            }
        }
    }

    snd_pcm_t* m_pcm_handle = nullptr;
    int m_len_ms;
    int m_sample_rate = 16000;
    std::atomic<bool> m_running{false};
    std::thread m_worker;
    std::mutex m_mutex;
    std::vector<float> m_audio;
};

// SDL poll events replacement - just check for Ctrl+C
static bool sdl_poll_events() {
    return true;  // In embedded systems, handle termination via signals
}