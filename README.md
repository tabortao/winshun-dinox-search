# Dinox 笔记搜索 · Win顺 插件

在 Win顺 里输入 `dino 项目管理`（或 `dino项目管理`，旧写法 `dinox …` 也认）就搜 Dinox 笔记，Enter 打开那一条。

- **Enter** 打开笔记：`dinoxapp://` 已注册就交给 Windows；没注册则带着这个链接启动 `Dinox.exe`（Dinox 自己会把笔记开出来）；没装桌面版才导出 Markdown 用默认程序打开，并在底栏说一声。
- **Ctrl+Enter** 复制整篇正文；**Shift+Enter** 复制能粘回 Dinox 的笔记链接。
- 搜索方式可选关键词（默认，本地索引）或按意思（语义，联网），并能限定文件夹和标签；details 是正文前 14 行。
- 空关键词、找不到 dino、超时、dino 报错、没有结果各有自己的提示，绝不编造结果。
- 设置窗口能看当前生效的 dino / node / Dinox.exe 路径、打开方式、配置位置，能改超时与条数、测试连接、重置。

插件本身不联网、不写配置：搜索交给本机的 dino 命令行（`@dinoxx/dinox-cli`），设置存在 Win顺 的 `WinShun.ini`。
（语义搜索那条路是 dino 自己在联网，插件仍然不发请求。）

## 安装

1. 装好 dino：`npm i -g @dinoxx/dinox-cli`，再 `dino auth login` 扫码登录（这一步只做一次）。
2. Win顺 › 设置 › 插件 › 从压缩包安装，选 `tabortao.dinox-search-<版本>.wsplugin`。
3. 在搜索框里打 `dino 项目管理`。

详细用法、每个设置的含意见 [docs/使用说明.md](docs/使用说明.md)；自己构建看 [docs/开发说明.md](docs/开发说明.md)；发布与打包看 [docs/发布说明.md](docs/发布说明.md)。

## 目录

```
src/                     插件本体（C++17）：main.cpp 是协议与设置窗口，dinox.cpp 是 dino 命令行访问
third_party/winshun.h    官方插件 SDK（stdin/stdout 上的 JSON-RPC）
tools/pack.py            打包 .wsplugin（只收提交过的文件，同样的文件同样的字节）
tools/protocol-test.cpp  按宿主的方式驱动 exe 自测
docs/                    使用说明 · 开发说明 · 发布说明
tabortao.dinox-search/   发布用插件文件夹：plugin.json + exe + README.md + icon.png
```

## 构建

```
build.bat                     # MSVC x64 + CMake + Ninja，静态 CRT，产物进 build/bin 与插件文件夹
build/bin/protocol-test.exe tabortao.dinox-search            # 全套自测（要本机装了 dino）
build/bin/protocol-test.exe tabortao.dinox-search --offline  # 不依赖 dino 的那部分（CI 跑这个）
```

## 许可证

MIT，作者 tabortao。