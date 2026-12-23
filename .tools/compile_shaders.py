#!/usr/bin/env python3
# .tools/compile_shaders.py
# 将resources/shaders下的Slang着色器编译为SPIR-V（.spv），并导出UBO成员反射表（.refl）。
#
# 用法（在项目根目录执行）：
#   python .tools/compile_shaders.py            #编译全部着色器
#   python .tools/compile_shaders.py --check    #只编译校验，不写入产物
#
# 输出：
# resources/shaders/spv/<相对路径>.<vert|frag|comp>.spv
# resources/shaders/spv/<相对路径>.<vert|frag|comp>.refl
# （每行：成员名偏移类型码；首行@size块大小；用于模型着色器CPU侧按名字写UBO）
#
# 说明：
# -编译器使用PDT-C\slang\bin\slangc.exe（Slang2026.24.2，已加入PATH；
# 本脚本优先从PATH查找，找不到则按CUBEWRIGHT_THIRD_PARTY_DIR / CUBEWRIGHT_THIRD_PARTY_INCLUDE_DIR推导）。
# -统一开启-fvk-use-scalar-layout与列主序矩阵：与C++侧std430/GLM列主序内存布局一致。
# -反射表直接来自slangc-reflection-json：按字段递归展开结构体数组（dir_lights[i].field等）。

import json
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SHADER_DIR = ROOT / "resources" / "shaders"
OUT_DIR = SHADER_DIR / "spv"

# Slang编译器可通过PATH、CUBEWRIGHT_THIRD_PARTY_DIR / CUBEWRIGHT_THIRD_PARTY_INCLUDE_DIR
# （依赖根目录/slang/bin）或项目内工具目录提供；不再写死Windows盘符或.exe后缀。
def _find_slangc() -> Path:
    import shutil
    exe_name = "slangc.exe" if os.name == "nt" else "slangc"
    in_path = shutil.which("slangc") or shutil.which(exe_name)
    if in_path:
        return Path(in_path)
    for env_name in ("CUBEWRIGHT_THIRD_PARTY_DIR", "CUBEWRIGHT_THIRD_PARTY_INCLUDE_DIR"):
        value = os.environ.get(env_name)
        if not value:
            continue
        root = Path(value)
        if env_name == "CUBEWRIGHT_THIRD_PARTY_INCLUDE_DIR":
            root = root.parent  # <root>/include -> <root>
        for candidate in (root / "slang" / "bin" / exe_name, root / "bin" / exe_name):
            if candidate.is_file():
                return candidate
    for candidate in (ROOT / ".tools" / "slang" / "bin" / exe_name,
                      ROOT / "tools" / "slang" / "bin" / exe_name):
        if candidate.is_file():
            return candidate
    return Path(exe_name)

SLANGC = _find_slangc()

STAGE_BY_DIR = {"vertex": "vert", "fragment": "frag", "compute": "comp"}
STAGE_NAME = {"vert": "vertex", "frag": "fragment", "comp": "compute"}
SKIP_DIRS = {"common", "spv"}

# 同一着色器的额外编译变体（宏开关）：源文件相对路径-> [(输出文件名后缀,额外slangc参数...)]
# rt_path_trace_hw.comp.spv：启用硬件光线追踪（VK_KHR_ray_query）的路径追踪内核变体，
# 与软件BVH变体共用同一源文件与UBO布局，由C++侧按“硬件加速”开关选择。
EXTRA_VARIANTS = {
    "compute/rt_path_trace.slang": [("_hw", ["-DHW_RT=1"])],
}


def type_code(ty):
    k = ty.get("kind")
    if k == "scalar":
        st = ty.get("scalarType", "")
        return {"float32": "1406", "int32": "1404", "uint32": "1405",
                "int16": "1404", "uint16": "1405", "float16": "1406"}.get(st, "0000")
    if k == "vector":
        st = ty.get("elementType", {}).get("scalarType", "")
        n = int(ty.get("elementCount", 0))
        if st.startswith("float"):
            return {2: "8b50", 3: "8b51", 4: "8b52"}.get(n, "0000")
        if st.startswith("int") or st.startswith("uint"):
            return {2: "8b53", 3: "8b54", 4: "8b55"}.get(n, "0000")
        return "0000"
    if k == "matrix":
        return "8b5c"
    return "0000"


