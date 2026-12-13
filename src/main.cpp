// Dinox 笔记搜索 —— Win顺 插件（C++，常驻）。
//
// 输入 `dinox 关键词`、`dinox关键词` 就在 Dinox（dino 命令行）里搜笔记：
// Enter 在 Dinox 里打开那一条，Ctrl+Enter 复制正文，Shift+Enter 复制可粘贴的笔记链接。
//
// The process speaks the Win顺 resident protocol (JSON-RPC 2.0, one line per
// message, UTF-8) on stdin/stdout; winshun.h wraps that. Diagnostics go to
// stderr, which Win顺 writes to plugins.log.

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <fstream>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <windows.h>

#include "dinox.h"
#include "winshun.h"

namespace {

const char* ICON = "ph:notebook";
const char* WARN = "ph:warning";
const char* GEAR = "ph:gear";
const char* VERSION = "0.2.0";
const char* APP_LINK = "dinoxapp://note/details/";

std::vector<winshun::Action> actions()
{
    return {
        {"open", "打开笔记", "Enter"},
        {"copy", "复制正文", "Ctrl+Enter"},
        {"copyref", "复制笔记链接", "Shift+Enter"},
        {"settings", "设置"},  // no key: right-click menu only
    };
}

winshun::Item hint(const std::string& title, const std::string& subtitle = {})
{
    return winshun::Item("hint", title, subtitle).withIcon(ICON).invalid();
}

// A row that takes the user's next step: opening this plugin's settings window.
winshun::Item setupRow()
{
    return winshun::Item("setup", "Dinox 搜索设置", "命令行路径、搜索方式、范围、超时、条数、测试连接")
        .withIcon(GEAR)
        .withPreview("Enter 打开设置窗口；也可以在任意一行上右键 › 设置")
        .withActions({{"settings", "设置", "Enter"}})
        .withData(winshun::Json(winshun::Json::Object {{"kind", "settings"}}));
}

winshun::Items withSetup(winshun::Items rows)
{
    rows.push_back(setupRow());
    return rows;
}

// Errors never pretend to have results: each row says what to do next.
winshun::Items errorRows(const dx::Error& error)
{
    winshun::Items rows;
    std::string title = error.title.empty() ? "没能搜索 Dinox" : error.title;
    winshun::Item row("error", title, error.detail);
    row.withIcon(WARN).invalid();
    rows.push_back(std::move(row));
    if (!error.next.empty())
        rows.push_back(winshun::Item("next", error.next).withIcon(ICON).invalid());
    return withSetup(std::move(rows));
}

// The trigger word is not part of the query: `dino 项目管理`, `dino项目管理`
// → "项目管理". 旧写法 `dinox …` 仍然认（关键字只写 dino，正则吃两种）。
std::string keywordOf(const winshun::Query& q)
{
    const std::string text = winshun::trim(q.text);
    if (q.trigger != "regex")
        return text;
    for (const std::string* body : {&q.raw, &q.text}) {
        std::string value = winshun::trim(*body);
        if (value.size() < 5)
            continue;
        std::string head = value.substr(0, 4);
        for (char& ch : head)
            ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        if (head != "dino")
            continue;
        std::size_t at = 4;
        if (value.size() > 4 && (value[4] == 'x' || value[4] == 'X'))
            at = 5; // dinox：旧写法，一样剥掉
        std::string rest = value.substr(at);
        for (;;) {
            if (!rest.empty() && (rest.front() == ' ' || rest.front() == '\t' || rest.front() == ':'))
                rest.erase(0, 1);
            else if (rest.size() >= 3 && static_cast<unsigned char>(rest[0]) == 0xEF
                && static_cast<unsigned char>(rest[1]) == 0xBC
                && static_cast<unsigned char>(rest[2]) == 0x9A) // full-width colon
                rest.erase(0, 3);
            else
                break;
        }
        return winshun::trim(rest);
    }
    return text;
}

int limitOf(const winshun::Json& settings, int hostLimit)
{
    int wanted = dx::settingInt(settings, "maxResults", 20);
    wanted = std::max(5, std::min(50, wanted));
    if (hostLimit <= 0)
        hostLimit = 200;
    return std::max(1, std::min(wanted, hostLimit));
}

// %APPDATA%\WinShun\WinShun.ini — where Win顺 keeps Setting.* for this plugin.
std::string iniPath()
{
    wchar_t buffer[MAX_PATH * 2] = {};
    const DWORD n = ::GetEnvironmentVariableW(L"APPDATA", buffer, MAX_PATH * 2);
    std::string base = n > 0 ? winshun::utf8(std::wstring(buffer, n)) : std::string();
    if (base.empty())
        return "WinShun.ini";
    return base + "\\WinShun\\WinShun.ini";
}

// ---- the settings window ------------------------------------------------------
//
// Win顺 的官方形态（docs/plugins.md）：清单写 "settingsWindow": true 后，卡片上
// 多一个「设置」按钮，点击时宿主发 showSettings；插件用 hostUi（ui_open/ui_update，
// 需要 ui 权限）让主程序渲染自己的窗口。tool() 不能在本进程的协议线程（serve()）
// 里调，否则回答永远到不了，所以窗口的所有调用都在下面这个工作线程里做。

winshun::Json node(const std::string& type, winshun::Json::Object props)
{
    props["type"] = winshun::Json(type);
    return winshun::Json(std::move(props));
}

std::string modeText(const dx::Cli& cli)
{
    if (!cli.ok())
        return "没找到";
    switch (cli.mode) {
    case dx::Cli::Mode::Exe:
        return "直接运行 dinox.exe";
    case dx::Cli::Mode::Script:
        return "node.exe 跑 dinox.js";
    case dx::Cli::Mode::Cmd:
        return "cmd.exe 跑 dinox.cmd";
    default:
        break;
    }
    return "没找到";
}

winshun::Json kvItems(const winshun::Json& settings, const dx::Cli& cli)
{
    winshun::Json::Array items;
    auto add = [&items](const std::string& label, const std::string& value, const char* tone) {
        items.push_back(winshun::Json(winshun::Json::Object {
            {"label", winshun::Json(label)},
            {"value", winshun::Json(value.empty() ? std::string("—") : value)},
            {"mono", winshun::Json(true)},
            {"tone", winshun::Json(tone)},
        }));
    };
    add("dino 命令行", cli.ok() ? cli.display : "没找到", cli.ok() ? "ok" : "warn");
    add("怎么跑", modeText(cli), cli.ok() ? "default" : "warn");
    if (cli.mode == dx::Cli::Mode::Script)
        add("node.exe", cli.exe, "default");
    add("搜索方式", dx::settingText(settings, "mode") == "semantic"
                        ? std::string("按意思（note semantic，联网）")
                        : std::string("关键词（note search）"),
        "default");
    {
        const std::string tags = dx::settingText(settings, "tags");
        const std::string boxes = dx::settingText(settings, "boxes");
        std::string scope;
        if (!boxes.empty())
            scope = "文件夹 " + boxes;
        if (!tags.empty())
            scope += std::string(scope.empty() ? "" : "；") + "标签 " + tags;
        add("搜索范围", scope.empty() ? std::string("不限") : scope, "default");
    }
    add("打开方式", [&] {
        const std::wstring app = dx::appExe(settings);
        if (dx::appRegistered())
            return std::string("dinoxapp:// 已注册，Windows 直接交给 Dinox");
        if (!app.empty())
            return "启动 " + winshun::utf8(app);
        return std::string("没找到 Dinox 桌面版：打开时导出 Markdown");
    }(), (dx::appRegistered() || !dx::appExe(settings).empty()) ? "ok" : "muted");
    add("超时", std::to_string(std::max(500, std::min(10000, dx::settingInt(settings, "timeoutMs", 3000))))
                    + " ms",
        "default");
    add("最多结果数", std::to_string(std::max(5, std::min(50, dx::settingInt(settings, "maxResults", 20))))
                         + " 条",
        "default");
    add("配置位置", iniPath() + " › [Plugin.tabortao.dinox-search]", "muted");
    return winshun::Json(std::move(items));
}

std::string textOf(const winshun::Json& values, const char* key, const std::string& fallback)
{
    const winshun::Json& value = values[key];
    if (value.isString())
        return winshun::trim(value.toString());
    if (value.isNumber())
        return std::to_string(static_cast<long long>(value.toNumber()));
    return fallback;
}

long long numberOf(const winshun::Json& values, const char* key, long long fallback)
{
    const winshun::Json& value = values[key];
    if (value.isNumber())
        return static_cast<long long>(value.toNumber());
    if (value.isString()) {
        try {
            return std::stoll(winshun::trim(value.toString()));
        } catch (...) {
            return fallback;
        }
    }
    return fallback;
}

bool boolOf(const winshun::Json& values, const char* key, bool fallback)
{
    const winshun::Json& value = values[key];
    if (value.isBool())
        return value.toBool();
    if (value.isString()) {
        const std::string text = winshun::trim(value.toString());
        if (text == "true" || text == "1")
            return true;
        if (text == "false" || text == "0")
            return false;
    }
    return fallback;
}

// The settings as they would be after the window's edits.
winshun::Json merged(const winshun::Json& settings, const winshun::Json& values)
{
    winshun::Json out = settings;
    auto put = [&out](const char* key, winshun::Json value) { out.set(key, std::move(value)); };
    put("cliPath", winshun::Json(textOf(values, "cliPath", dx::settingText(settings, "cliPath"))));
    put("nodePath", winshun::Json(textOf(values, "nodePath", dx::settingText(settings, "nodePath"))));
    put("appPath", winshun::Json(textOf(values, "appPath", dx::settingText(settings, "appPath"))));
    put("tags", winshun::Json(textOf(values, "tags", dx::settingText(settings, "tags"))));
    put("boxes", winshun::Json(textOf(values, "boxes", dx::settingText(settings, "boxes"))));
    put("mode", winshun::Json(textOf(values, "mode", dx::settingText(settings, "mode")) == "semantic"
                                   ? "semantic"
                                   : "keyword"));
    const long long timeout =
        std::max(500LL, std::min(10000LL, numberOf(values, "timeoutMs", dx::settingInt(settings, "timeoutMs", 3000))));
    put("timeoutMs", winshun::Json(timeout));
    const long long limit =
        std::max(5LL, std::min(50LL, numberOf(values, "maxResults", dx::settingInt(settings, "maxResults", 20))));
    put("maxResults", winshun::Json(limit));
    put("offline", winshun::Json(boolOf(values, "offline", dx::settingBool(settings, "offline", false))));
    return out;
}

// What updateSettings() sends back to Win顺: only declared settings, and a
// `number` has to arrive as a number. (password/folder/file/hotkey cannot be
// written this way, so every path setting is declared as text.)
winshun::Json writable(const winshun::Json& settings)
{
    return winshun::Json(winshun::Json::Object {
        {"cliPath", winshun::Json(dx::settingText(settings, "cliPath"))},
        {"nodePath", winshun::Json(dx::settingText(settings, "nodePath"))},
        {"appPath", winshun::Json(dx::settingText(settings, "appPath"))},
        {"mode", winshun::Json(dx::settingText(settings, "mode") == "semantic" ? "semantic" : "keyword")},
        {"tags", winshun::Json(dx::settingText(settings, "tags"))},
        {"boxes", winshun::Json(dx::settingText(settings, "boxes"))},
        {"timeoutMs", winshun::Json(std::max(500, std::min(10000, dx::settingInt(settings, "timeoutMs", 3000))))},
        {"maxResults", winshun::Json(std::max(5, std::min(50, dx::settingInt(settings, "maxResults", 20))))},
        {"offline", winshun::Json(dx::settingBool(settings, "offline", false))},
    });
}

winshun::Json valuesOf(const winshun::Json& settings)
{
    return winshun::Json(winshun::Json::Object {
        {"cliPath", winshun::Json(dx::settingText(settings, "cliPath"))},
        {"nodePath", winshun::Json(dx::settingText(settings, "nodePath"))},
        {"appPath", winshun::Json(dx::settingText(settings, "appPath"))},
        {"mode", winshun::Json(dx::settingText(settings, "mode") == "semantic" ? "semantic" : "keyword")},
        {"tags", winshun::Json(dx::settingText(settings, "tags"))},
        {"boxes", winshun::Json(dx::settingText(settings, "boxes"))},
        {"timeoutMs", winshun::Json(dx::settingInt(settings, "timeoutMs", 3000))},
        {"maxResults", winshun::Json(dx::settingInt(settings, "maxResults", 20))},
        {"offline", winshun::Json(dx::settingBool(settings, "offline", false))},
    });
}

std::string testText(const dx::Test& result)
{
    auto line = [](const std::string& name, const dx::Probe& probe) {
        std::string out = name + (probe.ok ? "  ✓  " : "  ✗  ") + std::to_string(probe.ms) + " ms";
        if (!probe.detail.empty())
            out += "  ·  " + probe.detail;
        if (!probe.error.empty())
            out += "  ·  " + probe.error;
        return out;
    };
    std::string out = line("dino --version", result.version);
    out += "\n" + line("dino doctor", result.doctor);
    out += "\n" + line("dino meta stats", result.stats);
    return out;
}

class DinoxSearch final : public winshun::Plugin {
protected:
    winshun::Items query(const winshun::Query& q) override
    {
        m_lastQuery = q.queryId;
        const winshun::Json& settings = this->settings();
        const std::string keyword = keywordOf(q);
        if (keyword.empty())
            return {hint("搜索 Dinox 笔记：先打关键词",
                         "例如 dino 项目管理、dino项目管理（不带空格也行）")};

        const int limit = limitOf(settings, q.limit);
        dx::Error error;
        const auto found = dx::search(settings, keyword, limit, error);
        if (!found)
            return errorRows(error);

        if (found->rows.empty())
            return {hint("「" + keyword + "」没有找到",
                         "换一个词试试，或者先在 Dinox 里确认这条笔记存在")};

        const bool details = capabilities()["details"].toBool();
        winshun::Items items;
        items.reserve(found->rows.size());
        for (const dx::Row& row : found->rows) {
            std::string copyText = row.text.empty() ? row.title : row.text;
            winshun::Item item(row.id, row.title, row.subtitle);
            item.withIcon(ICON)
                .withCopy(copyText)
                .withPreview(row.subtitle)
                .withData(winshun::Json(winshun::Json::Object {
                    {"id", row.id},
                    {"title", row.title},
                    {"text", row.text},
                    {"subtitle", row.subtitle},
                    {"boxes", row.boxes},
                    {"tags", row.tags},
                    {"created", row.created},
                    {"url", std::string(APP_LINK) + row.id},
                }))
                .withActions(actions());
            if (details)
                item.withDetails();
            items.push_back(std::move(item));
        }
        return withSetup(std::move(items));
    }

