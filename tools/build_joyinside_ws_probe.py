"""从已提交的 BR28 源码构建带短期设备令牌的京东 WSS 联调包。"""

import argparse
from datetime import datetime, timedelta, timezone
import hashlib
import http.client
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

from joyinside_token import TokenError, build_request, request_token
from joyinside_ws_probe import ProbeError, credentials


ROOT = Path(__file__).resolve().parents[1]
BOARD = Path("apps/watch/board/br28/board_7014f5_demo")


def write_lab_header(path, bot_id, access_token):
    # Visible ASCII excludes whitespace, control bytes and HTTP header injection.
    for field in (bot_id, access_token):
        if not field or any(not 33 <= ord(c) <= 126 for c in field):
            raise ValueError("京东设备身份或令牌格式不适用于此联调包")
    with path.open("x", encoding="ascii") as out:
        for name, value in (("BOT_ID", bot_id), ("ACCESS_TOKEN", access_token)):
            # Adjacent question marks in a C literal may form a trigraph.
            literal = json.dumps(value).replace("?", r"\?")
            out.write(f"static const char XC_JOY_{name}[] = {literal};\n")


def run_phase(label, command, cwd, env, log):
    print(label, flush=True)
    with log.open("wb") as out:
        result = subprocess.run(command, cwd=cwd, env=env, stdout=out, stderr=subprocess.STDOUT)
    if result.returncode:
        # Compiler diagnostics may echo source lines. Report only the locations.
        for match in re.findall(rb"([\w.-]+\.[ch]:\d+:\d+): (?:fatal )?error:", log.read_bytes())[:5]:
            print("编译错误位置", match.decode("ascii", "replace"), file=sys.stderr)
        raise RuntimeError(f"{label}失败，退出码 {result.returncode}")


def build(credential_file, revision):
    commit = subprocess.check_output(
        ["git", "rev-parse", "--verify", "--end-of-options", revision + "^{commit}"],
        cwd=ROOT, text=True,
    ).strip()
    short = subprocess.check_output(["git", "rev-parse", "--short", commit], cwd=ROOT, text=True).strip()
    tools_dir = Path("C:/JL/pi32/bin")
    powershell = shutil.which("pwsh") or str(
        Path(os.environ["SystemRoot"]) / "System32/WindowsPowerShell/v1.0/powershell.exe"
    )
    if not (tools_dir / "clang.exe").is_file() or not Path(powershell).is_file():
        raise RuntimeError("请在装有杰理 C:/JL/pi32 工具链和 PowerShell 的电脑上运行")

    dest_root = ROOT / "code/sdk/objs"
    dest_root.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="xc-joy-wss-") as tmp:
        stage = Path(tmp)
        archive = stage / "sdk.tar"
        subprocess.run(["git", "archive", "-o", str(archive), commit, "code/sdk"], cwd=ROOT, check=True)
        subprocess.run(["tar", "-xf", str(archive), "-C", str(stage)], check=True)
        archive.unlink()
        sdk = stage / "code/sdk"
        modem = (sdk / BOARD / "xianchong_modem_probe.c").read_bytes()
        if b"xianchong_joy_lab_credentials.h" not in modem:
            raise RuntimeError("所选提交未包含板端 WSS 凭证入口")
        env = os.environ.copy()
        env["PATH"] = os.pathsep.join((str(sdk / "tools/utils"), str(tools_dir), env["PATH"]))
        make = [str(sdk / "tools/utils/make.exe"), "EXT_CFLAGS=-DXC_JOY_WS_PROVISIONED=1"]
        run_phase("预处理 BR28 配置", [*make, "pre_build"], sdk, env, stage / "pre.log")

        ak, sk, bot = credentials(credential_file)
        issued = datetime.now(timezone.utc)
        token = request_token(build_request(ak, sk, bot))
        expires = issued + timedelta(seconds=token["expireIn"])
        header = sdk / BOARD / "xianchong_joy_lab_credentials.h"
        write_lab_header(header, bot, token["accessToken"])
        try:
            run_phase("编译并链接 WSS 联调固件", [*make, "-j12", "cpu/br28/tools/sdk.elf"],
                      sdk, env, stage / "build.log")
        finally:
            header.unlink()
        packer = sdk / "cpu/br28/tools/download/watch/package_xianchong.ps1"
        run_phase("生成离线烧录包", [powershell, "-NoProfile", "-ExecutionPolicy", "Bypass",
                                   "-File", str(packer)], sdk, env, stage / "pack.log")

        (pkg,) = (sdk / "objs").glob("xianchong-*")
        if not all((pkg / f).is_file() and (pkg / f).stat().st_size for f in
                   ("flash.cmd", "isd_download.exe", "jl_isd.fw", "app.bin")):
            raise RuntimeError("离线烧录包缺少必要文件")
        app = (pkg / "app.bin").read_bytes()
        if not all(v.encode() in app for v in (bot, token["accessToken"])):
            raise RuntimeError("镜像未包含预期的设备身份与联调令牌")
        if any(v.encode() in app for v in (ak, sk, token["refreshToken"])):
            raise RuntimeError("镜像凭证隔离检查失败")
        if expires <= datetime.now(timezone.utc):
            raise RuntimeError("本次访问令牌在打包结束时已过期")

        stamp = issued.astimezone().strftime("%Y%m%d-%H%M%S")
        dest = dest_root / f"仙宠-京东WSS-{short}-{stamp}"
        # Publish only a complete, verified package, including across volumes.
        with tempfile.TemporaryDirectory(prefix=".wss-stage-", dir=dest_root) as staging:
            copy = Path(staging) / "package"
            shutil.copytree(pkg, copy)
            for f in pkg.iterdir():
                if hashlib.sha256(f.read_bytes()).digest() != hashlib.sha256((copy / f.name).read_bytes()).digest():
                    raise RuntimeError("烧录包复制校验失败")
            copy.rename(dest)
        print("设备访问令牌预计到期", expires.astimezone().isoformat(timespec="seconds"))
        print("手动烧录", dest / "flash.cmd")
        print("jl_isd.fw SHA-256", hashlib.sha256((dest / "jl_isd.fw").read_bytes()).hexdigest())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--credentials-file", type=Path, required=True, help="本机京东 KEY=VALUE 文件")
    parser.add_argument("--revision", default="HEAD", help="含板端 WSS 的 Git 提交，默认 HEAD")
    args = parser.parse_args()
    try:
        build(args.credentials_file.resolve(), args.revision)
    except (TokenError, ProbeError, RuntimeError) as exc:
        print(f"FAIL {exc}", file=sys.stderr)
    except (OSError, ValueError, subprocess.SubprocessError, http.client.HTTPException) as exc:
        print(f"FAIL {type(exc).__name__}", file=sys.stderr)
    else:
        return 0
    return 1


if __name__ == "__main__":
    sys.exit(main())
