#!/usr/bin/env python3
"""向 ESP32 发送固件更新请求：板子收到后才从本机拉取 build/powerhub.bin 升级。

用法（先 idf.py build）：
    tools/ota_push.py 192.168.0.163

流程：脚本在电脑 8000 端口临时发布 build/ 目录 → 向板子 8080 端口 POST /update
（请求体 = 固件 URL）→ 板子下载、校验、重启 → 脚本等板子重新上线。
首次使用需要放行防火墙：sudo ufw allow 8000/tcp
"""
import functools
import http.server
import socket
import sys
import threading
import time
import urllib.error
import urllib.request
from pathlib import Path

BOARD_OTA_PORT = 8080
PC_HTTP_PORT = 8000
FIRMWARE_NAME = "powerhub.bin"


def local_ip_towards(board_ip):
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
        s.connect((board_ip, BOARD_OTA_PORT))
        return s.getsockname()[0]


class FileServerHandler(http.server.SimpleHTTPRequestHandler):
    def log_message(self, fmt, *args):
        print(f"  [HTTP] {self.address_string()} {fmt % args}")

    def copyfile(self, source, outputfile):
        # 板子对比发现固件没变时会读完文件头就断开，剩下的数据发不出去属正常
        try:
            super().copyfile(source, outputfile)
        except (ConnectionResetError, BrokenPipeError):
            pass


def start_file_server(build_dir):
    handler = functools.partial(FileServerHandler, directory=str(build_dir))
    httpd = http.server.ThreadingHTTPServer(("", PC_HTTP_PORT), handler)
    threading.Thread(target=httpd.serve_forever, daemon=True).start()
    return httpd


def port_open(board_ip):
    try:
        with socket.create_connection((board_ip, BOARD_OTA_PORT), timeout=1):
            return True
    except OSError:
        return False


def wait_board_reboot(board_ip):
    # 板子回完响应约 1 秒后重启：先等 8080 端口断开（最多 10 秒）
    deadline = time.time() + 10
    while time.time() < deadline and port_open(board_ip):
        time.sleep(0.3)
    # 再等新固件连上 Wi-Fi 重新监听 8080（最多 90 秒）
    deadline = time.time() + 90
    while time.time() < deadline:
        if port_open(board_ip):
            return True
        time.sleep(1)
    return False


def main():
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    board_ip = sys.argv[1]
    build_dir = Path(__file__).resolve().parent.parent / "build"
    if not (build_dir / FIRMWARE_NAME).is_file():
        print(f"找不到固件 {build_dir / FIRMWARE_NAME}，请先 idf.py build")
        return 1

    pc_ip = local_ip_towards(board_ip)
    url = f"http://{pc_ip}:{PC_HTTP_PORT}/{FIRMWARE_NAME}"
    print(f"电脑 IP {pc_ip}，固件 URL {url}")
    try:
        start_file_server(build_dir)
    except OSError as e:
        print(f"无法在 {PC_HTTP_PORT} 端口发布固件（被占用？）：{e}")
        return 1

    print(f"向板子 http://{board_ip}:{BOARD_OTA_PORT}/update 发送更新请求…")
    req = urllib.request.Request(
        f"http://{board_ip}:{BOARD_OTA_PORT}/update",
        data=url.encode("utf-8"),
        method="POST",
    )
    try:
        with urllib.request.urlopen(req, timeout=120) as resp:
            body = resp.read().decode("utf-8", "replace")
    except (urllib.error.URLError, TimeoutError, OSError) as e:
        print(f"请求失败：{e}")
        print("检查：板子 IP 对不对、板子是否在线（看串口日志的 IP），以及 sudo ufw allow 8000/tcp")
        return 1

    print(f"板子回复：{body}")
    if body.startswith("OK"):
        print("等待板子重启并重新上线…")
        if wait_board_reboot(board_ip):
            print("升级完成，板子已重启并重新上线")
            return 0
        print("等待超时：板子没有重新上线，请查看串口日志")
        return 1
    if body.startswith("NOCHANGE"):
        return 0
    return 1


if __name__ == "__main__":
    sys.exit(main())