    // The same 20 seconds of cache for identical words.
    winshun::Json queryResult(const winshun::Query& q) override
    {
        return winshun::Json(winshun::Json::Object {
            {"items", winshun::itemsJson(query(q))},
            {"cache", 20},
        });
    }

    winshun::Effects action(const winshun::ActionRequest& request) override
    {
        const winshun::Json& item = request.item;
        const winshun::Json& data = item["data"];
        const std::string id = data["id"].isString() ? data["id"].toString() : item["id"].toString();
        const std::string title = data["title"].isString() ? data["title"].toString() : item["title"].toString();
        std::string body = data["text"].isString() ? data["text"].toString() : item["copy"].toString();
        if (body.empty())
            body = item["copy"].toString();

        std::string verb = request.action.empty() ? "default" : request.action;
        for (char& ch : verb)
            ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));

        // The 设置 row and the right-click menu entry on any result.
        if (verb == "settings") {
            openSettings();
            return {winshun::effect::notify("已打开 Dinox 搜索设置"), winshun::effect::hide()};
        }

        if (verb == "copy") {
            // Ctrl+Enter: the whole note, not the one-line summary the row shows.
            std::string full;
            std::string why;
            if (!id.empty() && dx::noteText(this->settings(), id, 20000, full, why))
                body = full;
            return {winshun::effect::copy(body.empty() ? title : body),
                    winshun::effect::notify("已复制 Dinox 正文"), winshun::effect::hide()};
        }

