# 0.1.1 — Enter 真的能在 Dinox 里打开

装着 Dinox 6.0.112 的机器上，Enter 以前只会导出 Markdown：那个版本不注册 `dinoxapp://` 协议。
0.1.1 换成它自己的做法——带着链接启动 `Dinox.exe`，Dinox 会把这条笔记开出来。

## 改了什么

- **Enter**：协议注册了就交给 Windows；没注册就带 `dinoxapp://note/details/<ID>` 启动 `Dinox.exe`；
  两者都没有才导出 Markdown，并在底栏说明。
- **设置 › Dinox.exe**：留空自动找（卸载登记的 `DisplayIcon`、`Program Files\Dinox`、
  `%LOCALAPPDATA%\Programs\Dinox`），装在别处可以手填。
- 设置窗口的「当前生效 › 打开方式」会直接写出现在用的是哪一条。

## 真机验证

Windows 10 22H2（19045）+ Dinox 6.0.112（`F:\Program Files\Dinox\Dinox.exe`）+ dino 3.5.2：
`Dinox.exe "dinoxapp://note/details/<ID>"` 会新开那条笔记的窗口；用两条不同的笔记各测一次都定位正确。
`HKCU\Software\Classes\dinoxapp` 与 `HKLM\Software\Classes\dinoxapp` 都不存在，所以这台机器走的是「带链接启动」这条路。

## 升级

从压缩包安装 0.1.1，设置不变（`Setting.*` 段名不变），新增一个 `Setting.appPath`，默认空即自动探测。