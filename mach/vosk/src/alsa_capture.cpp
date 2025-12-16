#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include <iostream>
#include <vector>
#include <sstream>
#include <cstring>
#include <limits>
#include <chrono>
#include <iomanip>
#include <memory>
#include <string>
#include <stdexcept>
#include <cstdio>
#include <cstdarg>
#include <cmath>
#include <arpa/inet.h>
#include <unistd.h>
#include <string>
#include <alsa/asoundlib.h>
#include <getopt.h>
#include <math.h>
#include <csignal>
#if __cplusplus < 201703L
#include <memory>
#endif

#include "onnxruntime_cxx_api.h"
#include "wav.h"
#include <mutex>
#include <atomic>
#include <fstream>
#include <queue>
#include <condition_variable>
#include <algorithm>

#include "JsonEventServer.h"

volatile sig_atomic_t keep_recording = 1;

static JsonEventServer *g_server = nullptr;
static JsonEventServer *v_server = nullptr;

static std::atomic<bool> keep_running{ true };
static void getEnvVar(const char *field, const char *default_val, char *out, int len);

void signal_handler(int signal)
{
    if (signal == SIGINT) {
        std::cout << "\nCtrl+C detected. Stopping recording..." << std::endl;
        keep_recording = 0;
    }
    if (g_server) {
        g_server->stop();
    }
    if (v_server) {
        v_server->stop();
    }
}

std::queue<std::vector<float> > audio_queue;
std::mutex audio_queue_mutex;
std::condition_variable audio_queue_cv;

class CircularAudioBuffer {
public:
    CircularAudioBuffer(size_t max_samples)
        : buffer(max_samples, 0.0f)
        , capacity(max_samples)
        , head(0)
        , size_(0)
    {
    }

    void push(const std::vector<float> &chunk)
    {
        for (float sample : chunk) {
            buffer[head] = sample;
            head = (head + 1) % capacity;
            if (size_ < capacity) {
                ++size_;
            } else {
                tail = (tail + 1) % capacity;
            }
        }
    }

    std::vector<float> get_latest(size_t num_samples) const
    {
        num_samples = std::min(num_samples, size_);
        std::vector<float> out(num_samples);
        size_t start = (head + capacity - num_samples) % capacity;
        for (size_t i = 0; i < num_samples; ++i)
            out[i] = buffer[(start + i) % capacity];
        return out;
    }

    void discard_latest(size_t num_samples)
    {
        num_samples = std::min(num_samples, size_);
        size_ -= num_samples;
        head = (head + capacity - num_samples) % capacity;
    }

    size_t size() const
    {
        return size_;
    }

private:
    std::vector<float> buffer;
    size_t capacity;
    size_t head;
    size_t tail = 0;
    size_t size_;
};

class timestamp_t {
public:
    int start;
    int end;

    timestamp_t(int start = -1, int end = -1)
        : start(start)
        , end(end)
    {
    }

    timestamp_t &operator=(const timestamp_t &a)
    {
        start = a.start;
        end = a.end;
        return *this;
    }

    bool operator==(const timestamp_t &a) const
    {
        return (start == a.start && end == a.end);
    }

    std::string c_str() const
    {
        return format("{start:%08d, end:%08d}", start, end);
    }

private:
    std::string format(const char *fmt, ...) const
    {
        char buf[256];
        va_list args;
        va_start(args, fmt);
        const auto r = std::vsnprintf(buf, sizeof(buf), fmt, args);
        va_end(args);
        if (r < 0)
            return {};
        const size_t len = r;
        if (len < sizeof(buf))
            return std::string(buf, len);
#if __cplusplus >= 201703L
        std::string s(len, '\0');
        va_start(args, fmt);
        std::vsnprintf(s.data(), len + 1, fmt, args);
        va_end(args);
        return s;
#else
        auto vbuf = std::unique_ptr<char[]>(new char[len + 1]);
        va_start(args, fmt);
        std::vsnprintf(vbuf.get(), len + 1, fmt, args);
        va_end(args);
        return std::string(vbuf.get(), len);
#endif
    }
};