        if (verb == "copyref") {
            // Dinox 的笔记链接写法（App 自己写进 Markdown 的就是它）：
            // [标题](dinoxapp://note/details/ID)
            std::string anchor = title.empty() ? std::string("笔记") : title;
            std::string escaped;
            for (const char ch : anchor) {
                if (ch == '[' || ch == ']' || ch == '\\')
                    escaped.push_back('\\');
                escaped.push_back(ch);
            }
            const std::string link =
                id.empty() ? body : "[" + escaped + "](" + APP_LINK + id + ")";
            return {winshun::effect::copy(link),
                    winshun::effect::notify("已复制 Dinox 笔记链接，粘进 Dinox 笔记即可"), winshun::effect::hide()};
        }

        if (id.empty())
            return {winshun::effect::notify("这一行没有笔记 ID，打不开"), winshun::effect::hide()};

        // Dinox answers dinoxapp://note/details/<id> two ways: through the
        // registered protocol (ShellExecute — but on an unregistered scheme that
        // only shows a Windows error), or by being started with the URL as its
        // argument, which is what the registration would run anyway. Dinox 6
        // does not always register the scheme, so both are tried.
        if (dx::appRegistered())
            return {winshun::effect::openUrl(std::string(APP_LINK) + id), winshun::effect::hide()};

