"""验证京东语音 WebSocket 握手、默认配置和双向 Opus 配置回执。"""

import argparse
import http.client
import json
import ssl
import sys
import time
import uuid
import wave
from pathlib import Path
from urllib.parse import urlencode

from websockets.exceptions import ConnectionClosed, InvalidStatus, WebSocketException
from websockets.sync.client import connect

from joyinside_token import TokenError, build_request, read_credential, request_token


class ProbeError(Exception):
    """仅包含可公开的诊断信息。"""


def credentials(path):
    if path is None:
        return (
            read_credential("AccessKey", "JOYINSIDE_ACCESS_KEY_ID"),
            read_credential("SecretKey", "JOYINSIDE_ACCESS_KEY_SECRET", hidden=True),
            read_credential("botId", "JOYINSIDE_BOT_ID"),
        )
    names = ("ACCESS_KEY", "ACCESS_KEY_SECRET", "BOT_ID")
    values = {}
    for line in path.read_text(encoding="utf-8-sig").splitlines():
        name, sep, value = line.partition("=")
        name = name.strip()
        if name not in names or not sep:
            continue
        value = value.strip()
        if len(value) >= 2 and value[0] == value[-1] and value[0] in ("'", '"'):
            value = value[1:-1]
        if name in values or not value.strip() or value != value.strip():
            raise ProbeError(f"请检查凭据文件中的 {name}")
        values[name] = value
    for name in names:
        if name not in values:
            raise ProbeError(f"凭据文件缺少 {name}")
    return tuple(values[name] for name in names)


def parse_message(message):
    try:
        event = json.loads(message)
    except (ValueError, RecursionError):
        raise ProbeError("京东下行文本无法解析为 JSON") from None
    if not isinstance(event, dict) or type(event.get("code")) is not int:
        raise ProbeError("京东下行消息缺少业务码")
    if event["code"] != 200:
        raise ProbeError(f"京东语音服务返回 code={event['code']}")
    return event


def receive_event(ws, expected, request_id):
    deadline = time.monotonic() + 15
    while True:
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise ProbeError(f"等待 {expected} 超时")
        try:
            message = ws.recv(timeout=remaining)
        except TimeoutError:
            raise ProbeError(f"等待 {expected} 超时") from None
        if not isinstance(message, str):
            continue
        event = parse_message(message)
        content = event.get("content")
        if event.get("contentType") != "EVENT" or not isinstance(content, dict):
            continue
        if content.get("eventType") == "REPEAT_CLIENT_SESSION":
            raise ProbeError("设备出现重复连接 REPEAT_CLIENT_SESSION")
        if content.get("eventType") != expected:
            continue
        if event.get("requestId") != request_id:
            raise ProbeError(f"{expected} 的 requestId 与本次连接不符")
        data = content.get("eventData")
        if not isinstance(data, dict):
            raise ProbeError(f"{expected} 缺少 eventData")
        return data


def audio_round(ws, request_id, input_wav, reply_wav):
    from joyinside_opus import FRAME_MS, SAMPLE_RATE, OpusDecoder, encode_wav

    packets = 0
    sent_bytes = 0
    for packet in encode_wav(input_wav):
        ws.send(packet)
        packets += 1
        sent_bytes += len(packet)
        time.sleep(FRAME_MS / 1000)
    ws.send(json.dumps({
        "mid": str(uuid.uuid4()), "contentType": "EVENT",
        "content": {"eventType": "CLIENT_AUDIO_FINISH"},
    }))
    print(f"TX Opus packets={packets} bytes={sent_bytes} durationMs={packets * FRAME_MS}")

    decoder = OpusDecoder()
    pcm = bytearray()
    received = 0
    received_bytes = 0
    asr = ""
    answer = []
    tts_done = False
    round_done = False
    deadline = time.monotonic() + 60
    while not (tts_done and round_done):
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise ProbeError("等待语音轮次完成超时")
        message = ws.recv(timeout=remaining)
        if isinstance(message, bytes):
            pcm.extend(decoder.decode(message))
            received += 1
            received_bytes += len(message)
            continue
        event = parse_message(message)
        if event.get("requestId") != request_id:
            raise ProbeError("语音回包的 requestId 与本次连接不符")
        kind = event.get("contentType")
        content = event.get("content")
        if not isinstance(content, dict):
            continue
        if kind == "ASR" and content.get("textType") == "IS_FINAL":
            asr = content.get("text", "")
        if kind == "AGENT" and isinstance(content.get("content"), str):
            answer.append(content["content"])
        if kind == "EVENT":
            name = content.get("eventType")
            if name in ("EMPTY_CONTENT", "REPEAT_CLIENT_SESSION", "USER_AUDIT_FAIL"):
                raise ProbeError(f"语音轮次未完成 {name}")
            tts_done |= name == "TTS_COMPLETE"
            round_done |= name == "COMPLETE"
    if not isinstance(asr, str) or not asr.strip() or not received:
        raise ProbeError("语音轮次缺少最终识别文字或下行 Opus 音频")
    pcm.extend(decoder.finish())
    if not pcm or not any(pcm):
        raise ProbeError("下行 Opus 解码结果为空或全为零")
    with reply_wav.open("xb") as dest, wave.open(dest, "wb") as wav:
        wav.setparams((1, 2, SAMPLE_RATE, 0, "NONE", "not compressed"))
        wav.writeframes(pcm)
    print("ASR", asr)
    print("AGENT", "".join(answer))
    print(f"PASS TTS Opus packets={received} bytes={received_bytes} decodedSeconds={len(pcm)/(2*SAMPLE_RATE):.2f}")


