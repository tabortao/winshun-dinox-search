# Dinox 笔记搜索（tabortao.dinox-search）

在 Win顺 里输入 `dinox 关键词`（或 `dinox关键词`）就搜 Dinox 笔记，Enter 打开那一条。

- 结果第一行是笔记标题，第二行是 **文件夹 · 标签 · 时间**；右侧预览/details 给正文。
- **Enter** 打开笔记：`dinoxapp://` 协议已注册就交给 Windows；没注册但装了 Dinox 桌面版，就带着 `dinoxapp://note/details/<笔记 ID>` 启动 `Dinox.exe`，Dinox 会把这条笔记开出来；两者都没有才把笔记导出成本地 Markdown（`%TEMP%\winshun-dinox\<标题>-<ID>.md`）用默认程序打开，并在底栏说一声。
- **Ctrl+Enter** 复制整篇正文（`dino note detail --content text`，最多 2 万字）；**Shift+Enter** 复制能粘回 Dinox 的笔记链接 `[标题](dinoxapp://note/details/<ID>)`。
- 设置里可以选**搜索方式**（关键词，默认；或按意思的语义搜索，联网）、限定**文件夹 / 标签**；details 显示的是正文前 14 行。
- 结果里有一行「设置」，右键任意一行也有「设置」：能改 dino 路径、node 路径、Dinox.exe 路径、超时、条数、是否只用本地缓存，能测试连接、重置。

## 它怎么工作

插件自己不读 Dinox 的数据库，也不碰你的网络：它调用本机的 dino 命令行（npm 包 `@dinoxx/dinox-cli`），跑
`dino note search <关键词> --format json --limit N --select notes.id,notes.title,notes.summary,notes.tags,notes.created_at,notes.boxes --tags … --boxes …`
（选了「按意思」时换成 `dino note semantic`），把 JSON 结果摆成列表；details 再跑 `note preview`，Ctrl+Enter 跑 `note detail`。dino 是 Node 脚本，所以插件用 `node.exe` 直接跑 `dinox.js`（不经 cmd.exe，中文关键词不会乱码）；找不到 node 时才退回 `dinox.cmd`。
Enter 的降级路径用 `dino note export <ID> --type markdown --output %TEMP%\winshun-dinox`；打开笔记则带着链接启动 `Dinox.exe`（位置自动从卸载登记与 `Program Files\Dinox` 找）。

## 权限，每一条为什么需要

| 权限 | 为什么 |
| --- | --- |
| `processes` | 起 dino 子进程（node.exe + dinox.js / dinox.cmd）来搜索和导出；起 `Dinox.exe` 把笔记开到 Dinox 里；打开 `dinoxapp://` 这类非网页链接也要它（Win顺 的规定） |
| `ui` | 插件自己的设置窗口由 Win顺 主程序渲染（`ui_open` / `ui_update`） |
| `files:read` | 只是声明它读哪里：`%APPDATA%\npm\*`、`%ProgramFiles%\nodejs\*`，用来找 dino 和 node。中完整性下本来就能读，这条让用户看得见 |

不写任何文件：除了 Enter 降级时导出的那份临时 Markdown（在 `%TEMP%\winshun-dinox` 里），插件不写磁盘、不改 dino 的配置。
设置存在 Win顺 自己的 `WinShun.ini`（`[Plugin.tabortao.dinox-search]` 段），插件不自己写配置文件，也不读环境变量当设置。

## 联网

**插件本身不发任何网络请求。** 联网的是它调用的 dino：同步时 dino 连
`https://dinoai.chatgo.pro`（登录与 API）和 `https://powersync.dinoai.fun`（笔记同步），
发的是你 Dinox 账号的登录 token 与笔记数据——和你在终端里自己敲 `dino` 完全一样，插件不多发一个字节。
在设置里打开「只用本地缓存」会给 dino 加 `--offline`，就不再等同步、也不发同步请求，只读本机缓存。
搜索方式选「按意思」时，dino 会调用它的语义索引（`note semantic`），这一步也要联网；这个模式下 `--offline` 不生效。

## 源码与构建

- 源码：https://github.com/tabortao/winshun-dinox-search ，这个包的版本见 `plugin.json` 的 `version`，标签 `v<版本>` 就是这份源码。
- 构建：C++17 + MSVC x64 + CMake + Ninja，静态 CRT；`build.bat` 一键构建，`build/bin/protocol-test.exe tabortao.dinox-search` 自测。
  正式发布的包里，`dinox-search.exe` 由 GitHub Actions 在该标签上构建（`.github/workflows/release.yml`）。
- 许可证：MIT（作者 tabortao）。