def flatten_cb(cb, base=0, prefix=""):
    """递归展开ConstantBuffer结构（含结构体数组），返回[(name,offset,size,code)]"""
    out = []
    for f in cb.get("fields", []):
        name = f["name"]
        ty = f["type"]
        b = f.get("binding", {})
        off = base + int(b.get("offset", 0))
        size = int(b.get("size", 0))
        kind = ty.get("kind")
        if kind == "array":
            et = ty.get("elementType", {})
            cnt = int(ty.get("elementCount", 0))
            stride = int(b.get("elementStride", 0))
            if et.get("kind") == "struct":
                for i in range(cnt):
                    out.extend(flatten_cb(et, off + i * stride, prefix + f"{name}[{i}]."))
            else:
                out.append((prefix + name, off, size, type_code(et)))
        elif kind == "struct":
            out.extend(flatten_cb(ty, off, prefix + name + "."))
        else:
            out.append((prefix + name, off, size, type_code(ty)))
    return out


def write_reflection(json_path, out_path):
    dev = json.loads(Path(json_path).read_text(encoding="utf-8"))
    members = []
    size = 0
    for p in dev.get("parameters", []):
        ty = p.get("type", {})
        if ty.get("kind") != "constantBuffer":
            continue
        cb = ty.get("elementType", {})
        for name, off, sz, code in flatten_cb(cb):
            members.append((name, off, code))
            size = max(size, off + sz)
    lines = [f"@size {size}"]
    lines.extend(f"{n} {o} {c}" for n, o, c in members)
    Path(out_path).write_text("\n".join(lines) + "\n", encoding="utf-8")
    return len(members), size


def main():
    check_only = "--check" in sys.argv
    if not SLANGC.is_file():
        print(f"[ERROR] 未找到 Slang 编译器: {SLANGC}")
        return 1

    sources = []
    for stage_dir, stage in STAGE_BY_DIR.items():
        base = SHADER_DIR / stage_dir
        if not base.is_dir():
            continue
        for p in sorted(base.rglob("*.slang")):
            rel = p.relative_to(SHADER_DIR)
            if any(part in SKIP_DIRS for part in rel.parts[:-1]):
                continue
            if "lib" in rel.parts[:-1]:
                continue
            sources.append((p, rel, stage))

    if not check_only:
        OUT_DIR.mkdir(parents=True, exist_ok=True)

    # 展开编译任务：常规产物+额外变体（后缀、额外参数、是否需要反射表）
    jobs = []
    for path, rel, stage in sources:
        jobs.append((path, rel, stage, "", [], True))
        for suffix, extra_args in EXTRA_VARIANTS.get(rel.as_posix(), []):
            jobs.append((path, rel, stage, suffix, extra_args, False))

    failures = 0
    for path, rel, stage, suffix, extra_args, want_refl in jobs:
        rel_noext = rel.with_suffix("")
        out_spv = OUT_DIR / f"{rel_noext}{suffix}.{stage}.spv"
        out_refl = OUT_DIR / f"{rel_noext}{suffix}.{stage}.refl"
        if not check_only:
            out_spv.parent.mkdir(parents=True, exist_ok=True)

        with tempfile.TemporaryDirectory() as td:
            tmp_spv = Path(td) / "shader.spv"
            tmp_json = Path(td) / "shader.json"
            cmd = [
                str(SLANGC), "-target", "spirv",
                "-entry", "main", "-stage", STAGE_NAME[stage],
                "-fvk-use-scalar-layout", "-matrix-layout-column-major",
            ]
            cmd += extra_args
            if want_refl:
                cmd += ["-reflection-json", str(tmp_json)]
            cmd += ["-o", str(tmp_spv), str(path)]
            proc = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace")
            log = (proc.stdout or "") + (proc.stderr or "")
            ok = proc.returncode == 0 and tmp_spv.is_file() and "error[" not in log
            tag = f"{rel} ({stage}{', 变体' + suffix if suffix else ''})"
            if not ok:
                failures += 1
                print(f"[FAIL] {tag}")
                print(log[:4000])
                continue

            if not check_only:
                shutil.copyfile(tmp_spv, out_spv)
                if want_refl:
                    nmem, size = write_reflection(tmp_json, out_refl)
                warnings = [l for l in log.splitlines() if "warning[" in l]
                extra = f" (警告 {len(warnings)})" if warnings else ""
                if want_refl:
                    print(f"[ OK ] {tag} UBO成员 {nmem} 个, 大小 {size}{extra}")
                else:
                    print(f"[ OK ] {tag}{extra}")
            else:
                print(f"[ OK ] {tag}")

    print(f"完成：{len(jobs) - failures}/{len(jobs)} 个着色器编译成功")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
