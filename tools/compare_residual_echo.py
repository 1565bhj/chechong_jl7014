"""用 JL7014 数字播报实验的 WAV 生成残余回声抑制试听对照。"""

import argparse
from pathlib import Path
import wave

import numpy as np

from mic_log_to_wav import SAMPLE_RATE, write_wav


SAMPLES = 6 * SAMPLE_RATE
FRAME = 512
HOP = 128
WINDOW = np.sqrt(np.hanning(FRAME + 1)[:-1])
FREQ_KERNEL = np.array([1, 2, 3, 2, 1]) / 9


def read_capture(path):
    with wave.open(str(path), "rb") as wav:
        if wav.getparams()[:4] != (1, 2, SAMPLE_RATE, SAMPLES):
            raise ValueError(f"{path} 应为单声道、16 位、16 kHz、6 秒的 PCM WAV")
        pcm = wav.readframes(SAMPLES)
    if len(pcm) != SAMPLES * 2:
        raise ValueError(f"{path} 的采样数据不完整")
    return np.frombuffer(pcm, dtype="<i2").astype(float)


def spectrum(samples):
    padded = np.pad(samples, (FRAME - HOP, FRAME))
    frames = np.lib.stride_tricks.sliding_window_view(padded, FRAME)[::HOP]
    return np.fft.rfft(frames * WINDOW)


def smoothed_power(bins):
    power = np.abs(bins) ** 2
    previous = np.zeros(power.shape[1])
    for i, row in enumerate(power):
        previous = 0.65 * previous + 0.35 * row
        power[i] = np.convolve(previous, FREQ_KERNEL, mode="same")
    return power


def calibrate(mic, reference):
    mic_power = smoothed_power(spectrum(mic))
    ref_power = smoothed_power(spectrum(reference))
    # These times are specific to the six-second far-end-only digit capture.
    time = np.arange(len(mic_power)) * HOP / SAMPLE_RATE
    quiet = (time >= 5.25) & (time < 5.95)
    playing = (time >= 0.50) & (time < 4.72)
    mic_floor = mic_power[quiet].mean(axis=0)
    ref_floor = ref_power[quiet].mean(axis=0)
    echo_power = np.maximum(mic_power[playing].mean(axis=0) - mic_floor, 0)
    ratio = echo_power / np.maximum(ref_power[playing].mean(axis=0), 1)
    return ratio, mic_floor, ref_floor


def enhanced_gain(output_power, echo_power, mic_floor):
    tail = echo_power.copy()
    for i in range(1, len(tail)):
        tail[i] = np.maximum(tail[i], 0.85 * tail[i - 1])

    # Excess energy in any speech band can belong to the person interrupting.
    frequencies = np.fft.rfftfreq(FRAME, 1 / SAMPLE_RATE)
    excess = np.zeros(len(tail))
    for low, high in ((250, 500), (500, 1000), (1000, 2000), (2000, 4000)):
        band = (frequencies >= low) & (frequencies < high)
        observed = output_power[:, band].sum(axis=1)
        expected = tail[:, band].sum(axis=1) + 2 * mic_floor[band].sum() + 1
        excess = np.maximum(excess, observed / expected)

    protection = np.clip((10 * np.log10(np.maximum(excess, 1e-10)) - 1) / 6, 0, 1)
    for i in range(1, len(protection)):
        protection[i] = max(protection[i], 0.88 * protection[i - 1])
    protection = protection[:, None]
    strength = 5 * (1 - protection) + protection
    minimum = 0.025 * (1 - protection) + 0.125 * protection
    return np.maximum(minimum, 1 - strength * tail / np.maximum(output_power, 1))


def protect_speech_ending(gain, output_power, tail, mic_floor, excess, frequencies):
    # Three consecutive 8 ms hops confirm local speech. For one second after
    # confirmation, weaker syllables can still qualify in individual bands.
    hop_seconds = HOP / SAMPLE_RATE
    age = float("inf")
    strong_hops = 0
    weight = 0.0
    phrase = np.empty(len(excess))
    for i, level in enumerate(excess):
        strong_hops = strong_hops + 1 if level >= 6 else 0
        age = 0.0 if strong_hops >= 3 else age + hop_seconds
        target = np.clip((1.12 - age) / 0.12, 0, 1)
        weight = min(weight + 0.25, target)
        phrase[i] = weight

    # Only restore bins with evidence above both estimated echo and room noise.
    clean_gain = np.maximum(0, 1 - 2 * tail / np.maximum(output_power, 1)) ** 2
    edges = (150, 350, 600, 1000, 1500, 2500, 4000)
    for low, high in zip(edges, edges[1:]):
        band = (frequencies >= low) & (frequencies < high)
        observed = output_power[:, band].sum(axis=1)
        expected = tail[:, band].sum(axis=1) + 2 * mic_floor[band].sum() + 1
        band_excess = 10 * np.log10(np.maximum(observed / expected, 1e-10))
        support = np.clip((band_excess + 1) / 4, 0, 1)
        for i in range(1, len(support)):
            support[i] = max(support[i], 0.86 * support[i - 1])
        recovery = np.maximum(clean_gain[:, band] - gain[:, band], 0)
        gain[:, band] += (phrase * support)[:, None] * recovery
    return gain


