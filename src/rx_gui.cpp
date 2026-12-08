#include "common.hpp"

#include <SDL.h>
#include <SDL_opengl.h>

#include "imgui.h"
#include "imgui_impl_opengl3.h"
#include "imgui_impl_sdl2.h"
#include "implot.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

struct ProcessedFrame {
    std::vector<float> raw_i;
    std::vector<float> raw_q;

    std::vector<float> mf_i;
    std::vector<float> mf_q;
    std::vector<float> mf_mag;

    std::vector<float> sym_x;
    std::vector<float> sym_i;
    std::vector<float> sym_q;
    std::vector<float> sym_mag;

    int best_offset = 0;
    float raw_rms = 0.0f;
    float raw_peak = 0.0f;
    size_t packet_len = 0;
    uint64_t frame_id = 0;
};

float percentile_copy(std::vector<float> vals, double p) {
    if (vals.empty()) {
        return 0.0f;
    }
    const size_t idx = static_cast<size_t>(
        std::clamp(p, 0.0, 1.0) * static_cast<double>(vals.size() - 1));
    std::nth_element(vals.begin(), vals.begin() + static_cast<std::ptrdiff_t>(idx), vals.end());
    return vals[idx];
}

/// Выделяет первый целый пакет из блока IQ (по 15-му и 95-му перцентилям огибающей).
void extract_first_packet(const std::vector<int16_t> &interleaved,
                          size_t &out_start,
                          size_t &out_end) {
    const size_t n = interleaved.size() / 2;
    if (n == 0) {
        out_start = out_end = 0;
        return;
    }

    // Сглаженная огибающая скользящим средним длиной 64
    constexpr size_t WIN = 64;
    std::vector<float> mag(n);
    for (size_t i = 0; i < n; ++i) {
        const float re = static_cast<float>(interleaved[2 * i]);
        const float im = static_cast<float>(interleaved[2 * i + 1]);
        mag[i] = std::hypot(re, im);
    }

    std::vector<float> env(n, 0.0f);
    double acc = 0.0;
    for (size_t i = 0; i < n; ++i) {
        acc += mag[i];
        if (i >= WIN) {
            acc -= mag[i - WIN];
        }
        const size_t denom = std::min(i + 1, WIN);
        env[i] = static_cast<float>(acc / static_cast<double>(denom));
    }

    const float low = percentile_copy(env, 0.15);
    const float high = percentile_copy(env, 0.95);
    const float threshold = low + 0.45f * (high - low);

    for (size_t min_len : {size_t{2000}, size_t{500}}) {
        size_t i = 0;
        while (i < n) {
            while (i < n && env[i] <= threshold) {
                ++i;
            }
            const size_t start = i;
            while (i < n && env[i] > threshold) {
                ++i;
            }
            const size_t end = i;
            if (end - start >= min_len) {
                const size_t margin = std::min<size_t>(32, (end - start) / 10);
                out_start = start + margin;
                out_end = end - margin;
                return;
            }
        }
    }

    out_start = 0;
    out_end = std::min<size_t>(n, 4000);
}

