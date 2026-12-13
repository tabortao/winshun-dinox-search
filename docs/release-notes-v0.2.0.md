# 0.2.0 — 把 dino 命令行的搜索用满

搜索一直走本机 dino 命令行（不读数据库、不调 Dinox API）。这个版本把它能做的都接上来了。

## 变化

- **触发词改成 `dino`**（和命令行同名）：`dino 项目管理`、`dino项目管理` 都行。
  旧写法 `dinox 项目管理` 仍然认，不用改习惯；`dinoxxx`、`dinoxapi` 不会误触发。

## 新增

- **搜索方式**：关键词（默认，`dino note search`，查本地索引，快、断网也能用）或按意思
  （`dino note semantic`，记不清关键词时按意思找，要联网）。
- **搜索范围**：「只搜这些文件夹」「只搜这些标签」（dino 的 `--boxes` / `--tags`）。
- **details 看真正文**：`dino note preview` 取前 14 行，末尾提示共多少行。
- **Ctrl+Enter 复制全文**：`dino note detail --content text`，最多 2 万字；拿不到才退回摘要。
- **测试连接**增加 `dino doctor`：登录 / 同步 / 索引 / 后台服务 / 数据库逐项显示。

## 说明

- 语义搜索要联网，插件给它至少 8 秒；「只用本地缓存」对它不生效（dino 的设计）。
- `--type`（只看笔记 / 待办）没有做：3.5.2 的 `note search` 不认这个参数。
