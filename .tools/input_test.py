#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""真实输入链路测试：启动游戏窗口 -> 发送 F5 -> 鼠标点击“开始游戏” -> 按住 W 前进 -> F2 截图。
用法: python .tools/input_test.py [start|exit]   (默认 start)
"""
import ctypes
import ctypes.wintypes as wt
import os
import subprocess
import sys
import time

user32 = ctypes.windll.user32
ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
EXE = os.path.join(ROOT, "bin", "Cubewright.exe")
LOG = os.path.join(ROOT, ".tools", "_input_test.log")
MODE = sys.argv[1] if len(sys.argv) > 1 else "start"

VK_F5 = 0x74
VK_F2 = 0x71
VK_W = 0x57
KEYEVENTF_KEYUP = 0x0002
MOUSEEVENTF_LEFTDOWN = 0x0002
MOUSEEVENTF_LEFTUP = 0x0004


def read_log():
    try:
        with open(LOG, "r", encoding="utf-8", errors="ignore") as f:
            return f.read()
    except OSError:
        return ""


def wait_log(sub, timeout=30.0):
    t0 = time.time()
    while time.time() - t0 < timeout:
        if sub in read_log():
            return True
        time.sleep(0.15)
    return False


def find_window(pid):
    found = []
    EnumProc = ctypes.WINFUNCTYPE(ctypes.c_bool, wt.HWND, wt.LPARAM)

    def cb(hwnd, lparam):
        p = wt.DWORD()
        user32.GetWindowThreadProcessId(hwnd, ctypes.byref(p))
        if p.value == pid and user32.IsWindowVisible(hwnd):
            found.append(hwnd)
        return True

    user32.EnumWindows(EnumProc(cb), 0)
    return found[0] if found else None


def key_tap(vk, hold=0.06):
    user32.keybd_event(vk, 0, 0, 0)
    time.sleep(hold)
    user32.keybd_event(vk, 0, KEYEVENTF_KEYUP, 0)


def client_click(hwnd, fx, fy):
    rc = wt.RECT()
    user32.GetClientRect(hwnd, ctypes.byref(rc))
    pt = wt.POINT(0, 0)
    user32.ClientToScreen(hwnd, ctypes.byref(pt))
    w, h = rc.right - rc.left, rc.bottom - rc.top
    x = pt.x + int(fx * w)
    y = pt.y + int(fy * h)
    print(f"[test] client {w}x{h} at ({pt.x},{pt.y}) click ({x},{y})", flush=True)
    user32.SetCursorPos(x, y)
    time.sleep(0.35)
    user32.mouse_event(MOUSEEVENTF_LEFTDOWN, 0, 0, 0, 0)
    time.sleep(0.08)
    user32.mouse_event(MOUSEEVENTF_LEFTUP, 0, 0, 0, 0)
    time.sleep(0.25)


def main():
    if os.path.exists(LOG):
        os.remove(LOG)
    logf = open(LOG, "wb")
    proc = subprocess.Popen([EXE, "-scene", "Escape-From-Deepseek-Maze"], cwd=ROOT, stdout=logf, stderr=subprocess.STDOUT)
    try:
        if not wait_log("场景脚本已加载", 40):
            print("[test] FAIL: 场景脚本未加载"); return 1
        time.sleep(1.0)
        hwnd = find_window(proc.pid)
        if not hwnd:
            print("[test] FAIL: 未找到窗口"); return 1
        user32.ShowWindow(hwnd, 5)
        user32.SetForegroundWindow(hwnd)
        time.sleep(0.5)

        # 1) F5打开菜单
        key_tap(VK_F5)
        ok_menu = wait_log("进入主菜单", 6)
        print("[test] F5 -> menu:", "OK" if ok_menu else "FAIL", flush=True)
        time.sleep(0.6)

        if MODE == "exit":
            #点击“退出游戏”（设计坐标960, 900）
            client_click(hwnd, 960 / 1920.0, 900 / 1080.0)
            ok = wait_log("退出到 Cubewright 主菜单", 5)
            print("[test] click 退出游戏 -> main menu:", "OK" if ok else "FAIL", flush=True)
            time.sleep(1.0)
            return 0 if ok else 2

        # 2) 点击“开始游戏”（设计坐标960, 788）
        client_click(hwnd, 960 / 1920.0, 788 / 1080.0)
        ok_start = wait_log("新的一局", 6)
        print("[test] click 开始游戏 -> 新的一局:", "OK" if ok_start else "FAIL", flush=True)
        if not ok_start:
            return 2
        time.sleep(0.8)

        if MODE == "look":
            #游标被捕获时发送相对鼠标移动，验证相机视角旋转
            for _ in range(12):
                user32.mouse_event(0x0001, 30, 0, 0, 0)  # MOUSEEVENTF_MOVE
                time.sleep(0.02)
            time.sleep(0.3)

        # 3) 按住W前进1.3秒
        user32.keybd_event(VK_W, 0, 0, 0)
        time.sleep(1.3)
        user32.keybd_event(VK_W, 0, KEYEVENTF_KEYUP, 0)
        time.sleep(0.3)

        # 4) F2游戏内截图（引擎自带，保存到screenshots/）
        shots_dir = os.path.join(ROOT, "screenshots")
        before = set(os.listdir(shots_dir)) if os.path.isdir(shots_dir) else set()
        key_tap(VK_F2)
        time.sleep(2.0)
        after = set(os.listdir(shots_dir)) if os.path.isdir(shots_dir) else set()
        new_files = sorted(after - before)
        print("[test] F2 screenshot new files:", new_files, flush=True)
        if new_files:
            import shutil
            shutil.copyfile(os.path.join(shots_dir, new_files[-1]),
                            os.path.join(ROOT, ".tools", f"_last_{MODE or 'start'}.png"))

        # 5) 再按F5返回菜单并点击“退出游戏”
        key_tap(VK_F5)
        time.sleep(0.6)
        client_click(hwnd, 960 / 1920.0, 900 / 1080.0)
        ok_exit = wait_log("退出到 Cubewright 主菜单", 5)
        print("[test] click 退出游戏 -> main menu:", "OK" if ok_exit else "FAIL", flush=True)
        time.sleep(0.8)
        log_txt = read_log()
        errs = log_txt.count("脚本错误")
        print("[test] script errors in log:", errs, flush=True)
        return 0 if (ok_menu and ok_start and ok_exit and errs == 0) else 3
    finally:
        try:
            proc.terminate()
        except Exception:
            pass
        try:
            proc.wait(timeout=5)
        except Exception:
            proc.kill()
        logf.close()


if __name__ == "__main__":
    sys.exit(main())
