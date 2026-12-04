"""京东语音联调用的单声道裸 Opus 包编解码。"""

import wave

import av


SAMPLE_RATE = 16_000
FRAME_MS = 60
FRAME_SAMPLES = SAMPLE_RATE * FRAME_MS // 1000


def encode_wav(path):
    """将 16 kHz 单声道 16 位 WAV 编码为每包 60 ms 的裸 Opus。"""
    with wave.open(str(path), "rb") as wav:
        if (wav.getframerate(), wav.getnchannels(), wav.getsampwidth()) != (SAMPLE_RATE, 1, 2):
            raise ValueError("输入 WAV 需为 16 kHz、单声道、16 位 PCM")
        remaining = wav.getnframes()
        if remaining == 0:
            raise ValueError("输入 WAV 为空")
        encoder = av.CodecContext.create("libopus", "w")
        encoder.sample_rate = SAMPLE_RATE
        encoder.layout = "mono"
        encoder.format = "s16"
        encoder.bit_rate = 32_000
        encoder.options = {"application": "voip", "frame_duration": str(FRAME_MS), "vbr": "off"}
        encoder.open()
        while remaining:
            samples = min(FRAME_SAMPLES, remaining)
            pcm = wav.readframes(samples)
            if len(pcm) != samples * 2:
                raise ValueError("输入 WAV 与文件头声明的长度不符")
            remaining -= samples
            frame = av.AudioFrame(format="s16", layout="mono", samples=FRAME_SAMPLES)
            frame.sample_rate = SAMPLE_RATE
            frame.planes[0].update(pcm.ljust(FRAME_SAMPLES * 2, b"\x00"))
            for packet in encoder.encode(frame):
                yield _upload_packet(packet)
        # libopus 有编码延时，最后一次 flush 才会输出缓存的句尾。
        for packet in encoder.encode(None):
            yield _upload_packet(packet)


def _upload_packet(packet):
    if not 0 < packet.size <= 480:
        raise ValueError("上行 Opus 包长度超出京东 1 至 480 字节限制")
    return bytes(packet)


class OpusDecoder:
    """每个对象负责一条连续 Opus 音频流，返回单声道 s16le 采样。"""

    def __init__(self):
        self.decoder = av.CodecContext.create("libopus", "r")
        self.decoder.layout = "mono"
        self.decoder.open()
        self.resampler = av.AudioResampler(format="s16", layout="mono", rate=SAMPLE_RATE)

    def _pcm(self, frame):
        return b"".join(
            bytes(output.planes[0])[:output.samples * 2]
            for output in self.resampler.resample(frame)
        )

    def decode(self, packet):
        if not packet:
            raise ValueError("收到空 Opus 包")
        return b"".join(self._pcm(frame) for frame in self.decoder.decode(av.Packet(packet)))

    def finish(self):
        tail = b"".join(self._pcm(frame) for frame in self.decoder.decode(None))
        return tail + self._pcm(None)
