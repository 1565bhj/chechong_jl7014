"""从 XCOM 日志恢复 16 kHz 对话麦克风、PG8、AEC 或 AGC 对照录音。"""

import argparse
import codecs
import math
import re
import struct
import sys
import wave
import zlib
from contextlib import ExitStack
from pathlib import Path


RECORD = re.compile(r"\[MIC\]\s+(BEGIN|DATA|END)\b\s*(.*)")
BEGIN = re.compile(
    r"id=(\d+) rate=(\d+) samples=(\d+)"
    r"(?: channels=2 order=(?P<pair>mic0,pg8)"
    r"(?: tone_request_frame=(?P<request_frame>\d+) tone_ms=(?P<tone_ms>\d+))?"
    r"| channels=2 order=(?P<live>mic0,aec) aec_ref_gain=8 postfilter=v4"
    r"| channels=2 order=(?P<agc>v4,agc) aec_ref_gain=8 postfilter=v4 agc=jl"
    r"| channels=3 order=(?P<triple>mic0,pg8,aec)"
    r"(?: aec_ref_gain=(?P<ref_gain>8)(?: postfilter=(?P<postfilter>v4))?)?)?", re.ASCII)
DATA = re.compile(r"id=(\d+) offset=(\d+) hex=([0-9a-fA-F]+)", re.ASCII)
END = re.compile(r"id=(\d+) bytes=(\d+) crc32=([0-9a-fA-F]{8})", re.ASCII)
SAMPLE_RATE = 16000


def log_encoding(path):
    # The protocol is ASCII. Latin-1 keeps the markers intact in GBK and UTF-8 logs.
    with path.open("rb") as source:
        prefix = source.read(4)
    if prefix.startswith((codecs.BOM_UTF16_LE, codecs.BOM_UTF16_BE)):
        return "utf-16"
    return "latin-1"


def write_wav(path, pcm):
    # Reserve the filename exclusively before wave writes a header.
    with ExitStack() as cleanup:
        with path.open("xb") as destination:
            cleanup.callback(path.unlink)
            with wave.open(destination, "wb") as wav:
                wav.setparams((1, 2, SAMPLE_RATE, 0, "NONE", "not compressed"))
                wav.writeframes(pcm)
        cleanup.pop_all()


def levels(pcm):
    samples = len(pcm) // 2
    peak = clipped = sum_squares = 0
    for (sample,) in struct.iter_unpack("<h", pcm):
        peak = max(peak, abs(sample))
        clipped += sample in (-32768, 32767)
        sum_squares += sample * sample
    rms = math.sqrt(sum_squares / samples)
    dbfs = 20 * math.log10(rms / 32768) if rms else -math.inf
    return peak, rms, dbfs, clipped


def print_levels(path, pcm, windows=()):
    samples = len(pcm) // 2
    peak, rms, dbfs, clipped = levels(pcm)
    print(f"{path}  {SAMPLE_RATE} Hz, mono, s16le, samples={samples}, "
          f"seconds={samples / SAMPLE_RATE:.3f}, peak={peak}, "
          f"rms={rms:.1f} ({dbfs:.1f} dBFS), clipped={clipped}")
    for label, start, end in windows:
        if 0 <= start < end <= samples:
            peak, _, dbfs, clipped = levels(memoryview(pcm)[2 * start:2 * end])
            print(f"  {label} [{start/SAMPLE_RATE:.3f}, {end/SAMPLE_RATE:.3f}) s: "
                  f"rms={dbfs:.1f} dBFS, peak={peak}, clipped={clipped}")


def save_capture(out_dir, name, pcm, tracks, windows):
    # The slice moves complete 16-bit words; their original little-endian bytes are preserved.
    words = memoryview(pcm).cast("h")
    outputs = []
    with ExitStack() as cleanup:
        for index, track in enumerate(tracks):
            suffix = f"-{track}" if len(tracks) > 1 else ""
            path = out_dir / f"{name}{suffix}.wav"
            samples = words[index::len(tracks)].tobytes()
            write_wav(path, samples)
            cleanup.callback(path.unlink)
            outputs.append((path, samples))
        cleanup.pop_all()
    for path, samples in outputs:
        print_levels(path, samples, windows)


