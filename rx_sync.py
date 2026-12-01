from pathlib import Path
import numpy as np
import matplotlib.pyplot as plt

NSPS = 10
BN_TS = 0.01
KP = 0.05  # Подбирается вручную до наиболее чёткого созвездия и попадания в пики
ZETA = np.sqrt(2.0) / 2.0


def find_pcm_file() -> Path:
    """Ищет записанный бинарный файл IQ-отсчётов."""
    for candidate in (Path("build/sdr1_rxdata.pcm"), Path("sdr1_rxdata.pcm")):
        if candidate.exists():
            return candidate
    raise FileNotFoundError("Не найден файл build/sdr1_rxdata.pcm (или sdr1_rxdata.pcm)")


def extract_first_packet(iq: np.ndarray, min_len: int = 500) -> np.ndarray:
    """Выделяет первый целый пакет полезного сигнала, отрезая паузы тишины."""
    env = np.convolve(np.abs(iq), np.ones(64) / 64.0, mode="same")
    threshold = 0.4 * np.max(env)
    active = env > threshold

    edges = np.diff(active.astype(int), prepend=0, append=0)
    starts = np.where(edges == 1)[0]
    ends = np.where(edges == -1)[0]

    for start, end in zip(starts, ends):
        if end - start >= min_len:
            margin = min(32, (end - start) // 10)
            return iq[start + margin : end - margin]

    return iq[: min(len(iq), 4000)]


def gardner_sync(mf_norm: np.ndarray, nsps: int = NSPS, bn_ts: float = BN_TS, kp: float = KP):
    """Выбирает индексы символьных отсчётов методом Гарднера с контурным фильтром."""
    i_sig = mf_norm.real
    q_sig = mf_norm.imag

    theta = (bn_ts / nsps) / (ZETA + (0.25 / ZETA))
    denom = (1.0 + 2.0 * ZETA * theta + theta**2) * kp
    k1 = -4.0 * ZETA * theta / denom
    k2 = -4.0 * (theta**2) / denom

    p2 = 0.0
    tau = 0
    erof = []

    for i in range(nsps, len(i_sig) - 2 * nsps, nsps):
        early = i + tau
        mid = i + nsps // 2 + tau
        late = i + nsps + tau

        err = (i_sig[late] - i_sig[early]) * i_sig[mid] + (q_sig[late] - q_sig[early]) * q_sig[mid]
        p1 = err * k1
        p2 = p2 + p1 + err * k2

        while p2 > 1.0:
            p2 -= 1.0
        while p2 < -1.0:
            p2 += 1.0

        tau = int(round(p2 * nsps))
        erof.append(i + nsps + tau)

    return np.array(erof, dtype=int)


def main() -> None:
    pcm_path = find_pcm_file()
    raw = np.fromfile(pcm_path, dtype=np.int16)
    iq = raw[0::2].astype(np.float64) + 1j * raw[1::2].astype(np.float64)

    packet = extract_first_packet(iq)

    # Согласованный фильтр для прямоугольного импульса длиной NSPS (раздел 0.1.2)
    h = np.ones(NSPS, dtype=np.float64)
    mf = np.convolve(packet, h, mode="valid")

    # RMS-нормализация перед подачей в детектор Гарднера (раздел 0.2.2)
    rms = np.sqrt(np.mean(np.abs(mf) ** 2))
    mf_norm = mf / (rms if rms > 0 else 1.0)

    erof = gardner_sync(mf_norm)
    symbols = mf_norm[erof]

    # Для чистого созвездия отбрасываем первые 20 символов (переходный процесс захвата петли)
    settled = erof[20:] if len(erof) > 40 else erof
    symbols_settled = mf_norm[settled]

    # 1. Временной график после согласованного фильтра с выбранными точками отсчёта
    view_end = min(len(mf_norm), 350)
    mask = erof < view_end

    fig, axes = plt.subplots(3, 1, figsize=(12, 8), sharex=True)
    axes[0].plot(mf_norm.real[:view_end], label="I (после СФ)")
    axes[0].scatter(erof[mask], mf_norm.real[erof[mask]], color="red", zorder=3, label="Символы (erof)")
    axes[0].set_ylabel("I")
    axes[0].set_title("Выбор символьных отсчётов после согласованного фильтра (Гарднер)")
    axes[0].grid(True)
    axes[0].legend()

    axes[1].plot(mf_norm.imag[:view_end], color="orange", label="Q (после СФ)")
    axes[1].scatter(erof[mask], mf_norm.imag[erof[mask]], color="red", zorder=3, label="Символы (erof)")
    axes[1].set_ylabel("Q")
    axes[1].grid(True)
    axes[1].legend()

    axes[2].plot(np.abs(mf_norm[:view_end]), color="green", label="|IQ| (после СФ)")
    axes[2].scatter(erof[mask], np.abs(mf_norm[erof[mask]]), color="red", zorder=3, label="Пики символов")
    axes[2].set_xlabel("Отсчёты")
    axes[2].set_ylabel("|IQ|")
    axes[2].grid(True)
    axes[2].legend()
    plt.tight_layout()

    # 2. Созвездие до (сплошной сигнал после СФ) и после выбора символьных отсчётов
    fig2, (ax1, ax2) = plt.subplots(1, 2, figsize=(11, 5))
    ax1.plot(mf_norm.real, mf_norm.imag, ".", markersize=2, alpha=0.5)
    ax1.set_title("До выбора символов (все отсчёты СФ)")
    ax1.set_xlabel("I")
    ax1.set_ylabel("Q")
    ax1.grid(True)
    ax1.axis("equal")

    ax2.plot(symbols_settled.real, symbols_settled.imag, ".", color="tab:red", markersize=5)
    ax2.set_title("После выбора символов (Гарднер)")
    ax2.set_xlabel("I")
    ax2.set_ylabel("Q")
    ax2.grid(True)
    ax2.axis("equal")

    plt.tight_layout()
    plt.show()


if __name__ == "__main__":
    main()
