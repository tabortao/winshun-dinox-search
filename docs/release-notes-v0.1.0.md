# 0.1.0 — 第一个版本

在 Win顺 里打 `dinox 项目管理`，直接搜出 Dinox 笔记，Enter 打开。

## 能做什么

- 触发词 `dinox`：`dinox 项目管理`、`dinox项目管理`、`dinox:项目管理` 都行；`dinoxxx`、`dinoxapi` 不会误触发。
- 结果第一行是笔记标题，第二行是文件夹 · 标签 · 本机时间；预览/details 给正文。
- **Enter** 打开：装了 Dinox 桌面版走 `dinoxapp://note/details/<ID>`；没装就导出 Markdown 用默认程序打开并说明。
- **Ctrl+Enter** 复制正文，**Shift+Enter** 复制 `[标题](dinoxapp://note/details/<ID>)` 笔记链接。
- 设置窗口：dino / node 路径、超时（默认 3000 ms）、结果条数（默认 20）、只用本地缓存、测试连接、重置。
- 空关键词、找不到 dino、超时、dino 报错、未登录、输出无法解析、没有结果，各有明确提示与下一步。

## 安装

1. `npm i -g @dinoxx/dinox-cli`，再 `dino auth login` 扫码登录。
2. Win顺 › 设置 › 插件 › 从压缩包安装，选 `tabortao.dinox-search-0.1.0.wsplugin`。
3. 搜索框里打 `dinox 项目管理`。

## 权限

起子进程（`processes`，跑 dino 与打开 `dinoxapp://`）、界面（`ui`，设置窗口）、读 `%APPDATA%\npm` 与 `Program Files\nodejs`（`files:read`，找 dino 和 node）。插件自己不联网、不写配置。

## 已知限制

本机没装 Dinox 桌面版，`dinoxapp://` 跳转只在 Dinox 前端代码里核对过；没装时 Enter 打开的是导出的 Markdown。