        const std::wstring app = dx::appExe(this->settings());
        std::string why;
        if (!app.empty() && dx::launchApp(app, std::string(APP_LINK) + id, why))
            return {winshun::effect::notify("已在 Dinox 里打开这条笔记"), winshun::effect::hide()};

        // No Dinox desktop app here: export the note and open that Markdown, so
        // Enter still shows the note instead of failing silently.
        std::string path;
        if (dx::exportNote(this->settings(), id, dx::tempFolder(), path, why))
            return {winshun::effect::openPath(path),
                    winshun::effect::notify("没找到 Dinox 桌面版，已导出这条笔记的 Markdown 并打开"),
                    winshun::effect::hide()};
        return {winshun::effect::notify("没找到 Dinox 桌面版，笔记导出也失败了：" + why),
                winshun::effect::hide()};
    }

    std::optional<winshun::Json> details(const winshun::Json& item, const std::string&) override
    {
        const winshun::Json& data = item["data"];
        std::vector<std::string> head;
        if (!data["boxes"].toString().empty())
            head.push_back("文件夹：" + data["boxes"].toString());
        if (!data["tags"].toString().empty())
            head.push_back("标签：" + data["tags"].toString());
        if (!data["created"].toString().empty())
            head.push_back("时间：" + data["created"].toString());
        if (!data["id"].toString().empty())
            head.push_back("笔记 ID：" + data["id"].toString());
        std::string text;
        for (std::size_t i = 0; i < head.size(); ++i)
            text += (i ? "\n" : "") + head[i];
        if (!text.empty())
            text += "\n\n";
        // `dino note preview` has the real first lines; the search summary is
        // often empty, and the details pane is where the body belongs.
        std::string preview;
        std::string extra;
        std::string why;
        const std::string id = data["id"].toString();
        if (!id.empty() && dx::previewNote(this->settings(), id, 14, preview, extra, why)) {
            text += preview;
            if (!extra.empty())
                text += "\n\n" + extra;
        } else {
            const std::string body =
                data["text"].isString() ? data["text"].toString() : data["title"].toString();
            text += body;
            if (!why.empty() && !body.empty())
                text += "\n\n（正文没拿到：" + why + "）";
        }
        return winshun::Json(winshun::Json::Object {{"text", winshun::trim(text)}});
    }

    void cancel(long long queryId) override
    {
        if (m_lastQuery == queryId)
            m_lastQuery = 0;
    }

    // The CLI path or the timeout changed: look again next time.
    void settingsChanged(const winshun::Json& settings) override
    {
        dx::forget();
        m_uiSettings = settings;
    }

    // The card's 「设置」 button (manifest: "settingsWindow": true), and the
    // 设置 row / right-click entry.
    void showSettings() override { openSettings(); }

    // Clicks and edits in the window the host renders for us.
    void uiEvent(const winshun::Json& event) override
    {
        winshun::Json::Object command {{"kind", "event"}, {"event", event}};
        post(winshun::Json(std::move(command)));
    }

    void shuttingDown() override { stopUi(); }

    std::string name() const override { return "Dinox 笔记搜索"; }