void push_audio_to_queue(const std::vector<float> &segment)
{
    std::lock_guard<std::mutex> lock(audio_queue_mutex);
    audio_queue.push(segment);
    audio_queue_cv.notify_one();
}

class VadIterator {
private:
    Ort::Env env;
    Ort::SessionOptions session_options;
    std::shared_ptr<Ort::Session> session = nullptr;
    Ort::AllocatorWithDefaultOptions allocator;
    Ort::MemoryInfo memory_info =
        Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeCPU);

    const int context_samples = 64;
    std::vector<float> _context;

    int window_size_samples;
    int effective_window_size;
    int sr_per_ms;

    bool word_gate_enable = 1;
    int speech_start_timeout = 3;
    int speech_end_timeout = 3;

    std::vector<Ort::Value> ort_inputs;
    std::vector<const char *> input_node_names = { "input", "state", "sr" };
    std::vector<float> input;
    unsigned int size_state = 2 * 1 * 128;
    std::vector<float> _state;
    std::vector<int64_t> sr;
    int64_t input_node_dims[2] = {};
    const int64_t state_node_dims[3] = { 2, 1, 128 };
    const int64_t sr_node_dims[1] = { 1 };
    std::vector<Ort::Value> ort_outputs;
    std::vector<const char *> output_node_names = { "output", "stateN" };

    int sample_rate;
    float threshold;
    int min_silence_samples;
    int min_silence_samples_at_max_speech;
    int min_speech_samples;
    float max_speech_samples;
    int speech_pad_samples;
    size_t samples_since_last_write = 0;
    size_t segment_interval_samples = 2 * 16000;
    unsigned int segment_index = 0;
    unsigned int speech_accumulated_samples = 0;

public:
    int audio_length_samples;
    float speech_prob;
    bool triggered = false;
    int temp_end = 0;
    int current_sample = 0;
    int prev_end;
    int next_start = 0;
    std::vector<timestamp_t> speeches;
    timestamp_t current_speech;
    CircularAudioBuffer audio_buffer;

    void init_onnx_model(const std::string &model_path)
    {
        init_engine_threads(1, 1);
        session = std::make_shared<Ort::Session>(
            env, model_path.c_str(), session_options);
    }

    void init_engine_threads(int inter_threads, int intra_threads)
    {
        session_options.SetIntraOpNumThreads(intra_threads);
        session_options.SetInterOpNumThreads(inter_threads);
        session_options.SetGraphOptimizationLevel(
            GraphOptimizationLevel::ORT_ENABLE_ALL);
    }

    void reset_states()
    {
        std::memset(_state.data(), 0, _state.size() * sizeof(float));
        triggered = false;
        temp_end = 0;
        current_sample = 0;
        prev_end = next_start = 0;
        speeches.clear();
        current_speech = timestamp_t();
        std::fill(_context.begin(), _context.end(), 0.0f);
    }

    void set_speech_timeout(int start_timeout_ms, int end_timeout_ms)
    {
        speech_start_timeout = start_timeout_ms;
        speech_end_timeout = end_timeout_ms;
    }

    void set_speech_threshold(float new_threshold)
    {
        threshold = 1 + std::log10(new_threshold) / std::exp(1.0f);
        std::cout << "Speech threshold set to: " << threshold << std::endl;
    }

    void set_word_gate_enable(bool enable)
    {
        word_gate_enable = enable;
    }