def aggressive_gain(output_power, echo_power, mic_floor, *, protect_endings=False):
    tail = echo_power.copy()
    for i in range(1, len(tail)):
        tail[i] = np.maximum(tail[i], 0.95 * tail[i - 1])

    # A broadband decision also suppresses residual echo in spectral gaps.
    frequencies = np.fft.rfftfreq(FRAME, 1 / SAMPLE_RATE)
    band = (frequencies >= 150) & (frequencies < 4000)
    echo = tail[:, band].sum(axis=1)
    noise = 2 * mic_floor[band].sum() + 1
    excess = 10 * np.log10(
        np.maximum(output_power[:, band].sum(axis=1) / (echo + noise), 1e-10)
    )
    protection = np.clip(excess / 6, 0, 1)
    for i in range(1, len(protection)):
        protection[i] = max(protection[i], 0.96 * protection[i - 1])

    # Reference energy controls the gate. With zero reference the gain is one.
    activity = np.clip(echo / noise, 0, 1)
    gate = 1 - activity * (1 - protection)
    spectral = np.maximum(0.001, 1 - 8 * tail / np.maximum(output_power, 1))
    gain = (0.001 + (spectral - 0.001) * gate[:, None]) ** 2
    if protect_endings:
        return protect_speech_ending(gain, output_power, tail, mic_floor, excess, frequencies)
    return gain


def reconstruct(bins, gain):
    length = (len(bins) - 1) * HOP + FRAME
    output = np.zeros(length)
    normalizer = np.zeros(length)
    for i, frame in enumerate(np.fft.irfft(bins * gain)):
        region = slice(i * HOP, i * HOP + FRAME)
        output[region] += frame * WINDOW
        normalizer[region] += WINDOW ** 2
    region = slice(FRAME - HOP, FRAME - HOP + SAMPLES)
    return np.rint(output[region] / normalizer[region]).clip(-32768, 32767).astype("<i2")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("calibration_mic", type=Path, help="先前仅播数字轮的 MIC0")
    parser.add_argument("calibration_pg8", type=Path, help="与标定 MIC0 同轮的原始 PG8")
    parser.add_argument("board_aec", type=Path, help="本轮板端 ×8 AEC 输出")
    parser.add_argument("pg8", type=Path, help="与板端输出同轮的原始 PG8")
    parser.add_argument("output", type=Path, help="新建的上一版 / 本版试听 WAV")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument(
        "--aggressive", action="store_true", help="生成第二版 / 强抑制第三版对照"
    )
    mode.add_argument(
        "--protect-endings", action="store_true", help="生成强抑制第三版 / 句尾保护第四版对照"
    )
    args = parser.parse_args()
    try:
        ratio, mic_floor, ref_floor = calibrate(
            read_capture(args.calibration_mic), read_capture(args.calibration_pg8)
        )
        bins = spectrum(read_capture(args.board_aec))
        output_power = smoothed_power(bins)
        ref_power = smoothed_power(spectrum(read_capture(args.pg8)))
        echo_power = np.maximum(ref_power - ref_floor, 0) * ratio
        if args.protect_endings:
            previous = aggressive_gain(output_power, echo_power, mic_floor)
            enhanced = aggressive_gain(output_power, echo_power, mic_floor, protect_endings=True)
        elif args.aggressive:
            previous = enhanced_gain(output_power, echo_power, mic_floor)
            enhanced = aggressive_gain(output_power, echo_power, mic_floor)
        else:
            previous = np.maximum(0.125, 1 - echo_power / np.maximum(output_power, 1))
            enhanced = enhanced_gain(output_power, echo_power, mic_floor)
        silence = bytes((3 * SAMPLE_RATE // 4) * 2)
        pcm = reconstruct(bins, previous).tobytes() + silence + reconstruct(bins, enhanced).tobytes()
        write_wav(args.output, pcm)
    except (OSError, ValueError, wave.Error, EOFError) as exc:
        parser.exit(1, f"{exc}\n")


if __name__ == "__main__":
    main()
