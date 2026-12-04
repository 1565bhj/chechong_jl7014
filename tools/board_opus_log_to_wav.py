"""校验从 JL7014 串口导出的裸 Opus 包，并解码为 16 kHz 单声道 WAV。"""

import argparse
import re
import sys
import zlib
from pathlib import Path

from joyinside_opus import OpusDecoder
from mic_log_to_wav import log_encoding, write_wav


RECORD = re.compile(r"\[OPUS\] (BEGIN|DATA|END|ABORT)\b(.*)")


def recover(log, output, session):
    active = False
    complete = False
    decoded = bytearray()
    with log.open(encoding=log_encoding(log)) as source:
        for line_number, line in enumerate(source, 1):
            match = RECORD.search(line)
            if not match:
                continue
            kind, body = match.groups()
            fields = dict(re.findall(r"(\w+)=(\S+)", body))
            if session is not None and fields["id"] != str(session):
                continue
            if kind == "BEGIN":
                if active or complete:
                    raise ValueError("日志包含多段录音，请按一次开机分开保存，并用 --id 选择录音")
                if int(fields["rate"]) != 16000 or int(fields["samples"]) <= 0:
                    raise ValueError("录音格式错误")
                expected_samples = int(fields["samples"])
                capture_id = fields["id"]
                packet_count = sample_count = byte_count = crc = 0
                decoder = OpusDecoder()
                active = True
                continue
            if kind == "ABORT":
                raise ValueError(f"板端中止录音，日志第 {line_number} 行")
            if not active or fields["id"] != capture_id:
                raise ValueError(f"日志第 {line_number} 行缺少对应的 BEGIN")
            if kind == "DATA":
                packet = bytes.fromhex(fields["hex"])
                if int(fields["seq"]) != packet_count or not 0 < len(packet) <= 480 or len(packet) != int(fields["bytes"]):
                    raise ValueError(f"日志第 {line_number} 行的包序号或长度不符")
                points = int(fields["samples"])
                if points != 320 or sample_count + points > expected_samples:
                    raise ValueError(f"日志第 {line_number} 行的 20 ms 采样数不符")
                decoded.extend(decoder.decode(packet))
                crc = zlib.crc32(packet, crc)
                packet_count += 1
                byte_count += len(packet)
                sample_count += points
                continue
            if (int(fields["packets"]), int(fields["bytes"]), int(fields["samples"]),
                    int(fields["crc32"], 16)) != (packet_count, byte_count, sample_count, crc):
                raise ValueError("END 包数、字节数、采样数或 CRC32 不符")
            decoded.extend(decoder.finish())
            if sample_count != expected_samples or len(decoded) != 2 * expected_samples:
                raise ValueError("解码后的总时长与录音不符")
            active = False
            complete = True
    if not complete:
        raise ValueError("缺少完整的 BEGIN / DATA / END 记录")
    write_wav(output, decoded)
    print(f"PASS id={capture_id} packets={packet_count} bytes={byte_count} samples={sample_count} crc32={crc:08x}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    parser.add_argument("output", type=Path, help="新的 WAV 文件名")
    parser.add_argument("--id", type=int, help="选择一次开机内的录音编号")
    args = parser.parse_args()
    try:
        recover(args.log, args.output, args.id)
    except (KeyError, ValueError, OSError) as exc:
        print(f"FAIL {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