public:
    void predict(const std::vector<float> &data_chunk)
    {
        audio_buffer.push(data_chunk);

        std::vector<float> new_data(effective_window_size, 0.0f);
        std::copy(_context.begin(), _context.end(), new_data.begin());
        std::copy(data_chunk.begin(), data_chunk.end(),
              new_data.begin() + context_samples);
        input = new_data;

        Ort::Value input_ort = Ort::Value::CreateTensor<float>(
            memory_info, input.data(), input.size(),
            input_node_dims, 2);
        Ort::Value state_ort = Ort::Value::CreateTensor<float>(
            memory_info, _state.data(), _state.size(),
            state_node_dims, 3);
        Ort::Value sr_ort = Ort::Value::CreateTensor<int64_t>(
            memory_info, sr.data(), sr.size(), sr_node_dims, 1);
        ort_inputs.clear();
        ort_inputs.emplace_back(std::move(input_ort));
        ort_inputs.emplace_back(std::move(state_ort));
        ort_inputs.emplace_back(std::move(sr_ort));

        ort_outputs = session->Run(Ort::RunOptions{ nullptr },
                       input_node_names.data(),
                       ort_inputs.data(), ort_inputs.size(),
                       output_node_names.data(),
                       output_node_names.size());

        speech_prob = ort_outputs[0].GetTensorMutableData<float>()[0];
        float *stateN = ort_outputs[1].GetTensorMutableData<float>();
        std::memcpy(_state.data(), stateN, size_state * sizeof(float));
        current_sample += static_cast<unsigned int>(window_size_samples);
        static int event = 0;
        static int speech_start = 0;

        if (speech_prob >= threshold) {
            float speech = current_sample - window_size_samples;
            if (temp_end != 0) {
                temp_end = 0;
                if (next_start < prev_end)
                    next_start = current_sample - window_size_samples;
            }
            if (!triggered) {
                triggered = true;
                current_speech.start = current_sample - window_size_samples;
                printf("{ start: %.3f s (%.3f) %08d} (%d)\n",
                       1.0f * speech / sample_rate, speech_prob,
                       current_sample - window_size_samples, triggered);
            }
            if (!speech_start) {
                speech_start = current_speech.start;
            }
            if (!event && (current_sample - speech_start) >=
                          (speech_start_timeout * sample_rate / 1000)) {
                event = 1;
                if (word_gate_enable) {
                    g_server->broadcast_event(event);
                }
                printf("Speech segment started at: %.3f seconds curr(%.3f) event(%d)\n",
                       1.0f * speech_start / sample_rate,
                       1.0f * current_sample / sample_rate, event);
            }

            samples_since_last_write += window_size_samples;
            if (samples_since_last_write >= segment_interval_samples) {
                std::vector<float> segment =
                    audio_buffer.get_latest(segment_interval_samples);
                audio_buffer.discard_latest(segment_interval_samples);
                samples_since_last_write = 0;
            }
            std::copy(new_data.end() - context_samples,
                  new_data.end(), _context.begin());
            return;
        } else if (speech_prob >= (threshold - 0.15f)) {
        } else {
            if (triggered &&
                (current_sample - current_speech.start) > min_speech_samples) {
                temp_end = current_sample;
                next_start = current_sample;
                triggered = false;
            }
            if (event &&
                ((current_sample - temp_end) >=
                 (speech_end_timeout * sample_rate / 1000))) {
                event = 0;
                speech_start = 0;
                if (word_gate_enable) {
                    g_server->broadcast_event(event);
                }
                printf("Speech segment ended at: %.3f seconds - curr (%.3f s) event (%d)\n",
                       1.0f * temp_end / sample_rate,
                       1.0f * current_sample / sample_rate, event);
            }
            if (speech_start && !event &&
                ((current_sample - temp_end) >= (2 * sample_rate))) {
                speech_start = 0;
            }
        }
        if (triggered && ((current_sample - current_speech.start) >
                  max_speech_samples)) {
            if (prev_end > 0) {
                current_speech.end = prev_end;
                speeches.push_back(current_speech);
                current_speech = timestamp_t();
                if (next_start < prev_end)
                    triggered = false;
                else
                    current_speech.start = next_start;
                prev_end = 0;
                next_start = 0;
                temp_end = 0;
            } else {
                current_speech.end = current_sample;
                speeches.push_back(current_speech);
                current_speech = timestamp_t();
                prev_end = 0;
                next_start = 0;
                temp_end = 0;
                triggered = false;
            }
            std::copy(new_data.end() - context_samples,
                  new_data.end(), _context.begin());
            return;
        }

        std::copy(new_data.end() - context_samples, new_data.end(),
              _context.begin());
    }