/// Выполняет согласованную фильтрацию (окно NSPS), RMS-нормализацию и выбор пиков символов.
ProcessedFrame process_iq_block(const std::vector<int16_t> &interleaved,
                                bool use_packet_extract,
                                uint64_t frame_id) {
    ProcessedFrame out;
    out.frame_id = frame_id;

    const size_t n = interleaved.size() / 2;
    if (n < SAMPLES_PER_SYMBOL * 2) {
        return out;
    }

    // Сохраняем сырые отсчёты (до 16384 для быстрого отображения) и статистику
    const size_t raw_show = std::min<size_t>(n, 16384);
    out.raw_i.resize(raw_show);
    out.raw_q.resize(raw_show);
    double sum_sq = 0.0;
    float peak = 0.0f;
    for (size_t i = 0; i < raw_show; ++i) {
        const float re = static_cast<float>(interleaved[2 * i]);
        const float im = static_cast<float>(interleaved[2 * i + 1]);
        out.raw_i[i] = re;
        out.raw_q[i] = im;
        const float m2 = re * re + im * im;
        sum_sq += m2;
        const float m = std::sqrt(m2);
        if (m > peak) {
            peak = m;
        }
    }
    out.raw_rms = static_cast<float>(std::sqrt(sum_sq / static_cast<double>(raw_show)));
    out.raw_peak = peak;

    size_t pkt_start = 0;
    size_t pkt_end = std::min<size_t>(n, 4000);
    if (use_packet_extract) {
        extract_first_packet(interleaved, pkt_start, pkt_end);
    }

    const size_t pkt_len = (pkt_end > pkt_start) ? (pkt_end - pkt_start) : 0;
    out.packet_len = pkt_len;
    if (pkt_len <= SAMPLES_PER_SYMBOL) {
        return out;
    }

    // Согласованный фильтр: скользящая сумма длиной SAMPLES_PER_SYMBOL (прямоугольное окно)
    const size_t mf_len = pkt_len - SAMPLES_PER_SYMBOL + 1;
    out.mf_i.resize(mf_len);
    out.mf_q.resize(mf_len);
    out.mf_mag.resize(mf_len);

    double sum_i = 0.0;
    double sum_q = 0.0;
    for (size_t k = 0; k < SAMPLES_PER_SYMBOL; ++k) {
        sum_i += static_cast<double>(interleaved[2 * (pkt_start + k)]);
        sum_q += static_cast<double>(interleaved[2 * (pkt_start + k) + 1]);
    }

    double mf_energy = 0.0;
    for (size_t idx = 0; idx < mf_len; ++idx) {
        if (idx > 0) {
            const size_t add_pos = pkt_start + idx + SAMPLES_PER_SYMBOL - 1;
            const size_t sub_pos = pkt_start + idx - 1;
            sum_i += static_cast<double>(interleaved[2 * add_pos]) -
                     static_cast<double>(interleaved[2 * sub_pos]);
            sum_q += static_cast<double>(interleaved[2 * add_pos + 1]) -
                     static_cast<double>(interleaved[2 * sub_pos + 1]);
        }
        out.mf_i[idx] = static_cast<float>(sum_i);
        out.mf_q[idx] = static_cast<float>(sum_q);
        mf_energy += sum_i * sum_i + sum_q * sum_q;
    }

    // RMS-нормализация после СФ
    const float rms = static_cast<float>(std::sqrt(mf_energy / static_cast<double>(mf_len)));
    const float inv_rms = (rms > 1e-6f) ? (1.0f / rms) : 1.0f;
    for (size_t idx = 0; idx < mf_len; ++idx) {
        out.mf_i[idx] *= inv_rms;
        out.mf_q[idx] *= inv_rms;
        out.mf_mag[idx] = std::hypot(out.mf_i[idx], out.mf_q[idx]);
    }

    // Выбор оптимального смещения (0..NSPS-1) по максимуму средней амплитуды |IQ|
    int best_off = 0;
    double best_score = -1.0;
    for (size_t off = 0; off < SAMPLES_PER_SYMBOL; ++off) {
        double acc = 0.0;
        size_t cnt = 0;
        for (size_t idx = off; idx < mf_len; idx += SAMPLES_PER_SYMBOL) {
            acc += out.mf_mag[idx];
            ++cnt;
        }
        const double mean_val = (cnt > 0) ? (acc / static_cast<double>(cnt)) : 0.0;
        if (mean_val > best_score) {
            best_score = mean_val;
            best_off = static_cast<int>(off);
        }
    }
    out.best_offset = best_off;

    const size_t num_syms = (mf_len > static_cast<size_t>(best_off))
                                ? ((mf_len - static_cast<size_t>(best_off) + SAMPLES_PER_SYMBOL - 1) /
                                   SAMPLES_PER_SYMBOL)
                                : 0;
    out.sym_x.reserve(num_syms);
    out.sym_i.reserve(num_syms);
    out.sym_q.reserve(num_syms);
    out.sym_mag.reserve(num_syms);

    for (size_t idx = static_cast<size_t>(best_off); idx < mf_len; idx += SAMPLES_PER_SYMBOL) {
        out.sym_x.push_back(static_cast<float>(idx));
        out.sym_i.push_back(out.mf_i[idx]);
        out.sym_q.push_back(out.mf_q[idx]);
        out.sym_mag.push_back(out.mf_mag[idx]);
    }

    return out;
}