private:
    long long m_lastQuery = 0;

    // ---- the settings window, on its own thread -------------------------------
    //
    // tool() must not be called on the protocol thread: the answer is delivered
    // by serve()'s loop, which would be blocked inside showSettings(). Everything
    // the window needs therefore runs on the thread below.

    void openSettings()
    {
        winshun::Json::Object command {{"kind", "open"}, {"settings", settings()}};
        post(winshun::Json(std::move(command)));
    }

    void post(winshun::Json command)
    {
        {
            const std::lock_guard<std::mutex> lock(m_uiMutex);
            if (m_uiStopped)
                return;
            m_uiQueue.push_back(std::move(command));
            if (!m_uiThread.joinable())
                m_uiThread = std::thread(&DinoxSearch::uiLoop, this);
        }
        m_uiCv.notify_one();
    }

    void stopUi()
    {
        m_uiCancel.store(true);
        {
            const std::lock_guard<std::mutex> lock(m_uiMutex);
            m_uiStopped = true;
            m_uiQueue.clear();
        }
        m_uiCv.notify_all();
        if (m_uiThread.joinable())
            m_uiThread.detach();
    }

    void uiLoop()
    {
        for (;;) {
            winshun::Json command;
            {
                std::unique_lock<std::mutex> lock(m_uiMutex);
                m_uiCv.wait(lock, [this] { return m_uiStopped || !m_uiQueue.empty(); });
                if (m_uiStopped)
                    return;
                command = std::move(m_uiQueue.front());
                m_uiQueue.pop_front();
            }
            const std::string kind = command["kind"].toString();
            if (kind == "open")
                showWindow(command["settings"]);
            else if (kind == "event")
                handleEvent(command["event"]);
        }
    }

    // The window's contents: current values and where they came from, the five
    // settings, and a test-connection button.
    winshun::Json windowSpec()
    {
        const winshun::Json settings = merged(m_uiSettings, m_uiValues);
        const dx::Cli cli = dx::locate(settings);

        winshun::Json::Array sections;
        sections.push_back(node("section", {
            {"title", winshun::Json("怎么用")},
            {"children", winshun::Json(winshun::Json::Array {
                 node("text", {{"id", winshun::Json("usage")},
                               {"selectable", winshun::Json(true)},
                               {"text", winshun::Json("触发词：dino 项目管理，或者不带空格 dino项目管理（旧写法 dinox 也认）。"
                                                      "搜索交给本机 dino 命令行（默认 note search；可在下面改成 note semantic 按意思找）。"
                                                      "Enter 在 Dinox 里打开（没装桌面版时导出 Markdown 打开），"
                                                      "Ctrl+Enter 复制全文，Shift+Enter 复制能粘回 Dinox 的笔记链接。")}}),
             })},
        }));
        sections.push_back(node("section", {
            {"title", winshun::Json("当前生效")},
            {"subtitle", winshun::Json("插件这次真正用到的命令行、运行方式、打开方式和配置位置；改了设置点保存后重新探测")},
            {"children", winshun::Json(winshun::Json::Array {
                 node("kv", {{"id", winshun::Json("effective")},
                             {"items", kvItems(settings, cli)}}),
             })},
        }));

        winshun::Json::Array fields;
        fields.push_back(node("input", {
            {"id", winshun::Json("cliPath")},
            {"label", winshun::Json("dino 命令行")},
            {"description", winshun::Json("留空自动找（PATH、%APPDATA%\\npm\\node_modules\\@dinoxx\\dinox-cli\\dist\\dinox.js）；"
                                          "也可以填 dinox.cmd 或 dinox.exe 的完整路径")},
            {"placeholder", winshun::Json(cli.ok() ? cli.display : std::string("dinox.js 的路径"))},
            {"value", winshun::Json(dx::settingText(settings, "cliPath"))},
        }));
        fields.push_back(node("input", {
            {"id", winshun::Json("nodePath")},
            {"label", winshun::Json("node.exe")},
            {"description", winshun::Json("留空自动找（%APPDATA%\\npm、Program Files\\nodejs、PATH）；dino 是 Node 脚本，要用它来跑")},
            {"placeholder", winshun::Json(cli.mode == dx::Cli::Mode::Script ? cli.exe : std::string("node.exe"))},
            {"value", winshun::Json(dx::settingText(settings, "nodePath"))},
        }));
        fields.push_back(node("input", {
            {"id", winshun::Json("appPath")},
            {"label", winshun::Json("Dinox.exe")},
            {"description", winshun::Json("留空自动找（卸载登记里的 DisplayIcon、Program Files\\Dinox）；"
                                          "Enter 用它打开笔记：先看 dinoxapp:// 协议是否注册，再直接带链接启动它")},
            {"placeholder", winshun::Json(dx::appExe(settings).empty()
                                              ? std::string("没找到 Dinox.exe")
                                              : winshun::utf8(dx::appExe(settings)))},
            {"value", winshun::Json(dx::settingText(settings, "appPath"))},
        }));
        fields.push_back(node("choice", {
            {"id", winshun::Json("mode")},
            {"label", winshun::Json("搜索方式")},
            {"description", winshun::Json("关键词：dino note search，查本地索引，快、断网也能用（默认）；"
                                          "按意思：dino note semantic，记不清关键词时按意思找，要联网")},
            {"value", winshun::Json(dx::settingText(settings, "mode") == "semantic" ? "semantic" : "keyword")},
            {"options", winshun::Json(winshun::Json::Array {
                 winshun::Json(winshun::Json::Object {{"value", winshun::Json("keyword")},
                                                      {"label", winshun::Json("关键词（默认，本地）")}}),
                 winshun::Json(winshun::Json::Object {{"value", winshun::Json("semantic")},
                                                      {"label", winshun::Json("按意思（语义，联网）")}}),
             })},
        }));
        fields.push_back(node("input", {
            {"id", winshun::Json("boxes")},
            {"label", winshun::Json("只搜这些文件夹")},
            {"description", winshun::Json("留空不限；逗号分隔，可以写文件夹名或路径，例如 工作卡片,软件卡片")},
            {"placeholder", winshun::Json("工作卡片,软件卡片")},
            {"value", winshun::Json(dx::settingText(settings, "boxes"))},
        }));
        fields.push_back(node("input", {
            {"id", winshun::Json("tags")},
            {"label", winshun::Json("只搜这些标签")},
            {"description", winshun::Json("留空不限；逗号分隔，例如 Area/编程,读书卡片")},
            {"placeholder", winshun::Json("Area/编程")},
            {"value", winshun::Json(dx::settingText(settings, "tags"))},
        }));
        fields.push_back(node("slider", {
            {"id", winshun::Json("timeoutMs")},
            {"label", winshun::Json("超时")},
            {"description", winshun::Json("500–10000 ms；dino 一般 0.6 秒左右返回，同步卡住时放宽它")},
            {"min", winshun::Json(500)},
            {"max", winshun::Json(10000)},
            {"step", winshun::Json(500)},
            {"decimals", winshun::Json(0)},
            {"unit", winshun::Json("ms")},
            {"value", winshun::Json(std::max(500, std::min(10000, dx::settingInt(settings, "timeoutMs", 3000))))},
        }));
        fields.push_back(node("slider", {
            {"id", winshun::Json("maxResults")},
            {"label", winshun::Json("最多结果数")},
            {"description", winshun::Json("5–50；也受 Win顺 自己的每屏上限约束")},
            {"min", winshun::Json(5)},
            {"max", winshun::Json(50)},
            {"step", winshun::Json(1)},
            {"decimals", winshun::Json(0)},
            {"unit", winshun::Json("条")},
            {"value", winshun::Json(std::max(5, std::min(50, dx::settingInt(settings, "maxResults", 20))))},
        }));
        fields.push_back(node("toggle", {
            {"id", winshun::Json("offline")},
            {"label", winshun::Json("只用本地缓存")},
            {"description", winshun::Json("打开后给 dino 加 --offline：不等同步，读到的是本机缓存（可能不是最新）")},
            {"value", winshun::Json(dx::settingBool(settings, "offline", false))},
        }));
        sections.push_back(node("section", {
            {"title", winshun::Json("配置")},
            {"subtitle", winshun::Json("保存后由 Win顺 写进 " + iniPath() + " 的 [Plugin.tabortao.dinox-search] 段（Setting.*）")},
            {"children", winshun::Json(std::move(fields))},
        }));
        sections.push_back(node("section", {
            {"title", winshun::Json("测试连接")},
            {"children", winshun::Json(winshun::Json::Array {
                 node("text", {{"id", winshun::Json("testout")},
                               {"variant", winshun::Json("mono")},
                               {"tone", winshun::Json("muted")},
                               {"selectable", winshun::Json(true)},
                               {"text", winshun::Json("还没测过：点下面的「测试连接」")}}),
                 node("text", {{"variant", winshun::Json("caption")},
                               {"tone", winshun::Json("faint")},
                               {"text", winshun::Json("dino --version 验程序和 node，dino doctor 验登录 / 同步 / 索引 / 后台服务 / 数据库，"
                                                      "dino meta stats 验本地库有多少条笔记")}}),
             })},
        }));

        winshun::Json::Array buttons;
        buttons.push_back(node("button", {{"id", winshun::Json("save")},
                                          {"text", winshun::Json("保存")},
                                          {"icon", winshun::Json("ph:check")},
                                          {"variant", winshun::Json("primary")}}));
        buttons.push_back(node("button", {{"id", winshun::Json("reset")},
                                          {"text", winshun::Json("重置为自动")},
                                          {"icon", winshun::Json("ph:arrow-counter-clockwise")},
                                          {"variant", winshun::Json("subtle")}}));
        buttons.push_back(node("button", {{"id", winshun::Json("test")},
                                          {"text", winshun::Json("测试连接")},
                                          {"icon", winshun::Json("ph:plug")},
                                          {"variant", winshun::Json("subtle")}}));
        buttons.push_back(node("button", {{"text", winshun::Json("关闭")},
                                          {"close", winshun::Json(true)}}));

        return winshun::Json(winshun::Json::Object {
            {"id", winshun::Json("main")},
            {"title", winshun::Json("Dinox 笔记搜索 · 设置")},
            {"subtitle", winshun::Json(std::string("tabortao.dinox-search ") + VERSION)},
            {"icon", winshun::Json(ICON)},
            {"width", winshun::Json(760)},
            {"height", winshun::Json(720)},
            {"body", winshun::Json(winshun::Json::Array {
                 node("column", {{"spacing", winshun::Json(14)},
                                 {"children", winshun::Json(std::move(sections))}}),
             })},
            {"footer", winshun::Json(winshun::Json::Object {
                 {"actions", winshun::Json(std::move(buttons))}})},
        });
    }

    void showWindow(const winshun::Json& settings)
    {
        if (!hasHostUi()) {
            // 旧版 Win顺 没有主程序渲染的窗口：退回到插件卡片上的设置表单。
            notifyUser("这个 Win顺 版本不支持插件自己的设置窗口，请在插件卡片里改设置");
            return;
        }
        m_uiSettings = settings.isObject() ? settings : this->settings();
        if (!m_uiValues.isObject())
            m_uiValues = valuesOf(m_uiSettings);
        m_uiOpen = true;
        openUi(windowSpec(), &m_uiCancel);
    }

    void refreshEffective(const winshun::Json& settings)
    {
        const dx::Cli cli = dx::locate(settings, true);
        winshun::Json::Object effective;
        effective["items"] = kvItems(settings, cli);
        winshun::Json::Object patch;
        patch["effective"] = winshun::Json(std::move(effective));
        winshun::Json::Object spec;
        spec["id"] = winshun::Json("main");
        spec["patch"] = winshun::Json(std::move(patch));
        updateUi(winshun::Json(std::move(spec)), &m_uiCancel);
    }

    void notice(const std::string& text, const char* tone)
    {
        winshun::Json::Object notice;
        notice["text"] = winshun::Json(text);
        notice["tone"] = winshun::Json(tone);
        winshun::Json::Object spec;
        spec["id"] = winshun::Json("main");
        spec["notice"] = winshun::Json(std::move(notice));
        updateUi(winshun::Json(std::move(spec)), &m_uiCancel);
    }

    void handleEvent(const winshun::Json& event)
    {
        const std::string type = event["type"].toString();
        if (type == "close") {
            m_uiOpen = false;
            return;
        }
        if (event["values"].isObject())
            m_uiValues = event["values"];
        if (type != "click")
            return;

        const std::string id = event["id"].toString();
        if (id == "save") {
            const winshun::Json settings = merged(m_uiSettings, m_uiValues);
            updateSettings(writable(settings));
            dx::forget();
            m_uiSettings = settings;
            refreshEffective(settings);
            notice("已保存，下一次搜索生效", "ok");
            return;
        }
        if (id == "reset") {
            m_uiValues = winshun::Json(winshun::Json::Object {
                {"cliPath", winshun::Json("")},
                {"nodePath", winshun::Json("")},
                {"appPath", winshun::Json("")},
                {"mode", winshun::Json("keyword")},
                {"tags", winshun::Json("")},
                {"boxes", winshun::Json("")},
                {"timeoutMs", winshun::Json(3000)},
                {"maxResults", winshun::Json(20)},
                {"offline", winshun::Json(false)},
            });
            const winshun::Json settings = merged(m_uiSettings, m_uiValues);
            updateSettings(writable(settings));
            dx::forget();
            m_uiSettings = settings;
            winshun::Json::Object values;
            values["id"] = winshun::Json("main");
            values["values"] = m_uiValues;
            updateUi(winshun::Json(std::move(values)));
            refreshEffective(settings);
            notice("已恢复自动探测", "ok");
            return;
        }
        if (id == "test") {
            const winshun::Json settings = merged(m_uiSettings, m_uiValues);
            const dx::Test result = dx::test(settings);
            const bool ok = result.version.ok || result.stats.ok;
            winshun::Json::Object line;
            line["text"] = winshun::Json(testText(result));
            line["tone"] = winshun::Json(ok ? "ok" : "error");
            winshun::Json::Object patch;
            patch["testout"] = winshun::Json(std::move(line));
            winshun::Json::Object spec;
            spec["id"] = winshun::Json("main");
            spec["patch"] = winshun::Json(std::move(patch));
            updateUi(winshun::Json(std::move(spec)), &m_uiCancel);
            return;
        }
    }

    std::mutex m_uiMutex;
    std::condition_variable m_uiCv;
    std::deque<winshun::Json> m_uiQueue;
    std::thread m_uiThread;
    bool m_uiStopped = false;
    bool m_uiOpen = false;
    // Set on shutdown: a worker waiting for a tool answer returns at once,
    // because that answer comes from serve(), which is already stopping.
    std::atomic_bool m_uiCancel{false};
    winshun::Json m_uiSettings;
    winshun::Json m_uiValues;
};

} // namespace

// wmain: the plugin takes no command-line arguments (everything comes from
// stdin as UTF-8 JSON), but the entry point stays wide so any future arguments
// are Unicode; paths and CLI arguments are converted with winshun::wide().
int wmain()
{
    // Deliberately not destroyed: the settings worker is detached on shutdown
    // (it can only finish after serve() declares the tool channel closed), and
    // the process exits right after serve() returns.
    auto* plugin = new DinoxSearch();
    return plugin->serve();
}