public:
    void process(const std::vector<float> &input_wav)
    {
        reset_states();
        audio_length_samples = static_cast<int>(input_wav.size());
        for (size_t j = 0;
             j < static_cast<size_t>(audio_length_samples);
             j += static_cast<size_t>(window_size_samples)) {
            if (j + static_cast<size_t>(window_size_samples) >
                static_cast<size_t>(audio_length_samples))
                break;
            std::vector<float> chunk(&input_wav[j],
                         &input_wav[j] + window_size_samples);
            predict(chunk);
        }
    }

public:
    void start_process()
    {
        current_speech.end = audio_length_samples;
        speeches.push_back(current_speech);
        current_speech = timestamp_t();
        prev_end = 0;
        next_start = 0;
        temp_end = 0;
        triggered = false;
    }

    const std::vector<timestamp_t> get_speech_timestamps() const
    {
        return speeches;
    }

    void reset()
    {
        reset_states();
    }

public:
    VadIterator(const std::string ModelPath, int Sample_rate = 16000,
            int windows_frame_size = 32, float Threshold = 0.5,
            int min_silence_duration_ms = 2, int speech_pad_ms = 30,
            int min_speech_duration_ms = 10,
            float max_speech_duration_s =
                std::numeric_limits<float>::infinity())
        : sample_rate(Sample_rate)
        , threshold(Threshold)
        , speech_pad_samples(speech_pad_ms)
        , prev_end(0)
        , audio_buffer(30 * Sample_rate)
    {
        sr_per_ms = sample_rate / 1000;
        window_size_samples = windows_frame_size * sr_per_ms;
        effective_window_size = window_size_samples + context_samples;
        input_node_dims[0] = 1;
        input_node_dims[1] = effective_window_size;
        _state.resize(size_state);
        sr.resize(1);
        sr[0] = sample_rate;
        _context.assign(context_samples, 0.0f);
        min_speech_samples = sr_per_ms * min_speech_duration_ms;
        max_speech_samples =
            (sample_rate * max_speech_duration_s -
             window_size_samples - 2 * speech_pad_samples);
        min_silence_samples = sr_per_ms * min_silence_duration_ms;
        min_silence_samples_at_max_speech = sr_per_ms * 98;
        init_onnx_model(ModelPath);
    }

    std::vector<float>
    convert_to_float_mono_from_stereo(const std::vector<int16_t> &stereo)
    {
        size_t frames = stereo.size() / 2;
        std::vector<float> mono(frames);
        for (size_t i = 0; i < frames; ++i) {
            mono[i] = static_cast<float>(stereo[i * 2]) / 32768.0f;
        }
        return mono;
    }

    std::vector<float>
    downsample_to_16k(const std::vector<float> &input_48k)
    {
        size_t output_size = input_48k.size() / 3;
        std::vector<float> output_16k(output_size);
        for (size_t i = 0; i < output_size; ++i) {
            output_16k[i] = input_48k[i * 3];
        }
        return output_16k;
    }
};

volatile sig_atomic_t vad_config_update_requested = 0;

void vad_config_handler(int sig)
{
    vad_config_update_requested = 1;
    signal(SIGUSR2, vad_config_handler);
}

struct Config {
    std::string alsa_device = "hw:0,7";
    std::string server_ip = "127.0.0.1";
    int server_port = 9000;
    std::string model_path;
};

Config parse_args(int argc, char *argv[])
{
    Config cfg;

    static struct option long_opts[] = {
        { "device", required_argument, nullptr, 'd' },
        { "server-ip", required_argument, nullptr, 'i' },
        { "server-port", required_argument, nullptr, 'p' },
        { "model", required_argument, nullptr, 'o' },
        { nullptr, 0, nullptr, 0 }
    };

    int opt;
    while ((opt = getopt_long(argc, argv, "d:i:p:f:o:", long_opts,
                  nullptr)) != -1) {
        switch (opt) {
        case 'd':
            cfg.alsa_device = optarg;
            break;
        case 'i':
            cfg.server_ip = optarg;
            break;
        case 'p':
            cfg.server_port = std::stoi(optarg);
            break;
        case 'o':
            cfg.model_path = optarg;
            break;
        default:
            exit(EXIT_FAILURE);
        }
    }
    return cfg;
}