bool load_pcm_file(const std::string &path, std::vector<int16_t> &out) {
    FILE *f = std::fopen(path.c_str(), "rb");
    if (!f) {
        return false;
    }
    std::fseek(f, 0, SEEK_END);
    const long bytes = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    if (bytes <= 0) {
        std::fclose(f);
        return false;
    }
    const size_t count = static_cast<size_t>(bytes) / sizeof(int16_t);
    out.resize(count);
    const size_t got = std::fread(out.data(), sizeof(int16_t), count, f);
    std::fclose(f);
    out.resize(got - (got % 2));
    return !out.empty();
}

bool save_pcm_file(const std::string &path, const std::vector<int16_t> &data) {
    FILE *f = std::fopen(path.c_str(), "wb");
    if (!f) {
        return false;
    }
    const size_t written = std::fwrite(data.data(), sizeof(int16_t), data.size(), f);
    std::fclose(f);
    return written == data.size();
}

bool save_framebuffer_ppm(const std::string &path, int w, int h) {
    if (w <= 0 || h <= 0) {
        return false;
    }
    std::vector<uint8_t> pixels(static_cast<size_t>(w) * static_cast<size_t>(h) * 3);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, w, h, GL_RGB, GL_UNSIGNED_BYTE, pixels.data());
    FILE *f = std::fopen(path.c_str(), "wb");
    if (!f) {
        return false;
    }
    std::fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (int y = h - 1; y >= 0; --y) {
        std::fwrite(pixels.data() + static_cast<size_t>(y) * static_cast<size_t>(w) * 3,
                    1, static_cast<size_t>(w) * 3, f);
    }
    std::fclose(f);
    return true;
}

void print_usage(const char *prog) {
    std::fprintf(stderr,
                 "Использование:\n"
                 "  %s <sdr1|sdr2> <uri> [--screenshot <out.ppm>]        — приём с Adalm-Pluto в реальном времени\n"
                 "  %s --file <path/to/rx.pcm> [--screenshot <out.ppm>]  — визуализация записанного PCM-файла\n",
                 prog, prog);
}

} // namespace

