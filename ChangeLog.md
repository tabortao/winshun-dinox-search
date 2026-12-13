# 变更记录

本文件记录 **Dinox 笔记搜索**（`tabortao.dinox-search`，Win顺 插件）的变更。
格式参照 [Keep a Changelog](https://keepachangelog.com/zh-CN/1.1.0/)，版本号遵循[语义化版本](https://semver.org/lang/zh-CN/)。

## [Unreleased]

## [0.2.0] - 2026-12-13

### Added

- 设置里可选搜索方式：关键词（默认，`dino note search` 查本地索引）或按意思（`dino note semantic`，联网）。
- 「只搜这些文件夹」「只搜这些标签」两项筛选，对应 dino 的 `--boxes` / `--tags`。
- details 用 `dino note preview` 取正文前 14 行，比搜索摘要完整，并提示还有多少行、可以 Ctrl+Enter 复制全文。
- Ctrl+Enter 复制整篇正文（`dino note detail --content text`，最多 2 万字），拿不到才退回摘要。
- 「测试连接」增加 `dino doctor`，逐项显示登录、同步、索引、后台服务、数据库的状态。

### Changed

- 语义搜索至少给 8 秒超时，不会被默认的 3 秒掐掉（实测它要联网，0.8–5 秒）。
- 设置窗口加高到 720，容纳新增的三项；「当前生效」里显示搜索方式与搜索范围。
- 触发词从 `dinox` 改成 `dino`（和命令行同名）；`dinox 项目管理` 这类旧写法仍然认，`dinoxxx`/`dinoxapi` 不会误触发。

### Fixed

- `note search` 不支持 `--type`（3.5.2 实跑报 unknown option），没有照文档加这个会必然报错的开关。
- 插件图标换成 Dinox 官方绿白 logo（256×256、23 KB），原来手绘的放大镜图标在列表里辨识度太低。

## [0.1.1] - 2026-12-13

### Changed

- Enter 打开多了一条路：`dinoxapp://` 协议没注册但装了 Dinox 桌面版时，带着笔记链接启动 `Dinox.exe`，开在那条笔记上。
- 设置窗口新增「Dinox.exe」，留空自动从卸载登记的 `DisplayIcon` 与 `Program Files\Dinox` 找，也能手填。

### Fixed

- Dinox 6.0.112 不注册 `dinoxapp://`，之前 Enter 在这类安装上只会导出 Markdown；现在真机能直接在 Dinox 里打开笔记。

## [0.1.0] - 2026-12-13

### Added

- `dinox 关键词`、`dinox关键词` 触发，搜 Dinox 笔记并在 Win顺 列表里显示标题、文件夹、标签与本地时间。
- Enter 打开笔记：装了 Dinox 桌面版走 `dinoxapp://note/details/<ID>`，没装则导出 Markdown 用默认程序打开并提示。
- Ctrl+Enter 复制正文，Shift+Enter 复制可粘回 Dinox 的笔记链接 `[标题](dinoxapp://note/details/<ID>)`。
- 设置窗口可查看当前生效的 dino / node 路径、打开方式、配置位置，可改路径、超时、条数、只用本地缓存，能测试连接与重置。
- 空关键词、找不到命令行、超时、dino 报错、输出无法解析、没有结果各有明确提示与下一步建议。