void getEnvVar(const char *field, const char *default_val, char *out, int len)
{
    strcpy(out, default_val);
}

std::string g_last_hostname;

void getVadConfig(VadIterator *vad)
{
    const int len = 100;
    std::string val(len, '\0');
    getEnvVar("word_gate_timeout", "2000,2000", val.data(), len);
    std::cout << "word_gate_timeout: " << val << std::endl;
    std::string::size_type pos = val.find(',');
    if (pos == std::string::npos) {
        std::cerr
            << "Invalid word_gate_timeout format. Expected 'start_timeout,end_timeout'"
            << std::endl;
        return;
    }
    std::string start_timeout_str = val.substr(0, pos);
    std::string end_timeout_str = val.substr(pos + 1);
    int start_timeout = atoi(start_timeout_str.data());
    int end_timeout = atoi(end_timeout_str.data());
    getEnvVar("word_gate_threshold", "0.5", val.data(), len);
    float g_thres = atof(val.data());
    getEnvVar("word_gate_mode", "enable", val.data(), len);
    bool g_mode = (strcmp(val.data(), "enable") == 0) || (strcmp(val.data(), "1") == 0);
    vad->set_speech_timeout(start_timeout, end_timeout);
    vad->set_speech_threshold(g_thres);
    vad->set_word_gate_enable(g_mode);
    printf("Word gate mode:%d, start timeout: %d ms, end timeout: %d ms, threshold: %.2f\n",
           g_mode, start_timeout, end_timeout, g_thres);

    if (g_server) {
        std::ifstream hostname_file("/etc/hostname");
        std::string hostname;
        if (hostname_file.is_open()) {
            std::getline(hostname_file, hostname);
            hostname_file.close();
            hostname.erase(std::remove_if(hostname.begin(),
                              hostname.end(),
                              ::isspace),
                       hostname.end());
        } else {
            hostname = "unknown_device";
        }
        if (hostname != g_last_hostname) {
            g_server->set_hostname(hostname);
            g_last_hostname = hostname;
            std::cout << "Updated hostname in JsonEventServer: "
                  << hostname << std::endl;
        }
    }
}

volumeData_t calculateVolumeStereo(std::vector<float> samples)
{
    float sumSquaresL = 0.0f, sumSquaresR = 0.0f;
    int count = samples.size() / 2;

    if (count == 0) {
        volumeData_t ret = {
            LeftCurrDb: -100,
            RightCurrDb: -100,
            LeftCurr: 0,
            RightCurr: 0,
        };
        return ret;
    }

    for (int i = 0; i < (int)samples.size(); i += 2) {
        sumSquaresL += pow(samples[i], 2);
        sumSquaresR += pow(samples[i + 1], 2);
    }

    float rmsL = sqrt(sumSquaresL / count);
    float rmsR = sqrt(sumSquaresR / count);

    float peakDbL = 20 * log10(rmsL);
    float peakDbR = 20 * log10(rmsR);

    if (isinf(peakDbL)) {
        peakDbL = -100;
    }
    if (isinf(peakDbR)) {
        peakDbR = -100;
    }

    return volumeData_t{
        LeftCurrDb: peakDbL,
        RightCurrDb: peakDbR,
        LeftCurr: rmsL,
        RightCurr: rmsR,
    };
}