int main(int argc, char *argv[]) {
    bool file_mode = false;
    std::string pcm_path;
    std::string screenshot_path;
    SdrConfig cfg{};

    std::vector<char *> pos_args;
    pos_args.push_back(argv[0]);
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--screenshot") == 0 && i + 1 < argc) {
            screenshot_path = argv[++i];
        } else {
            pos_args.push_back(argv[i]);
        }
    }

    const int pos_argc = static_cast<int>(pos_args.size());
    if (pos_argc == 3 && std::strcmp(pos_args[1], "--file") == 0) {
        file_mode = true;
        pcm_path = pos_args[2];
    } else if (pos_argc == 3) {
        if (!parse_sdr_args(pos_argc, pos_args.data(), pos_args[0], cfg)) {
            print_usage(argv[0]);
            return EXIT_FAILURE;
        }
    } else {
        print_usage(argv[0]);
        return EXIT_FAILURE;
    }

    // Инициализация SDR (если запущены в живом режиме) или загрузка файла
    SoapySDRDevice *sdr = nullptr;
    SoapySDRStream *rxStream = nullptr;
    size_t rx_mtu = 0;

    std::mutex data_mutex;
    std::vector<int16_t> latest_raw;
    ProcessedFrame latest_frame;
    std::atomic<bool> paused{false};
    std::atomic<bool> extract_pkt{true};
    std::atomic<bool> stop_rx{false};
    std::atomic<float> desired_gain{static_cast<float>(RX_GAIN)};
    std::atomic<bool> gain_dirty{false};
    std::atomic<uint64_t> rx_blocks{0};

    if (file_mode) {
        if (!load_pcm_file(pcm_path, latest_raw)) {
            std::fprintf(stderr, "Не удалось прочитать файл: %s\n", pcm_path.c_str());
            return EXIT_FAILURE;
        }
        latest_frame = process_iq_block(latest_raw, true, 1);
    } else {
        sdr = open_plutosdr(cfg.uri);
        if (!sdr) {
            return EXIT_FAILURE;
        }
        size_t channel = 0;
        SoapySDRDevice_setSampleRate(sdr, SOAPY_SDR_RX, channel, SAMPLE_RATE);
        SoapySDRDevice_setFrequency(sdr, SOAPY_SDR_RX, channel, cfg.rx_freq, nullptr);
        SoapySDRDevice_setGainMode(sdr, SOAPY_SDR_RX, channel, false);
        SoapySDRDevice_setGain(sdr, SOAPY_SDR_RX, channel, RX_GAIN);

        rxStream = SoapySDRDevice_setupStream(
            sdr, SOAPY_SDR_RX, SOAPY_SDR_CS16, &channel, 1, nullptr);
        if (!rxStream) {
            std::fprintf(stderr, "Ошибка создания RX-потока: %s\n", SoapySDRDevice_lastError());
            SoapySDRDevice_unmake(sdr);
            return EXIT_FAILURE;
        }
        SoapySDRDevice_activateStream(sdr, rxStream, 0, 0, 0);
        rx_mtu = SoapySDRDevice_getStreamMTU(sdr, rxStream);
        std::printf("RX GUI: %s (%s), RX %.3f МГц, MTU=%zu\n",
                    cfg.sdr_id, cfg.uri, cfg.rx_freq / 1e6, rx_mtu);
    }

    // Инициализация SDL2 + OpenGL3
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER) != 0) {
        std::fprintf(stderr, "Ошибка SDL_Init: %s\n", SDL_GetError());
        close_stream(sdr, rxStream);
        if (sdr) SoapySDRDevice_unmake(sdr);
        return EXIT_FAILURE;
    }

    SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, 0);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);

    SDL_Window *window = SDL_CreateWindow(
        "Adalm-Pluto SDR — ImGui Визуализация приёмника",
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
        1360, 820,
        SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
    if (!window) {
        std::fprintf(stderr, "Ошибка SDL_CreateWindow: %s\n", SDL_GetError());
        SDL_Quit();
        close_stream(sdr, rxStream);
        if (sdr) SoapySDRDevice_unmake(sdr);
        return EXIT_FAILURE;
    }

    SDL_GLContext gl_context = SDL_GL_CreateContext(window);
    SDL_GL_MakeCurrent(window, gl_context);
    SDL_GL_SetSwapInterval(1);

    // Инициализация Dear ImGui и ImPlot
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImPlot::CreateContext();

    ImGuiIO &io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.IniFilename = nullptr;

    // Загрузка шрифта с поддержкой кириллицы
    const char *font_candidates[] = {
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/ubuntu/Ubuntu-R.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf"
    };
    for (const char *font_path : font_candidates) {
        if (std::filesystem::exists(font_path)) {
            io.Fonts->AddFontFromFileTTF(font_path, 16.0f, nullptr, io.Fonts->GetGlyphRangesCyrillic());
            break;
        }
    }

    ImGui::StyleColorsDark();
    ImPlot::StyleColorsDark();
    ImGui_ImplSDL2_InitForOpenGL(window, gl_context);
    ImGui_ImplOpenGL3_Init("#version 130");

    // Фоновый поток приёма с Adalm-Pluto
    std::thread rx_thread;
    if (!file_mode) {
        rx_thread = std::thread([&]() {
            std::vector<int16_t> block(2 * rx_mtu);
            std::vector<int16_t> accum;
            accum.reserve(2 * rx_mtu * 2);

            while (!stop_rx.load()) {
                if (gain_dirty.exchange(false)) {
                    SoapySDRDevice_setGain(sdr, SOAPY_SDR_RX, 0,
                                           static_cast<double>(desired_gain.load()));
                }

                void *buffs[] = {block.data()};
                int flags = 0;
                long long timeNs = 0;
                const int sr = SoapySDRDevice_readStream(
                    sdr, rxStream, buffs, rx_mtu, &flags, &timeNs, TIMEOUT_US);
                if (sr <= 0) {
                    continue;
                }

                if (paused.load()) {
                    continue;
                }

                accum.insert(accum.end(), block.begin(), block.begin() + static_cast<size_t>(sr) * 2);
                if (accum.size() >= 2 * rx_mtu) {
                    const uint64_t id = rx_blocks.fetch_add(1) + 1;
                    ProcessedFrame frame = process_iq_block(accum, extract_pkt.load(), id);
                    {
                        std::lock_guard<std::mutex> lk(data_mutex);
                        latest_raw = accum;
                        latest_frame = std::move(frame);
                    }
                    accum.clear();
                }
            }
        });
    }

    install_signal_handlers();

    bool done = false;
    bool ui_paused = false;
    bool ui_extract = true;
    bool show_all_mf_constellation = true;
    float ui_gain = static_cast<float>(RX_GAIN);
    std::string status_msg;
    int rendered_with_data = 0;

    while (!done && running) {
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            ImGui_ImplSDL2_ProcessEvent(&event);
            if (event.type == SDL_QUIT) {
                done = true;
            }
            if (event.type == SDL_WINDOWEVENT &&
                event.window.event == SDL_WINDOWEVENT_CLOSE &&
                event.window.windowID == SDL_GetWindowID(window)) {
                done = true;
            }
        }

        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplSDL2_NewFrame();
        ImGui::NewFrame();

        // Копия текущего кадра под блокировкой
        ProcessedFrame frame;
        {
            std::lock_guard<std::mutex> lk(data_mutex);
            frame = latest_frame;
        }

        // Главное окно на всю область SDL
        ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
        ImGui::SetNextWindowSize(io.DisplaySize, ImGuiCond_Always);
        ImGui::Begin("Adalm-Pluto RX Monitor", nullptr,
                     ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoTitleBar);

        // Верхняя панель управления
        if (file_mode) {
            ImGui::Text("Режим: PCM-файл (%s)", pcm_path.c_str());
        } else {
            ImGui::Text("Устройство: %s (%s) | RX: %.3f МГц | Fs: %.1f МГц | Блоков: %llu",
                        cfg.sdr_id, cfg.uri, cfg.rx_freq / 1e6, SAMPLE_RATE / 1e6,
                        static_cast<unsigned long long>(rx_blocks.load()));
        }

        ImGui::Separator();

        if (!file_mode) {
            if (ImGui::Checkbox("Пауза", &ui_paused)) {
                paused.store(ui_paused);
            }
            ImGui::SameLine();
            ImGui::SetNextItemWidth(180.0f);
            if (ImGui::SliderFloat("RX Gain (дБ)", &ui_gain, 0.0f, 73.0f, "%.1f")) {
                desired_gain.store(ui_gain);
                gain_dirty.store(true);
            }
            ImGui::SameLine();
            if (ImGui::Button("Сохранить в PCM")) {
                std::vector<int16_t> snap;
                {
                    std::lock_guard<std::mutex> lk(data_mutex);
                    snap = latest_raw;
                }
                const std::string out_name = std::string(cfg.sdr_id) + "_rxdata.pcm";
                if (!snap.empty() && save_pcm_file(out_name, snap)) {
                    status_msg = "Сохранено в " + out_name;
                } else {
                    status_msg = "Ошибка сохранения PCM";
                }
            }
            ImGui::SameLine();
        }

        if (ImGui::Checkbox("Выделять пакет", &ui_extract)) {
            extract_pkt.store(ui_extract);
            if (file_mode) {
                std::lock_guard<std::mutex> lk(data_mutex);
                latest_frame = process_iq_block(latest_raw, ui_extract, latest_frame.frame_id + 1);
                frame = latest_frame;
            }
        }
        ImGui::SameLine();
        ImGui::Checkbox("Показать все отсчёты СФ на созвездии", &show_all_mf_constellation);

        ImGui::Text("Сырой сигнал: RMS=%.1f, Peak=%.1f | Пакет: %zu сэмплов | Смещение пиков: %d / %zu | Символов: %zu",
                    frame.raw_rms, frame.raw_peak, frame.packet_len,
                    frame.best_offset, SAMPLES_PER_SYMBOL, frame.sym_i.size());
        if (!status_msg.empty()) {
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(0.4f, 1.0f, 0.4f, 1.0f), "| %s", status_msg.c_str());
        }

        ImGui::Separator();

        // Сетка графиков: слева сырой сигнал I/Q, справа созвездие
        const ImVec2 avail = ImGui::GetContentRegionAvail();
        const float left_w = avail.x * 0.56f;
        const float right_w = avail.x - left_w - 8.0f;

        ImGui::BeginChild("LeftPlot", ImVec2(left_w, avail.y), false);
        {
            if (ImPlot::BeginPlot("Сырой сигнал с Adalm-Pluto (I / Q)", ImVec2(-1, -1))) {
                ImPlot::SetupAxes("Отсчёты", "Амплитуда (CS16)", ImPlotAxisFlags_AutoFit, ImPlotAxisFlags_AutoFit);
                if (!frame.raw_i.empty()) {
                    const int cnt = static_cast<int>(frame.raw_i.size());
                    ImPlot::PlotLine("I (Real)", frame.raw_i.data(), cnt);
                    ImPlot::PlotLine("Q (Imag)", frame.raw_q.data(), cnt);
                }
                ImPlot::EndPlot();
            }
        }
        ImGui::EndChild();

        ImGui::SameLine();

        ImGui::BeginChild("RightPlot", ImVec2(right_w, avail.y), false);
        {
            if (ImPlot::BeginPlot("Диаграмма созвездия I/Q (после СФ)", ImVec2(-1, -1), ImPlotFlags_Equal)) {
                ImPlot::SetupLegend(ImPlotLocation_NorthWest);
                ImPlot::SetupAxes("I (норм.)", "Q (норм.)", ImPlotAxisFlags_None, ImPlotAxisFlags_None);
                ImPlot::SetupAxisLimits(ImAxis_X1, -1.65, 1.65, ImGuiCond_Once);
                ImPlot::SetupAxisLimits(ImAxis_Y1, -1.65, 1.65, ImGuiCond_Once);
                if (show_all_mf_constellation && !frame.mf_i.empty()) {
                    ImPlot::SetNextMarkerStyle(ImPlotMarker_Circle, 2.0f, ImVec4(0.30f, 0.60f, 1.0f, 0.45f),
                                               0.0f, ImVec4(0.30f, 0.60f, 1.0f, 0.45f));
                    ImPlot::PlotScatter("Все отсчёты СФ", frame.mf_i.data(), frame.mf_q.data(),
                                        static_cast<int>(frame.mf_i.size()));
                }
                if (!frame.sym_i.empty()) {
                    ImPlot::SetNextMarkerStyle(ImPlotMarker_Circle, 4.0f, ImVec4(1.0f, 0.28f, 0.28f, 1.0f),
                                               0.0f, ImVec4(1.0f, 0.28f, 0.28f, 1.0f));
                    ImPlot::PlotScatter("Выбранные символы", frame.sym_i.data(), frame.sym_q.data(),
                                        static_cast<int>(frame.sym_i.size()));
                }
                ImPlot::EndPlot();
            }
        }
        ImGui::EndChild();

        ImGui::End();

        // Отрисовка кадра OpenGL
        ImGui::Render();
        const int fb_w = static_cast<int>(io.DisplaySize.x * io.DisplayFramebufferScale.x);
        const int fb_h = static_cast<int>(io.DisplaySize.y * io.DisplayFramebufferScale.y);
        glViewport(0, 0, fb_w, fb_h);
        glClearColor(0.08f, 0.08f, 0.10f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());

        if (!screenshot_path.empty() && frame.frame_id > 0) {
            ++rendered_with_data;
            if (rendered_with_data >= 8) {
                save_framebuffer_ppm(screenshot_path, fb_w, fb_h);
                done = true;
            }
        }

        SDL_GL_SwapWindow(window);
    }

    stop_rx.store(true);
    if (rx_thread.joinable()) {
        rx_thread.join();
    }

    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplSDL2_Shutdown();
    ImPlot::DestroyContext();
    ImGui::DestroyContext();
    SDL_GL_DeleteContext(gl_context);
    SDL_DestroyWindow(window);
    SDL_Quit();

    close_stream(sdr, rxStream);
    if (sdr) {
        SoapySDRDevice_unmake(sdr);
    }
    return EXIT_SUCCESS;
}
