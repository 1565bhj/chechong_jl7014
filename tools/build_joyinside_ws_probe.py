"""用本机板级鉴权宏离线构建 BR28 京东语音联调包。"""

import argparse
from datetime import datetime
import hashlib
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
BOARD = Path("apps/watch/board/br28/board_7014f5_demo")
LOCAL_HEADER = BOARD / "chengchong_joy_credentials.local.h"


def run_phase(label, command, cwd, env, log):
    print(label, flush=True)
    with log.open("wb") as out:
        result = subprocess.run(command, cwd=cwd, env=env, stdout=out, stderr=subprocess.STDOUT)
    if result.returncode:
        # Compiler diagnostics may echo source lines. Report only the locations.
        for match in re.findall(rb"([\w.-]+\.[ch]:\d+:\d+): (?:fatal )?error:", log.read_bytes())[:5]:
            print("编译错误位置", match.decode("ascii", "replace"), file=sys.stderr)
        raise RuntimeError(f"{label}失败，退出码 {result.returncode}")


def build(revision):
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
    credential_header = ROOT / "code/sdk" / LOCAL_HEADER
    if not credential_header.is_file():
        raise RuntimeError(f"请复制同目录的 chengchong_joy_credentials.example.h 并填好 {credential_header}")

    dest_root = ROOT / "code/sdk/objs"
    dest_root.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="xc-joy-wss-") as tmp:
        stage = Path(tmp)
        archive = stage / "sdk.tar"
        subprocess.run(["git", "archive", "-o", str(archive), commit, "code/sdk"], cwd=ROOT, check=True)
        subprocess.run(["tar", "-xf", str(archive), "-C", str(stage)], check=True)
        archive.unlink()
        sdk = stage / "code/sdk"
        modem = (sdk / BOARD / "chengchong_modem_probe.c").read_bytes()
        if b"chengchong_joy_config.h" not in modem:
            raise RuntimeError("所选提交未包含板端京东鉴权宏入口")
        env = os.environ.copy()
        env["PATH"] = os.pathsep.join((str(sdk / "tools/utils"), str(tools_dir), env["PATH"]))
        make = [str(sdk / "tools/utils/make.exe")]
        header = sdk / LOCAL_HEADER
        shutil.copyfile(credential_header, header)
        try:
            run_phase("预处理 BR28 配置", [*make, "pre_build"], sdk, env, stage / "pre.log")
            run_phase("编译并链接 WSS 联调固件", [*make, "-j12", "cpu/br28/tools/sdk.elf"],
                      sdk, env, stage / "build.log")
        finally:
            header.unlink()
        packer = sdk / "cpu/br28/tools/download/watch/package_chengchong.ps1"
        run_phase("生成离线烧录包", [powershell, "-NoProfile", "-ExecutionPolicy", "Bypass",
                                   "-File", str(packer)], sdk, env, stage / "pack.log")

        (pkg,) = (sdk / "objs").glob("chengchong-*")
        if not all((pkg / f).is_file() and (pkg / f).stat().st_size for f in
                   ("flash.cmd", "isd_download.exe", "jl_isd.fw", "app.bin")):
            raise RuntimeError("离线烧录包缺少必要文件")
        app = (pkg / "app.bin").read_bytes()
        if not all(marker in app for marker in (b"/auth/getToken", b"api.joyinside.com",
                                                b"CLIENT_VOICE_CHAT_UPDATE", b"[JD-WS] HTTP 101")):
            raise RuntimeError("镜像未包含板端签发令牌和 WSS 握手流程")

        stamp = datetime.now().strftime("%Y%m%d-%H%M%S")
        dest = dest_root / f"仙宠-板端鉴权-{short}-{stamp}"
        # Publish only a complete, verified package, including across volumes.
        with tempfile.TemporaryDirectory(prefix=".wss-stage-", dir=dest_root) as staging:
            copy = Path(staging) / "package"
            shutil.copytree(pkg, copy)
            for f in pkg.iterdir():
                if hashlib.sha256(f.read_bytes()).digest() != hashlib.sha256((copy / f.name).read_bytes()).digest():
                    raise RuntimeError("烧录包复制校验失败")
            copy.rename(dest)
        print("手动烧录", dest / "flash.cmd")
        print("jl_isd.fw SHA-256", hashlib.sha256((dest / "jl_isd.fw").read_bytes()).hexdigest())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--revision", default="HEAD", help="含板端鉴权的 Git 提交，默认 HEAD")
    args = parser.parse_args()
    try:
        build(args.revision)
    except RuntimeError as exc:
        print(f"FAIL {exc}", file=sys.stderr)
    except (OSError, ValueError, subprocess.SubprocessError) as exc:
        print(f"FAIL {type(exc).__name__}", file=sys.stderr)
    else:
        return 0
    return 1


if __name__ == "__main__":
    sys.exit(main())