int main(int argc, char *argv[])
{
    auto cfg = parse_args(argc, argv);

    std::string model_path = cfg.model_path;
    std::string server_ip = cfg.server_ip;
    const char *pcm_device = cfg.alsa_device.c_str();
    unsigned int sample_rate = 16000;
    unsigned int channels = 2;
    snd_pcm_format_t format = SND_PCM_FORMAT_S16_LE;

    printf("PID: %d\n", getpid());
    std::ofstream pidfile("/tmp/word_gating");
    pidfile << getpid() << std::endl;
    pidfile.close();

    VadIterator vad(model_path);

    snd_pcm_uframes_t frames_per_period = 512;

    snd_pcm_t *pcm_handle;
    snd_pcm_hw_params_t *hw_params;
    int err;

    getVadConfig(&vad);

    signal(SIGINT, signal_handler);
    signal(SIGUSR2, vad_config_handler);

    // CRITICAL FIX: Open in BLOCKING mode (removed SND_PCM_NONBLOCK)
    if ((err = snd_pcm_open(&pcm_handle, pcm_device, SND_PCM_STREAM_CAPTURE, 0)) < 0) {
        std::cerr << "Cannot open PCM device " << pcm_device << ": "
              << snd_strerror(err) << std::endl;
        return 1;
    }
    std::cout << "PCM device " << pcm_device << " opened for capture." << std::endl;

    snd_pcm_hw_params_alloca(&hw_params);
    if ((err = snd_pcm_hw_params_any(pcm_handle, hw_params)) < 0) {
        std::cerr << "Cannot initialize hardware parameter structure: "
              << snd_strerror(err) << std::endl;
        snd_pcm_close(pcm_handle);
        return 1;
    }

    if ((err = snd_pcm_hw_params_set_access(
             pcm_handle, hw_params, SND_PCM_ACCESS_RW_INTERLEAVED)) < 0) {
        std::cerr << "Cannot set access type: " << snd_strerror(err) << std::endl;
        snd_pcm_close(pcm_handle);
        return 1;
    }

    if ((err = snd_pcm_hw_params_set_format(pcm_handle, hw_params, format)) < 0) {
        std::cerr << "Cannot set sample format: " << snd_strerror(err) << std::endl;
        snd_pcm_close(pcm_handle);
        return 1;
    }

    if ((err = snd_pcm_hw_params_set_channels(pcm_handle, hw_params, channels)) < 0) {
        std::cerr << "Cannot set channel count: " << snd_strerror(err) << std::endl;
        snd_pcm_close(pcm_handle);
        return 1;
    }

    unsigned int actual_rate = sample_rate;
    if ((err = snd_pcm_hw_params_set_rate_near(pcm_handle, hw_params,
                           &actual_rate, 0)) < 0) {
        std::cerr << "Cannot set sample rate: " << snd_strerror(err) << std::endl;
        snd_pcm_close(pcm_handle);
        return 1;
    }
    if (actual_rate != sample_rate) {
        std::cout << "Warning: Sample rate " << sample_rate
              << "Hz not available. Using " << actual_rate
              << "Hz instead." << std::endl;
        sample_rate = actual_rate;
    }

    if ((err = snd_pcm_hw_params_set_period_size_near(
             pcm_handle, hw_params, &frames_per_period, 0)) < 0) {
        std::cerr << "Cannot set period size: " << snd_strerror(err) << std::endl;
        snd_pcm_close(pcm_handle);
        return 1;
    }
    snd_pcm_hw_params_get_period_size(hw_params, &frames_per_period, 0);
    std::cout << "Using period size: " << frames_per_period << " frames ("
          << (float)frames_per_period * 1000.0f / sample_rate << " ms)"
          << std::endl;

    // CRITICAL FIX: Increase buffer size to 16 periods for more stable reads
    snd_pcm_uframes_t buffer_size_frames = frames_per_period * 16;
    if ((err = snd_pcm_hw_params_set_buffer_size_near(
             pcm_handle, hw_params, &buffer_size_frames)) < 0) {
        std::cerr << "Cannot set buffer size: " << snd_strerror(err) << std::endl;
        snd_pcm_close(pcm_handle);
        return 1;
    }
    snd_pcm_hw_params_get_buffer_size(hw_params, &buffer_size_frames);
    std::cout << "Using buffer size: " << buffer_size_frames << " frames ("
          << (float)buffer_size_frames * 1000.0f / sample_rate << " ms)"
          << std::endl;

    if ((err = snd_pcm_hw_params(pcm_handle, hw_params)) < 0) {
        std::cerr << "Cannot set hardware parameters: "
              << snd_strerror(err) << std::endl;
        snd_pcm_close(pcm_handle);
        return 1;
    }

    if ((err = snd_pcm_prepare(pcm_handle)) < 0) {
        std::cerr << "Cannot prepare audio interface for use: "
              << snd_strerror(err) << std::endl;
        snd_pcm_close(pcm_handle);
        return 1;
    }
    std::cout << "ALSA configured. Starting capture..." << std::endl;

    std::vector<int16_t> buffer(frames_per_period * channels);

    JsonEventServer server(12346);
    JsonEventServer vol_mon_server(12345);
    volumeData_t volumeData = {
        .LeftCurrDb = -100,
        .RightCurrDb = -100,
        .LeftCurr = 0,
        .RightCurr = 0,
    };

    g_server = &server;
    v_server = &vol_mon_server;
    if (!server.start()) {
        std::cerr << "Failed to start event server\n";
        return 1;
    }

    if (!vol_mon_server.start()) {
        std::cerr << "Failed to start SPL server" << std::endl;
        return 1;
    }

    vad.reset();
    vad.start_process();
    int cnt = 0;

    // CRITICAL FIX: Buffer to accumulate short reads
    std::vector<int16_t> accumulated_buffer;
    const size_t target_frames = frames_per_period;

    while (keep_recording) {
        if (vad_config_update_requested) {
            vad_config_update_requested = 0;
            getVadConfig(&vad);
        }

        err = snd_pcm_readi(pcm_handle, buffer.data(), frames_per_period);

        if (err == -EAGAIN) {
            usleep(1000);
            continue;
        }
        if (err == -EPIPE) {
            std::cerr << "Overrun occurred. Attempting to recover." << std::endl;
            snd_pcm_prepare(pcm_handle);
            continue;
        } else if (err < 0) {
            std::cerr << "Error from read: " << snd_strerror(err) << std::endl;
            break;
        }

        // CRITICAL FIX: Handle short reads by accumulating
        if (err > 0 && err < (int)frames_per_period) {
            // Accumulate the short read
            size_t samples_read = err * channels;
            accumulated_buffer.insert(accumulated_buffer.end(), 
                                     buffer.begin(), 
                                     buffer.begin() + samples_read);
            
            // If we haven't accumulated enough, continue reading
            if (accumulated_buffer.size() < target_frames * channels) {
                continue;
            }
            
            // Process the accumulated buffer
            std::vector<float> float_buffer = vad.convert_to_float_mono_from_stereo(accumulated_buffer);
            std::vector<float> float_stereo_buffer(accumulated_buffer.size());
            
            for(size_t i = 0; i < accumulated_buffer.size(); ++i) {
                float_stereo_buffer[i] = accumulated_buffer[i] / 32768.0f;
            }
            
            if (cnt % 16 == 0) {
                volumeData = calculateVolumeStereo(float_stereo_buffer);
                vol_mon_server.broadcast_volume(volumeData);
                cnt = 0;
            }
            
            vad.audio_length_samples = float_buffer.size();
            vad.predict(float_buffer);
            cnt++;
            
            // Clear accumulated buffer
            accumulated_buffer.clear();
            
        } else if (err == (int)frames_per_period) {
            // Full read - process normally
            std::vector<float> float_buffer = vad.convert_to_float_mono_from_stereo(buffer);
            std::vector<float> float_stereo_buffer(buffer.size());
            
            for(int i = 0; i < (int)buffer.size(); ++i) {
                float_stereo_buffer[i] = buffer[i] / 32768.0f;
            }
            
            if (cnt % 16 == 0) {
                volumeData = calculateVolumeStereo(float_stereo_buffer);
                vol_mon_server.broadcast_volume(volumeData);
                cnt = 0;
            }
            
            vad.audio_length_samples = float_buffer.size();
            vad.predict(float_buffer);
            cnt++;
        }
    }

    std::cout << "Stopping capture..." << std::endl;
    if (g_server) {
        g_server->stop();
    }
    if (v_server) {
        v_server->stop();
    }
    if (pcm_handle) {
        snd_pcm_drain(pcm_handle);
        snd_pcm_close(pcm_handle);
    }
    std::cout << "Capture finished." << std::endl;

    vad.reset();
    return 0;
}