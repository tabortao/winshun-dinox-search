#!/usr/bin/env python3
"""打包 .wsplugin，规则与官方 tools/build.py 一致，外加一个构建好的 exe。

为什么不用官方 build.py：它只收“普通脚本包”，遇到 exe/dll 直接报错（原生包按未审核原生收录，
官方没有给本地打包工具）。这里照它的做法打同一种包——只收会进包的文件、按名字排序、时间固定为
2020-01-01、不压缩、权限 0644——然后用**官方 check.py 的 check_package()** 按“未审核原生插件”
的规则检查，所以产物和官方工作流打出来的包结构一致，检查也是官方的。

用法（在仓库根目录）：
  python tools/pack.py --registry <WinShun-plugins 克隆目录> --out release [--folder tabortao.dinox-search]
  python tools/pack.py --registry … --out release --exe build/bin/dinox-search.exe

输出（也在 GitHub Actions 的 $GITHUB_OUTPUT 里）：
  id / version / file / sha256 / name
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import subprocess
import sys
import zipfile
from pathlib import Path

FIXED_TIME = (2020, 1, 1, 0, 0, 0)  # 与官方 build.py 相同：同样的文件打出同样的包


def shipped_files(folder: Path) -> list[Path]:
    """会打进包的文件：提交过的（git ls-files）+ 以点开头的不算，和官方 source_files 一致。"""
    listed = None
    try:
        done = subprocess.run(["git", "-C", str(folder), "ls-files", "-z"], capture_output=True)
        if done.returncode == 0:
            names = [n for n in done.stdout.decode("utf-8", "surrogateescape").split("\0") if n]
            if "plugin.json" in names:
                listed = [folder / n for n in names]
    except OSError:
        pass
    if listed is None:
        listed = [p for p in folder.rglob("*")]
    return sorted(
        (p for p in listed
         if (p.is_file() or p.is_symlink())
         and not any(part.startswith(".") for part in p.relative_to(folder).parts)),
        key=lambda p: p.relative_to(folder).as_posix(),
    )


def pack(folder: Path, target: Path) -> None:
    target.parent.mkdir(parents=True, exist_ok=True)
    # 官方 build.py 默认“不压缩”，把 470 KB 的 exe 原样放进包里，包就是 483 KB。
    # 这里用 DEFLATE（固定级别，同样的文件仍旧打出同样的字节）：插件库核对的是解压后的
    # 内容、结构、大小上限和 sha256，压缩方式对它透明，下载体积却从 ~483 KB 回到 ~230 KB。
    with zipfile.ZipFile(target, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        for p in shipped_files(folder):
            info = zipfile.ZipInfo(p.relative_to(folder).as_posix(), FIXED_TIME)
            info.compress_type = zipfile.ZIP_DEFLATED
            info.create_system = 3
            info.external_attr = 0o100644 << 16
            z.writestr(info, p.read_bytes(), compress_type=zipfile.ZIP_DEFLATED, compresslevel=9)


def main() -> int:
    ap = argparse.ArgumentParser(description="打包 .wsplugin（未审核原生插件）")
    ap.add_argument("--registry", required=True, help="WinShun-plugins 的克隆目录（用它的 check.py 检查）")
    ap.add_argument("--folder", default="tabortao.dinox-search", help="插件文件夹，默认 tabortao.dinox-search")
    ap.add_argument("--exe", default="build/bin/dinox-search.exe", help="构建好的 exe，要放进包里的")
    ap.add_argument("--out", default="release", help="输出目录，默认 release/")
    ap.add_argument("--github-output", help="把结果追加到这个文件（GitHub Actions 的 $GITHUB_OUTPUT）")
    args = ap.parse_args()

    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8")
        sys.stderr.reconfigure(encoding="utf-8")

    tools = Path(args.registry) / "tools"
    sys.path.insert(0, str(tools))
    import check  # noqa: PLC0415  官方检查器

    folder = Path(args.folder).resolve()
    manifest_path = folder / "plugin.json"
    if not manifest_path.is_file():
        print(f"错误：{manifest_path} 不存在")
        return 1
    manifest = json.loads(manifest_path.read_text(encoding="utf-8-sig"))
    pid, version = manifest["id"], manifest["version"]
    name = " ".join(str(manifest.get("name") or pid).split()) if isinstance(manifest.get("name"), str) else pid

    exe = Path(args.exe)
    if not exe.is_file():
        print(f"错误：{exe} 不存在，先构建（build.bat 或 cmake --build build）")
        return 1
    program = manifest.get("runtime", {}).get("program", "")
    if not program:
        print("错误：plugin.json 没有 runtime.program")
        return 1

    # 把“会进包的文件”复制到一个临时文件夹，再把 exe 摆进去；打包只认这个文件夹。
    import tempfile

    with tempfile.TemporaryDirectory(prefix="winshun-pack-") as tmp:
        stage = Path(tmp) / folder.name
        stage.mkdir(parents=True)
        for p in shipped_files(folder):
            rel = p.relative_to(folder)
            (stage / rel).parent.mkdir(parents=True, exist_ok=True)
            (stage / rel).write_bytes(p.read_bytes())
        (stage / program).write_bytes(exe.read_bytes())

        target = Path(args.out) / f"{pid}-{version}.wsplugin"
        pack(stage, target)

    data = target.read_bytes()
    digest = hashlib.sha256(data).hexdigest()
    size = len(data)

    package = check.check_package(data, pid, version, target.name, unreviewed_native=True)
    for text in package.warnings:
        print("警告：" + text)
    for text in package.errors:
        print("错误：" + text)
    if package.errors:
        print("检查没过：包已生成但没有通过官方检查，不要发布")
        return 1

    print(f"打包 {target}（{size} 字节，sha256 {digest}）")
    print("包内：" + "、".join(sorted(package.files)))
    if args.github_output:
        with open(args.github_output, "a", encoding="utf-8") as out:
            out.write(f"id={pid}\nversion={version}\nfile={target.name}\nsha256={digest}\nname={name}\n")
    else:
        print(f"id={pid}\nversion={version}\nfile={target.name}\nsha256={digest}\nname={name}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())