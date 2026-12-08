from pathlib import Path
import numpy as np
import matplotlib.pyplot as plt

NSPS = 10


def find_pcm_file() -> Path:
    """Ищет записанный бинарный файл IQ-отсчётов."""
    for candidate in (Path("build/sdr1_rxdata.pcm"), Path("sdr1_rxdata.pcm")):
        if candidate.exists():
            return candidate
    raise FileNotFoundError("Не найден файл build/sdr1_rxdata.pcm (или sdr1_rxdata.pcm)")


def extract_first_packet(iq: np.ndarray, min_len: int = 2000) -> np.ndarray:
    """Выделяет первый целый пакет полезного сигнала, отрезая паузы тишины."""
    env = np.convolve(np.abs(iq), np.ones(64) / 64.0, mode="same")
    low = np.percentile(env, 15)
    high = np.percentile(env, 95)
    threshold = low + 0.45 * (high - low)
    active = env > threshold

    edges = np.diff(active.astype(int), prepend=0, append=0)
    starts = np.where(edges == 1)[0]
    ends = np.where(edges == -1)[0]

    for min_pkt in (min_len, 500):
        for start, end in zip(starts, ends):
            if end - start >= min_pkt:
                margin = min(32, (end - start) // 10)
                return iq[start + margin : end - margin]

    return iq[: min(len(iq), 4000)]


def select_symbol_indices(mf_norm: np.ndarray, nsps: int = NSPS) -> np.ndarray:
    """Находит оптимальное смещение фазы (0..nsps-1) по максимуму средней амплитуды после СФ."""
    mags = np.abs(mf_norm)
    best_offset = max(range(nsps), key=lambda off: float(np.mean(mags[off::nsps])))
    return np.arange(best_offset, len(mf_norm), nsps, dtype=int)


def main() -> None:
    pcm_path = find_pcm_file()
    raw = np.fromfile(pcm_path, dtype=np.int16)
    n = len(raw) // 2
    iq = raw[0 : 2 * n : 2].astype(np.float64) + 1j * raw[1 : 2 * n : 2].astype(np.float64)

    packet = extract_first_packet(iq)

    # Согласованный фильтр для прямоугольного импульса длиной NSPS
    h = np.ones(NSPS, dtype=np.float64)
    mf = np.convolve(packet, h, mode="valid")

    # RMS-нормализация после согласованного фильтра
    rms = np.sqrt(np.mean(np.abs(mf) ** 2))
    mf_norm = mf / (rms if rms > 0 else 1.0)

    # Выбор символьных отсчётов (каждый NSPS-й отсчёт в вершинах пиков)
    sym_idx = select_symbol_indices(mf_norm, NSPS)
    symbols = mf_norm[sym_idx]

    # Созвездие до (все отсчёты СФ) и после выбора символьных отсчётов
    fig, (ax1, ax2) = plt.subplots(1, 2, figsize=(11, 5))
    ax1.plot(mf_norm.real, mf_norm.imag, ".", markersize=2, alpha=0.5)
    ax1.set_title("До выбора символов (все отсчёты СФ)")
    ax1.set_xlabel("I")
    ax1.set_ylabel("Q")
    ax1.grid(True)
    ax1.axis("equal")

    ax2.plot(symbols.real, symbols.imag, ".", color="tab:red", markersize=5)
    ax2.set_title("После выбора символьных отсчётов")
    ax2.set_xlabel("I")
    ax2.set_ylabel("Q")
    ax2.grid(True)
    ax2.axis("equal")

    plt.tight_layout()
    plt.show()


if __name__ == "__main__":
    main()
