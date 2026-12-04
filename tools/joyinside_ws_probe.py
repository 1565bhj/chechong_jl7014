"""验证京东语音 WebSocket 握手、默认配置和双向 Opus 配置回执。"""

import argparse
import http.client
import json
import ssl
import sys
import time
import uuid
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
        try:
            event = json.loads(message)
        except (ValueError, RecursionError):
            raise ProbeError("京东下行文本无法解析为 JSON") from None
        if not isinstance(event, dict) or type(event.get("code")) is not int:
            raise ProbeError("京东下行消息缺少业务码")
        if event["code"] != 200:
            raise ProbeError(f"等待 {expected} 时京东返回 code={event['code']}")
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


def run_probe(bot_id, token):
    request_id = str(uuid.uuid4())
    query = urlencode({
        "botId": bot_id,
        "sessionId": f"{bot_id}_{uuid.uuid4().hex}",
        "requestId": request_id,
        "uid": str(uuid.uuid4()),
    })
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


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--credentials-file", type=Path, help="本地 UTF-8 KEY=VALUE 文件")
    args = parser.parse_args()
    try:
        access_key, secret_key, bot_id = credentials(args.credentials_file)
        token = request_token(build_request(access_key, secret_key, bot_id))
        print("TOKEN HTTP 200 code=0")
        run_probe(bot_id, token["accessToken"])
    except (TokenError, ProbeError) as exc:
        print(f"FAIL {exc}", file=sys.stderr)
    except InvalidStatus as exc:
        print(f"FAIL 语音 WebSocket 握手 HTTP {exc.response.status_code}", file=sys.stderr)
    except ConnectionClosed as exc:
        code = exc.rcvd.code if exc.rcvd else 1006
        print(f"FAIL 等待回执时连接关闭 close={code}", file=sys.stderr)
    except (OSError, WebSocketException, http.client.HTTPException, UnicodeError) as exc:
        print(f"FAIL {type(exc).__name__}", file=sys.stderr)
    except (KeyboardInterrupt, EOFError):
        print("FAIL 输入已中止", file=sys.stderr)
    else:
        return 0
    return 1


if __name__ == "__main__":
    sys.exit(main())
