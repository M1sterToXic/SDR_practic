#include "common.hpp"

#include <cstdlib>
#include <vector>

int main(int argc, char *argv[]) {
    SdrConfig cfg{};
    if (!parse_sdr_args(argc, argv, argv[0], cfg)) {
        return EXIT_FAILURE;
    }

    std::printf("Устройство: %s\nРежим: RX\nЧастота RX: %.3f МГц\n",
                cfg.sdr_id, cfg.rx_freq / 1e6);

    SoapySDRDevice *sdr = open_plutosdr(cfg.uri);
    if (!sdr) {
        return EXIT_FAILURE;
    }

    size_t channel = 0;
    SoapySDRDevice_setSampleRate(sdr, SOAPY_SDR_RX, channel, SAMPLE_RATE);
    SoapySDRDevice_setFrequency(sdr, SOAPY_SDR_RX, channel, cfg.rx_freq, nullptr);
    SoapySDRDevice_setGainMode(sdr, SOAPY_SDR_RX, channel, false);
    SoapySDRDevice_setGain(sdr, SOAPY_SDR_RX, channel, RX_GAIN);

    SoapySDRStream *rxStream = SoapySDRDevice_setupStream(
        sdr, SOAPY_SDR_RX, SOAPY_SDR_CS16, &channel, 1, nullptr);
    if (!rxStream) {
        std::fprintf(stderr, "Ошибка создания RX-потока: %s\n", SoapySDRDevice_lastError());
        SoapySDRDevice_unmake(sdr);
        return EXIT_FAILURE;
    }
    SoapySDRDevice_activateStream(sdr, rxStream, 0, 0, 0);

    const size_t rx_mtu = SoapySDRDevice_getStreamMTU(sdr, rxStream);
    std::printf("RX MTU: %zu сэмплов\n", rx_mtu);

    char filename[64];
    std::snprintf(filename, sizeof(filename), "%s_rxdata.pcm", cfg.sdr_id);
    FILE *file = std::fopen(filename, "wb");
    if (!file) {
        std::perror("fopen");
        close_stream(sdr, rxStream);
        SoapySDRDevice_unmake(sdr);
        return EXIT_FAILURE;
    }

    std::vector<int16_t> rx_buffer(2 * rx_mtu);
    install_signal_handlers();

    std::printf("Приём записывается в файл: %s\n", filename);
    std::printf("Начало работы (план: %d блоков по %zu сэмплов)...\n", RX_ITERATION_COUNT, rx_mtu);

    const size_t target_samples = static_cast<size_t>(RX_ITERATION_COUNT) * rx_mtu;
    size_t total_samples_read = 0;
    size_t last_block_printed = 0;
    bool ok = true;

    while (running && total_samples_read < target_samples) {
        void *rx_buffs[] = {rx_buffer.data()};
        int flags = 0;
        long long timeNs = 0;
        int sr = SoapySDRDevice_readStream(
            sdr, rxStream, rx_buffs, rx_mtu, &flags, &timeNs, TIMEOUT_US);

        if (sr > 0) {
            std::fwrite(rx_buffer.data(), 2 * sizeof(int16_t), static_cast<size_t>(sr), file);
            total_samples_read += static_cast<size_t>(sr);
            size_t current_block = total_samples_read / rx_mtu;
            if (current_block > last_block_printed) {
                last_block_printed = current_block;
                std::printf("Блок %zu/%d | Всего сэмплов: %zu\n",
                            current_block, RX_ITERATION_COUNT, total_samples_read);
            }
        } else if (sr != SOAPY_SDR_TIMEOUT) {
            std::fprintf(stderr, "RX Failed: %d\n", sr);
            ok = false;
            break;
        }
    }

    std::printf("Приём завершён.\n");
    std::fclose(file);
    close_stream(sdr, rxStream);
    SoapySDRDevice_unmake(sdr);
    return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
