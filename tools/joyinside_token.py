"""用已注册的 botId 验证京东 JoyInside 设备 Token 签发。"""

import argparse
import getpass
import hmac
import http.client
import json
import os
import ssl
import sys
import time
import uuid
import warnings


HOST = "api.joyinside.com"
ERROR_HINTS = {
    1001: "核对请求必填参数",
    1002: "核对接口版本 V2",
    1003: "同步电脑时钟后重试",
    1004: "核对设备是否已注册、botId 是否正确",
    1005: "核对 AccessKey 和配套的 SecretKey",
    1006: "京东服务异常，请稍后重试",
}


class TokenError(Exception):
    """可直接分享的脱敏诊断。"""


def read_credential(label, env_name, hidden=False):
    value = os.environ.get(env_name)
    if value is None:
        if not sys.stdin.isatty():
            raise TokenError(f"缺少 {label}，请在交互终端运行，或设置 {env_name}")
        if hidden:
            with warnings.catch_warnings():
                warnings.simplefilter("error", getpass.GetPassWarning)
                try:
                    value = getpass.getpass(f"{label}（输入时隐藏）: ")
                except getpass.GetPassWarning:
                    raise TokenError("当前终端无法隐藏 SecretKey，请在本机 PowerShell 运行") from None
        else:
            value = input(f"{label}: ")
    if not value.strip() or value != value.strip():
        raise TokenError(f"请检查 {label} 是否为空或带有首尾空白")
    return value


def build_request(access_key, secret_key, bot_id):
    fields = {
        "accessVersion": "V2",
        "accessTimestamp": str(time.time_ns() // 1_000_000),
        "accessNonce": uuid.uuid4().hex,
        "accessKeyId": access_key,
    }
    signing_text = "&".join(f"{k.lower()}={fields[k]}" for k in sorted(fields, key=str.lower))
    signature = hmac.digest(secret_key.encode("utf-8"), signing_text.encode("utf-8"), "md5").hex()
    return {**fields, "accessSign": signature, "botId": bot_id}


def request_token(payload):
    body = json.dumps(payload, ensure_ascii=False).encode("utf-8")
    connection = http.client.HTTPSConnection(HOST, timeout=15, context=ssl.create_default_context())
    try:
        connection.request("POST", "/auth/getToken", body=body, headers={"Content-Type": "application/json"})
        response = connection.getresponse()
        if response.status != 200:
            raise TokenError(f"HTTP {response.status}")
        raw = response.read(65537)
    finally:
        connection.close()

    if len(raw) > 65536:
        raise TokenError("HTTP 200，响应体超过 64 KiB")
    try:
        data = json.loads(raw.decode("utf-8"))
    except (ValueError, RecursionError):
        raise TokenError("HTTP 200，响应体无法解析为 JSON") from None
    if not isinstance(data, dict) or type(data.get("code")) is not int:
        raise TokenError("HTTP 200，缺少有效的业务状态码 code")
    code = data["code"]
    if code != 0:
        raise TokenError(f"HTTP 200 code={code}，{ERROR_HINTS.get(code, '请核对京东业务错误码')}")
    for key in ("accessToken", "refreshToken"):
        if not isinstance(data.get(key), str) or not data[key].strip():
            raise TokenError(f"HTTP 200 code=0，缺少有效的 {key}")
    for key in ("expireIn", "refreshExpireIn"):
        if type(data.get(key)) is not int or data[key] <= 0:
            raise TokenError(f"HTTP 200 code=0，{key} 应为正整数秒")
    return data


def main():
    argparse.ArgumentParser(description=__doc__).parse_args()
    try:
        access_key = read_credential("AccessKey", "JOYINSIDE_ACCESS_KEY_ID")
        secret_key = read_credential("SecretKey", "JOYINSIDE_ACCESS_KEY_SECRET", hidden=True)
        bot_id = read_credential("botId", "JOYINSIDE_BOT_ID")
        token = request_token(build_request(access_key, secret_key, bot_id))
    except TokenError as exc:
        print(f"FAIL {exc}", file=sys.stderr)
        return 1
    except (KeyboardInterrupt, EOFError):
        print("FAIL 输入已中止", file=sys.stderr)
        return 1
    except ssl.SSLCertVerificationError:
        print("FAIL TLS 证书校验失败，请核对电脑时钟和系统根证书", file=sys.stderr)
        return 1
    except (OSError, http.client.HTTPException) as exc:
        print(f"FAIL HTTPS 请求失败 ({type(exc).__name__})", file=sys.stderr)
        return 1
    print(f"PASS HTTP 200 code=0 expireIn={token['expireIn']}s refreshExpireIn={token['refreshExpireIn']}s")
    return 0


if __name__ == "__main__":
    sys.exit(main())
