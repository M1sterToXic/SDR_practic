#include "common.hpp"

#include <cstdlib>
#include <vector>

namespace {

/// Формирует буфер BPSK-импульсов (16 бит -> up-sampling x10 -> свёртка окном из 10 единиц).
void build_tx_buffer(std::vector<int16_t> &tx_buff, size_t tx_mtu) {
    const uint8_t bits[NUM_BITS] = {1, 0, 1, 1, 0, 0, 1, 0, 1, 0, 0, 1, 1, 1, 0, 0};

    std::printf("\nПередаваемые биты: ");
    for (size_t i = 0; i < NUM_BITS; i++) {
        std::printf("%u ", bits[i]);
    }
    std::printf("\n\n");

    const size_t num_symbols = tx_mtu / SAMPLES_PER_SYMBOL;
    std::vector<int16_t> upsampled_i(tx_mtu, 0);
    std::vector<int16_t> upsampled_q(tx_mtu, 0);

    for (size_t s = 0; s < num_symbols; s++) {
        uint8_t bit = bits[s % NUM_BITS];
        upsampled_i[s * SAMPLES_PER_SYMBOL] = (bit == 1) ? AMPLITUDE : -AMPLITUDE;
    }

    tx_buff.assign(2 * tx_mtu, 0);
    for (size_t n = 0; n < tx_mtu; n++) {
        int64_t conv_i = 0;
        int64_t conv_q = 0;
        for (size_t k = 0; k < SAMPLES_PER_SYMBOL; k++) {
            if (n >= k) {
                conv_i += upsampled_i[n - k];
                conv_q += upsampled_q[n - k];
            }
        }
        tx_buff[n * 2] = static_cast<int16_t>(conv_i);
        tx_buff[n * 2 + 1] = static_cast<int16_t>(conv_q);
    }
}

bool send_buffer(SoapySDRDevice *sdr, SoapySDRStream *txStream, const int16_t *buff, size_t mtu) {
    size_t samples_sent = 0;
    while (samples_sent < mtu && running) {
        const void *tx_buffs[] = {buff + samples_sent * 2};
        int tx_flags = 0;
        int st = SoapySDRDevice_writeStream(
            sdr, txStream, tx_buffs, mtu - samples_sent, &tx_flags, 0, TIMEOUT_US);
        if (st < 0) {
            if (st == SOAPY_SDR_TIMEOUT) {
                continue;
            }
            std::fprintf(stderr, "TX Failed: %d\n", st);
            return false;
        }
        samples_sent += static_cast<size_t>(st);
    }
    return true;
}

} // namespace

int main(int argc, char *argv[]) {
    SdrConfig cfg{};
    if (!parse_sdr_args(argc, argv, argv[0], cfg)) {
        return EXIT_FAILURE;
    }

    std::printf("Устройство: %s\nРежим: TX\nЧастота TX: %.3f МГц\n",
                cfg.sdr_id, cfg.tx_freq / 1e6);

    SoapySDRDevice *sdr = open_plutosdr(cfg.uri);
    if (!sdr) {
        return EXIT_FAILURE;
    }

    size_t channel = 0;
    SoapySDRDevice_setSampleRate(sdr, SOAPY_SDR_TX, channel, SAMPLE_RATE);
    SoapySDRDevice_setFrequency(sdr, SOAPY_SDR_TX, channel, cfg.tx_freq, nullptr);
    SoapySDRDevice_setGain(sdr, SOAPY_SDR_TX, channel, TX_GAIN);

    SoapySDRStream *txStream = SoapySDRDevice_setupStream(
        sdr, SOAPY_SDR_TX, SOAPY_SDR_CS16, &channel, 1, nullptr);
    if (!txStream) {
        std::fprintf(stderr, "Ошибка создания TX-потока: %s\n", SoapySDRDevice_lastError());
        SoapySDRDevice_unmake(sdr);
        return EXIT_FAILURE;
    }
    SoapySDRDevice_activateStream(sdr, txStream, 0, 0, 0);

    const size_t tx_mtu = SoapySDRDevice_getStreamMTU(sdr, txStream);
    std::printf("TX MTU: %zu сэмплов\n", tx_mtu);

    std::vector<int16_t> tx_buff;
    build_tx_buffer(tx_buff, tx_mtu);
    std::vector<int16_t> zero_buff(2 * tx_mtu, 0);

    install_signal_handlers();
    std::printf("Начало передачи (бесконечно: 1 сигнал / 1 пауза, Ctrl+C для остановки)...\n");

    size_t buffers_written = 0;
    bool ok = true;
    while (running && ok) {
        const int16_t *active_buff = (buffers_written % 2 == 0) ? tx_buff.data() : zero_buff.data();
        ok = send_buffer(sdr, txStream, active_buff, tx_mtu);
        buffers_written++;
    }

    std::printf("Передача завершена.\n");
    close_stream(sdr, txStream);
    SoapySDRDevice_unmake(sdr);
    return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