def convert(log_path, out_dir):
    out_dir.mkdir(parents=True, exist_ok=True)
    capture_id = None
    pcm = bytearray()
    sequence = saved = errors = 0
    orphan_reported = False
    expected_bytes = 0

    def report(line_number, reason):
        nonlocal errors
        errors += 1
        print(f"{log_path.name}:{line_number}: {reason}", file=sys.stderr)

    with log_path.open(encoding=log_encoding(log_path), errors="replace") as source:
        for line_number, line in enumerate(source, start=1):
            record = RECORD.search(line)
            if not record:
                continue
            tag, fields = record.groups()
            fields = fields.strip()
            if tag == "BEGIN":
                if capture_id is not None:
                    report(line_number, f"id={capture_id} 缺少 END，已丢弃这次录音")
                sequence += 1   # IDs can restart from the same number after a reboot.
                capture_id = None
                pcm.clear()
                orphan_reported = False
                match = BEGIN.fullmatch(fields)
                if not match:
                    report(line_number, "BEGIN 格式错误")
                    orphan_reported = True
                    continue
                new_id, rate, samples = map(int, match.group(1, 2, 3))
                tracks = (match["pair"] or match["live"] or match["triple"] or "mic0").split(",")
                if match["agc"]:
                    tracks = ["v4-pre-agc", "v4-jl-agc"]
                elif match["live"]:
                    tracks[-1] = "aec-refx8-v4-live"
                elif match["ref_gain"]:
                    tracks[-1] = f"aec-refx{match['ref_gain']}"
                    if match["postfilter"]:
                        tracks[-1] += f"-{match['postfilter']}"
                request_frame, tone_ms = match.group("request_frame", "tone_ms")
                windows = ()
                if rate != SAMPLE_RATE or samples <= 0:
                    report(line_number, f"id={new_id} 采样率或样本数无效")
                    orphan_reported = True
                    continue
                if request_frame is not None:
                    start = int(request_frame)
                    duration = int(tone_ms) * rate // 1000
                    if start >= samples or not duration:
                        report(line_number, f"id={new_id} 测试音请求位置或时长无效")
                        orphan_reported = True
                        continue
                    # These intervals use the request timestamp. Actual playback edges
                    # depend on DAC/amp start-up and can be inspected in the PG8 WAV.
                    end = start + duration
                    windows = (("请求前", start // 4, start * 3 // 4),
                               ("预计播放中段", start + duration * 2 // 5, start + duration * 4 // 5),
                               ("预计播完后", (end + samples) // 2, samples))
                capture_id = new_id
                expected_bytes = samples * len(tracks) * 2
                continue

            if capture_id is None:
                if not orphan_reported:
                    report(line_number, f"遇到 {tag}，前面缺少有效 BEGIN")
                    orphan_reported = True
                continue

            try:
                if tag == "DATA":
                    match = DATA.fullmatch(fields)
                    if not match:
                        raise ValueError("DATA 格式错误")
                    packet_id, offset, hex_data = match.groups()
                    if int(packet_id) != capture_id or int(offset) != len(pcm):
                        raise ValueError(f"DATA 编号或偏移不连续，期望偏移 {len(pcm)}")
                    block = bytes.fromhex(hex_data)
                    if len(pcm) + len(block) > expected_bytes:
                        raise ValueError("DATA 超出 BEGIN 声明长度")
                    pcm.extend(block)
                    continue

                match = END.fullmatch(fields)
                if not match:
                    raise ValueError("END 格式错误")
                end_id, total_bytes, crc = match.groups()
                if int(end_id) != capture_id or int(total_bytes) != len(pcm) or len(pcm) != expected_bytes:
                    raise ValueError(f"编号或长度不符，实际 {len(pcm)}，期望 {expected_bytes} 字节")
                if zlib.crc32(pcm) != int(crc, 16):
                    raise ValueError("CRC32 不符")
                name = f"{log_path.stem}-mic-{sequence:03d}-id{capture_id}"
                save_capture(out_dir, name, pcm, tracks, windows)
                saved += 1
            except FileExistsError as error:
                report(line_number, f"文件已存在：{error.filename}")
            except (ValueError, OSError, wave.Error, struct.error) as error:
                report(line_number, f"id={capture_id}：{error}")
            capture_id = None
            pcm.clear()
            orphan_reported = True

    if capture_id is not None:
        report(line_number, f"id={capture_id} 到文件末尾仍缺少 END")
    if sequence == 0 and errors == 0:
        report(1, "没有找到 [MIC] BEGIN，请导出文本模式的完整接收日志")
    print(f"已恢复 {saved} 段录音，发现 {errors} 个问题。")
    return 1 if errors else 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path, help="串口助手保存的接收文本")
    parser.add_argument("--out-dir", type=Path, help="WAV 输出目录，默认为日志所在目录")
    args = parser.parse_args()
    try:
        return convert(args.log, args.out_dir or args.log.parent)
    except (OSError, ValueError) as error:
        print(error, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
