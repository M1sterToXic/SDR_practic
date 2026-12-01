#pragma once

#include <SoapySDR/Device.h>
#include <SoapySDR/Formats.h>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstring>

constexpr double SAMPLE_RATE = 1000000.0;

constexpr double RX_FREQ_SDR1 = 890000000.0;
constexpr double TX_FREQ_SDR1 = 800000000.0;

constexpr double RX_FREQ_SDR2 = 800000000.0;
constexpr double TX_FREQ_SDR2 = 890000000.0;

constexpr double RX_GAIN = 50.0;
constexpr double TX_GAIN = 50.0;

constexpr int RX_ITERATION_COUNT = 10;
constexpr long TIMEOUT_US = 400000;

constexpr size_t NUM_BITS = 16;
constexpr size_t SAMPLES_PER_SYMBOL = 10;
constexpr int16_t AMPLITUDE = 20000;

struct SdrConfig {
    const char *sdr_id;
    const char *uri;
    double rx_freq;
    double tx_freq;
};

inline volatile sig_atomic_t running = 1;

inline void stop_program(int sig) {
    (void)sig;
    running = 0;
}

inline void install_signal_handlers() {
    std::signal(SIGINT, stop_program);
    std::signal(SIGTERM, stop_program);
}

inline bool parse_sdr_args(int argc, char *argv[], const char *prog_name, SdrConfig &cfg) {
    if (argc != 3) {
        std::fprintf(stderr, "Использование: %s <sdr1|sdr2> <uri>\n", prog_name);
        return false;
    }

    const char *sdr_id = argv[1];
    bool is_sdr1 = (std::strcmp(sdr_id, "sdr1") == 0);
    bool is_sdr2 = (std::strcmp(sdr_id, "sdr2") == 0);
    if (!is_sdr1 && !is_sdr2) {
        std::fprintf(stderr, "Неизвестный идентификатор '%s' (ожидается sdr1 или sdr2)\n", sdr_id);
        return false;
    }

    cfg.sdr_id = sdr_id;
    cfg.uri = argv[2];
    cfg.rx_freq = is_sdr1 ? RX_FREQ_SDR1 : RX_FREQ_SDR2;
    cfg.tx_freq = is_sdr1 ? TX_FREQ_SDR1 : TX_FREQ_SDR2;
    return true;
}

inline SoapySDRDevice *open_plutosdr(const char *uri) {
    SoapySDRKwargs args = {};
    SoapySDRKwargs_set(&args, "driver", "plutosdr");
    SoapySDRKwargs_set(&args, "uri", uri);
    SoapySDRKwargs_set(&args, "direct", "1");
    SoapySDRKwargs_set(&args, "loopback", "0");
    SoapySDRDevice *sdr = SoapySDRDevice_make(&args);
    SoapySDRKwargs_clear(&args);

    if (!sdr) {
        std::fprintf(stderr, "Ошибка открытия SDR: %s\n", SoapySDRDevice_lastError());
        return nullptr;
    }
    std::printf("Устройство успешно открыто\n");
    return sdr;
}

inline void close_stream(SoapySDRDevice *sdr, SoapySDRStream *stream) {
    if (sdr && stream) {
        SoapySDRDevice_deactivateStream(sdr, stream, 0, 0);
        SoapySDRDevice_closeStream(sdr, stream);
    }
}