def run_probe(bot_id, token, input_wav=None, reply_wav=None):
    request_id = str(uuid.uuid4())
    params = {
        "botId": bot_id,
        "sessionId": f"{bot_id}_{uuid.uuid4().hex}",
        "requestId": request_id,
        "uid": str(uuid.uuid4()),
    }
    if input_wav:
        params["needManualCall"] = "true"
    query = urlencode(params)
    with connect(
        f"wss://ws.joyinside.com/soulmate/voiceChat/v1?{query}",
        additional_headers={"Authorization": f"Bearer {token}"},
        ssl=ssl.create_default_context(), proxy=None, compression=None,
        open_timeout=15, close_timeout=3,
    ) as ws:
        if ws.response.status_code != 101:
            raise ProbeError(f"语音 WebSocket 握手 HTTP {ws.response.status_code}")
        print("WS HTTP 101")
        receive_event(ws, "CFG_BOT_EVENT", request_id)
        print("RX CFG_BOT_EVENT code=200")
        opus = {"codec": "opus", "sampleRate": "16000"}
        audio_config = {
            "binary": True,
            "input": opus,
            "output": {**opus, "frameSizeMs": "60"},
        }
        update = {
            "mid": str(uuid.uuid4()),
            "contentType": "EVENT",
            "content": {
                "eventType": "CLIENT_VOICE_CHAT_UPDATE",
                "eventData": {"audio": audio_config},
            },
        }
        ws.send(json.dumps(update))
        print("TX CLIENT_VOICE_CHAT_UPDATE")
        data = receive_event(ws, "SERVER_VOICE_CHAT_UPDATED", request_id)
        audio = data.get("audio")
        if not isinstance(audio, dict):
            raise ProbeError("配置回执缺少 audio")
        for direction in ("input", "output"):
            fmt = audio.get(direction)
            if not isinstance(fmt, dict) or fmt.get("codec") != "opus" or str(fmt.get("sampleRate")) != "16000":
                raise ProbeError(f"配置回执的 {direction} 未确认 Opus 16000 Hz")
            if fmt.get("binary", audio.get("binary")) is not True:
                raise ProbeError(f"配置回执的 {direction} 未确认二进制传输")
        if str(audio["output"].get("frameSizeMs")) != "60":
            raise ProbeError("配置回执未确认下行 Opus 帧长 60 ms")
        print("PASS SERVER_VOICE_CHAT_UPDATED code=200 input=opus/16000 output=opus/16000 frameSizeMs=60 binary=true")
        if input_wav:
            audio_round(ws, request_id, input_wav, reply_wav)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--credentials-file", type=Path, help="本地 UTF-8 KEY=VALUE 文件")
    parser.add_argument("--input-wav", type=Path, help="将指定的 16 kHz 单声道 WAV 压缩为 Opus，上传一轮对话")
    parser.add_argument("--reply-wav", type=Path, help="将京东下行 Opus 解码为本地试听文件，需使用新文件名")
    args = parser.parse_args()
    if bool(args.input_wav) != bool(args.reply_wav):
        parser.error("--input-wav 与 --reply-wav 需一起指定")
    if args.reply_wav and (args.reply_wav.exists() or not args.reply_wav.parent.is_dir()):
        parser.error("请在现有目录中指定新的 --reply-wav 文件名")
    try:
        access_key, secret_key, bot_id = credentials(args.credentials_file)
        token = request_token(build_request(access_key, secret_key, bot_id))
        print("TOKEN HTTP 200 code=0")
        run_probe(bot_id, token["accessToken"], args.input_wav, args.reply_wav)
    except (TokenError, ProbeError) as exc:
        print(f"FAIL {exc}", file=sys.stderr)
    except InvalidStatus as exc:
        print(f"FAIL 语音 WebSocket 握手 HTTP {exc.response.status_code}", file=sys.stderr)
    except ConnectionClosed as exc:
        code = exc.rcvd.code if exc.rcvd else 1006
        print(f"FAIL 等待回执时连接关闭 close={code}", file=sys.stderr)
    except (OSError, WebSocketException, http.client.HTTPException, ValueError, wave.Error, ImportError) as exc:
        print(f"FAIL {type(exc).__name__}", file=sys.stderr)
    except (KeyboardInterrupt, EOFError):
        print("FAIL 输入已中止", file=sys.stderr)
    else:
        return 0
    return 1


if __name__ == "__main__":
    sys.exit(main())
