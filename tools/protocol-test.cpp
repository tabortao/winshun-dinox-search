// protocol-test.cpp — runs the plugin the way Win顺 runs it.
//
// Win顺 starts a resident plugin's exe and speaks JSON-RPC 2.0 over its
// stdin/stdout. This tool does the same (one process per scenario), so the
// plugin can be checked without the launcher: the manifest, the query paths,
// the CLI output parsing, the error rows, actions and details.
//
//     protocol-test.exe <plugin folder> [--offline] [<which scenarios>]
//
// `--offline` leaves out the scenarios that need this machine's real Dinox CLI
// (Chinese search, a real open); everything else runs against a small fake
// dino.cmd in %TEMP%, so GitHub Actions can run the same set.

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <optional>
#include <regex>
#include <string>
#include <vector>

#include "dinox.h"
#include "winshun.h"

#include <windows.h>

namespace {

using winshun::Json;

struct Host {
    PROCESS_INFORMATION process{};
    HANDLE toChild = nullptr;
    HANDLE fromChild = nullptr;
    HANDLE fromErr = nullptr;
    std::string buffer;
    std::string err;
    long long nextId = 1;

    ~Host() { kill(); }

    bool start(const std::wstring& exe)
    {
        SECURITY_ATTRIBUTES inherit{};
        inherit.nLength = sizeof inherit;
        inherit.bInheritHandle = TRUE;

        HANDLE inRead = nullptr, inWrite = nullptr, outRead = nullptr, outWrite = nullptr, errRead = nullptr,
               errWrite = nullptr;
        if (!::CreatePipe(&inRead, &inWrite, &inherit, 0) || !::CreatePipe(&outRead, &outWrite, &inherit, 0)
            || !::CreatePipe(&errRead, &errWrite, &inherit, 0))
            return false;
        ::SetHandleInformation(inWrite, HANDLE_FLAG_INHERIT, 0);
        ::SetHandleInformation(outRead, HANDLE_FLAG_INHERIT, 0);
        ::SetHandleInformation(errRead, HANDLE_FLAG_INHERIT, 0);

        STARTUPINFOW startup{};
        startup.cb = sizeof startup;
        startup.dwFlags = STARTF_USESTDHANDLES;
        startup.hStdInput = inRead;
        startup.hStdOutput = outWrite;
        startup.hStdError = errWrite;

        std::wstring command = L"\"" + exe + L"\"";
        std::vector<wchar_t> writable(command.begin(), command.end());
        writable.push_back(L'\0');
        const BOOL ok = ::CreateProcessW(exe.c_str(), writable.data(), nullptr, nullptr, TRUE,
                                         CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process);
        ::CloseHandle(inRead);
        ::CloseHandle(outWrite);
        ::CloseHandle(errWrite);
        if (!ok) {
            ::CloseHandle(inWrite);
            ::CloseHandle(outRead);
            ::CloseHandle(errRead);
            return false;
        }
        toChild = inWrite;
        fromChild = outRead;
        fromErr = errRead;
        return true;
    }

    void kill()
    {
        if (process.hProcess) {
            ::TerminateProcess(process.hProcess, 0);
            ::WaitForSingleObject(process.hProcess, 2000);
            ::CloseHandle(process.hProcess);
            ::CloseHandle(process.hThread);
            process = {};
        }
        for (HANDLE* handle : {&toChild, &fromChild, &fromErr}) {
            if (*handle) {
                ::CloseHandle(*handle);
                *handle = nullptr;
            }
        }
    }

    void pump()
    {
        for (auto [pipe, sink] : {std::pair<HANDLE, std::string*>{fromChild, &buffer},
                                  std::pair<HANDLE, std::string*>{fromErr, &err}}) {
            DWORD available = 0;
            while (pipe && ::PeekNamedPipe(pipe, nullptr, 0, nullptr, &available, nullptr) && available > 0) {
                char chunk[8192];
                DWORD got = 0;
                const DWORD want = available < sizeof chunk ? available : static_cast<DWORD>(sizeof chunk);
                if (!::ReadFile(pipe, chunk, want, &got, nullptr) || got == 0)
                    break;
                sink->append(chunk, got);
            }
        }
    }

    bool send(const std::string& line)
    {
        const std::string text = line + "\n";
        DWORD moved = 0;
        return ::WriteFile(toChild, text.data(), static_cast<DWORD>(text.size()), &moved, nullptr)
            && moved == text.size();
    }

    // One whole line from the plugin; nullopt on timeout or when it exited.
    std::optional<std::string> readLine(int timeoutMs)
    {
        const auto started = std::chrono::steady_clock::now();
        for (;;) {
            if (const std::size_t nl = buffer.find('\n'); nl != std::string::npos) {
                std::string line = buffer.substr(0, nl);
                buffer.erase(0, nl + 1);
                if (!line.empty() && line.back() == '\r')
                    line.pop_back();
                return line;
            }
            pump();
            if (::WaitForSingleObject(process.hProcess, 0) == WAIT_OBJECT_0) {
                pump();
                if (buffer.empty())
                    return std::nullopt;
            }
            const auto waited = std::chrono::duration_cast<std::chrono::milliseconds>(
                                    std::chrono::steady_clock::now() - started)
                                    .count();
            if (waited > timeoutMs)
                return std::nullopt;
            ::Sleep(5);
        }
    }

    // Sends a request and waits for its answer, skipping notifications.
    std::optional<Json> call(const std::string& method, const Json& params, int timeoutMs)
    {
        const long long id = nextId++;
        Json request(Json::Object {{"jsonrpc", "2.0"},
                                   {"id", id},
                                   {"method", method},
                                   {"params", params}});
        if (!send(request.dump()))
            return std::nullopt;
        for (;;) {
            const auto line = readLine(timeoutMs);
            if (!line)
                return std::nullopt;
            const auto message = Json::parse(*line);
            if (!message || !message->isObject())
                continue;
            if (message->has("method")) {
                answerTool(*message);
                continue;
            }
            if ((*message)["id"].toInt(-1) != id)
                continue;
            if (message->has("error"))
                return Json(Json::Object {{"error", (*message)["error"]}});
            return (*message)["result"];
        }
    }

    // Announcements the plugin sends: winshun/tool calls (answered here, the way
    // the host does), and notifications such as winshun/settings/update or
    // ui/event, which are recorded for the assertions.
    Json::Array tools;
    Json::Array notifications;

    void answerTool(const Json& message)
    {
        const std::string method = message["method"].toString();
        const Json& params = message["params"];
        if (method == "winshun/tool") {
            tools.push_back(Json(Json::Object {{"name", params["name"].toString()},
                                               {"arguments", params["arguments"]}}));
            if (message.has("id")) {
                Json reply(Json::Object {{"jsonrpc", "2.0"},
                                         {"id", message["id"]},
                                         {"result", Json(Json::Object {})}});
                send(reply.dump());
            }
            return;
        }
        notifications.push_back(Json(Json::Object {{"method", method}, {"params", params}}));
    }

    bool waitTool(const std::string& name, Json& arguments, int timeoutMs, std::size_t from = 0)
    {
        const auto started = std::chrono::steady_clock::now();
        std::size_t seen = from;
        for (;;) {
            while (seen < tools.size()) {
                const Json& tool = tools[seen++];
                if (tool["name"].toString() == name) {
                    arguments = tool["arguments"];
                    return true;
                }
            }
            if (std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - started).count() > timeoutMs)
                return false;
            const auto line = readLine(200);
            if (!line)
                continue;
            const auto message = Json::parse(*line);
            if (message && message->isObject() && message->has("method"))
                answerTool(*message);
        }
    }

    bool waitNotification(const std::string& method, Json& params, int timeoutMs)
    {
        const auto started = std::chrono::steady_clock::now();
        std::size_t seen = 0;
        for (;;) {
            while (seen < notifications.size()) {
                const Json& note = notifications[seen++];
                if (note["method"].toString() == method) {
                    params = note["params"];
                    return true;
                }
            }
            if (std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - started).count() > timeoutMs)
                return false;
            const auto line = readLine(200);
            if (!line)
                continue;
            const auto message = Json::parse(*line);
            if (message && message->isObject() && message->has("method"))
                answerTool(*message);
        }
    }

    void event(const std::string& type, const std::string& id, const Json& values)
    {
        Json::Object params;
        params["windowId"] = Json("main");
        params["type"] = Json(type);
        if (!id.empty())
            params["id"] = Json(id);
        if (values.isObject())
            params["values"] = values;
        send(Json(Json::Object {{"jsonrpc", "2.0"},
                                {"method", "ui/event"},
                                {"params", Json(std::move(params))}}).dump());
    }
};

int failures = 0;
std::string current;

void check(bool ok, const std::string& what)
{
    if (ok)
        return;
    ++failures;
    std::printf("      · %s\n", what.c_str());
}

std::string itemText(const Json& item, const char* key)
{
    return item[key].toString();
}

bool anyTitle(const Json::Array& items, const std::string& needle)
{
    for (const Json& item : items) {
        if (itemText(item, "title").find(needle) != std::string::npos)
            return true;
    }
    return false;
}

Json settings(std::initializer_list<std::pair<std::string, Json>> overrides = {})
{
    Json value(Json::Object {
        {"cliPath", ""},
        {"nodePath", ""},
        {"appPath", ""},
        {"mode", "keyword"},
        {"tags", ""},
        {"boxes", ""},
        {"timeoutMs", 3000},
        {"maxResults", 20},
        {"offline", false},
    });
    for (const auto& [key, item] : overrides)
        value.set(key, item);
    return value;
}

// ---------------------------------------------------------------- the fake CLI

std::wstring tempDir()
{
    wchar_t buffer[MAX_PATH] = {};
    const DWORD n = ::GetTempPathW(MAX_PATH, buffer);
    std::wstring base = n > 0 ? std::wstring(buffer, n) : std::wstring(L"C:\\Windows\\Temp\\");
    std::wstring dir = base + L"winshun-dinox-test";
    ::CreateDirectoryW(dir.c_str(), nullptr);
    return dir;
}

// protocol-test 自己所在的文件夹（构建出来的 bin\），stub-app.exe 就在旁边。
std::wstring ownDir()
{
    wchar_t exe[MAX_PATH] = {};
    const DWORD n = ::GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring path(exe, n > 0 ? n : 0);
    const std::size_t slash = path.find_last_of(L'\\');
    return slash == std::wstring::npos ? std::wstring() : path.substr(0, slash + 1);
}

bool writeFile(const std::wstring& path, const std::string& text)
{
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out)
        return false;
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    return out.good();
}

std::string escapeJson(const std::string& text)
{
    const std::string quoted = Json::quote(text);
    return quoted.size() >= 2 ? quoted.substr(1, quoted.size() - 2) : quoted;
}

// A dino.cmd stand-in: canned answers for --version, meta stats, note search,
// note export. ASCII only — cmd would otherwise re-encode Chinese.
struct Fake {
    std::wstring ok;
    std::wstring empty;
    std::wstring fail;
    std::wstring junk;
    std::wstring slow;
    std::wstring sem;
    std::wstring args;
    std::wstring argsLog;
    std::wstring exported;
};

const Fake& fake()
{
    static Fake value;
    static bool made = false;
    if (made)
        return value;
    made = true;

    const std::wstring dir = tempDir();
    value.ok = dir + L"\\dino-ok.cmd";
    value.empty = dir + L"\\dino-empty.cmd";
    value.fail = dir + L"\\dino-fail.cmd";
    value.junk = dir + L"\\dino-junk.cmd";
    value.slow = dir + L"\\dino-slow.cmd";
    value.sem = dir + L"\\dino-sem.cmd";
    value.args = dir + L"\\dino-args.cmd";
    value.argsLog = dir + L"\\dino-args.txt";
    value.exported = dir + L"\\exported-note.md";

    writeFile(value.exported, "# exported\n");

    const std::string searchOk =
        "{\"ok\":true,\"data\":{\"meta\":{\"query\":\"x\",\"returned_count\":2,\"total_count\":9,"
        "\"stale\":false},\"notes\":["
        "{\"id\":\"note-1\",\"title\":\"Project plan\",\"summary\":\"First note body line one\","
        "\"tags\":[\"work\"],\"created_at\":\"2026-07-14 05:19:33.919Z\",\"boxes\":[\"Projects\"]},"
        "{\"id\":\"note-2\",\"title\":\"Second note\",\"summary\":\"\",\"tags\":[],"
        "\"created_at\":\"\",\"boxes\":[]}]}}";
    const std::string searchEmpty =
        "{\"ok\":true,\"data\":{\"meta\":{\"query\":\"x\",\"returned_count\":0,\"total_count\":0,"
        "\"stale\":false},\"notes\":[]}}";
    const std::string failure =
        "{\"ok\":false,\"code\":\"INTERNAL_ERROR\",\"message\":\"The module better-sqlite3 was compiled "
        "against a different Node.js version\",\"recoverable\":false,\"exit_code\":1,"
        "\"suggested_action\":{\"command\":\"dino doctor --format json\",\"reason\":\"Inspect health\"}}";
    const std::string stats =
        "{\"ok\":true,\"data\":{\"stale\":false,\"stats\":{\"notes_count\":792,\"tags_count\":120,"
        "\"boxes_count\":13}}}";
    const std::string semantic =
        "{\"ok\":true,\"data\":{\"meta\":{\"query\":\"x\",\"mode\":\"hybrid\",\"returned_count\":2,"
        "\"total_count\":2,\"stale\":false},\"notes\":["
        "{\"id\":\"note-9\",\"title\":\"Meaning match\",\"score\":0.42,\"tags\":[\"work\"],"
        "\"created_at\":\"2026-07-14 05:19:33.919Z\",\"boxes\":[\"Projects\"]},"
        "{\"id\":\"note-8\",\"title\":\"Second meaning\",\"score\":0.11,\"tags\":[],"
        "\"created_at\":\"\",\"boxes\":[]}]}}";
    const std::string preview =
        "{\"ok\":true,\"data\":{\"stale\":false,\"note\":{\"id\":\"note-1\","
        "\"requested_lines\":14,\"total_lines\":40,\"returned_lines\":14,\"truncated\":true,"
        "\"preview\":\"First note body line one\\nsecond preview line\","
        "\"updated_at\":\"2026-07-14 05:19:33.919Z\"}}}";
    const std::string detail =
        "{\"ok\":true,\"data\":{\"stale\":false,\"count\":1,\"notes\":["
        "{\"id\":\"note-1\",\"content_text\":\"FULL TEXT LINE ONE\\nfull line two\"}]}}";
    const std::string doctor =
        "{\"ok\":true,\"data\":{\"healthy\":true,\"auth\":{\"status\":\"ok\"},"
        "\"sync\":{\"status\":\"ok\"},\"index\":{\"status\":\"ok\"},"
        "\"daemon\":{\"status\":\"ok\"},\"db\":{\"status\":\"ok\"},\"issues\":[]}}";
    const std::string exported = "{\"ok\":true,\"data\":{\"format\":\"markdown\",\"count\":1,\"notes\":[],"
        "\"files\":[{\"id\":\"note-1\",\"path\":\"" + escapeJson(winshun::utf8(value.exported))
        + "\",\"format\":\"markdown\"}]}}";

    auto batch = [&](const std::string& search) {
        return "@echo off\r\n"
               "if \"%~1\"==\"--version\" goto version\r\n"
               "if \"%~2\"==\"stats\" goto stats\r\n"
               "if \"%~2\"==\"export\" goto export\r\n"
               "if \"%~1\"==\"doctor\" goto doctor\r\n"
               "if \"%~2\"==\"semantic\" goto semantic\r\n"
               "if \"%~2\"==\"preview\" goto preview\r\n"
               "if \"%~2\"==\"detail\" goto detail\r\n"
               "if \"%~1\"==\"note\" goto search\r\n"
               "exit /b 1\r\n"
               ":version\r\n"
               "echo 3.5.2\r\n"
               "exit /b 0\r\n"
               ":stats\r\n"
               "echo " + stats + "\r\n"
               "exit /b 0\r\n"
               ":doctor\r\n"
               "echo " + doctor + "\r\n"
               "exit /b 0\r\n"
               ":semantic\r\n"
               "echo " + semantic + "\r\n"
               "exit /b 0\r\n"
               ":preview\r\n"
               "echo " + preview + "\r\n"
               "exit /b 0\r\n"
               ":detail\r\n"
               "echo " + detail + "\r\n"
               "exit /b 0\r\n"
               ":export\r\n"
               "echo " + exported + "\r\n"
               "exit /b 0\r\n"
               ":search\r\n"
               "echo " + search + "\r\n"
               "exit /b 0\r\n";
    };
    writeFile(value.ok, batch(searchOk));
    writeFile(value.empty, batch(searchEmpty));
    writeFile(value.args, "@echo off\r\n"
                          "echo %* > \"" + winshun::utf8(value.argsLog) + "\"\r\n"
                          "echo " + searchOk + "\r\n"
                          "exit /b 0\r\n");
    writeFile(value.sem, batch(searchOk));
    writeFile(value.fail, "@echo off\r\n"
                          "if \"%~1\"==\"--version\" (\r\n"
                          "  echo 3.5.2\r\n"
                          "  exit /b 0\r\n"
                          ")\r\n"
                          "echo " + failure + "\r\n"
                          "exit /b 1\r\n");
    writeFile(value.junk, "@echo off\r\necho this is not json\r\nexit /b 0\r\n");
    writeFile(value.slow, "@echo off\r\nping -n 6 127.0.0.1 >nul\r\nexit /b 0\r\n");
    return value;
}

std::string wideToUtf8(const std::wstring& text)
{
    return winshun::utf8(text);
}

// ---------------------------------------------------------------- one run

struct Run {
    Host host;
    Json result;

    bool up(const std::wstring& exe, const Json& settingsValue)
    {
        if (!host.start(exe)) {
            check(false, "起不来进程");
            return false;
        }
        Json params(Json::Object {{"protocolVersion", "1"},
                                  {"winshun", "0.90.0"},
                                  {"pluginDir", "."},
                                  {"dataDir", "."},
                                  {"locale", "zh"},
                                  {"theme", "light"},
                                  {"settings", settingsValue},
                                  {"capabilities", Json(Json::Object {{"details", true}, {"hostUi", true}})}});
        const auto answer = host.call("initialize", params, 8000);
        check(answer.has_value(), "initialize 没有回答");
        if (answer)
            result = *answer;
        return answer.has_value();
    }

    bool query(const std::string& text, const std::string& trigger = "keyword", const std::string& raw = {},
               int limit = 200, const std::string& kw = "dino")
    {
        Json params(Json::Object {
            {"queryId", 1},
            {"command", "search"},
            {"trigger", trigger},
            {"keyword", trigger == "keyword" ? kw : ""},
            {"text", text},
            {"raw", raw.empty() ? text : raw},
            {"limit", limit},
        });
        const auto started = std::chrono::steady_clock::now();
        const auto answer = host.call("query", params, 15000);
        const long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::steady_clock::now() - started)
                                 .count();
        if (!answer) {
            check(false, "query 没有回答");
            return false;
        }
        result = *answer;
        std::printf("      %.0f ms，%d 条\n", static_cast<double>(ms),
                    static_cast<int>(result["items"].toArray().size()));
        return true;
    }

    const Json::Array& items() const { return result["items"].toArray(); }

    bool close()
    {
        const auto answer = host.call("shutdown", Json(Json::Object {}), 3000);
        check(answer.has_value(), "shutdown 没有回答");
        const DWORD waited = ::WaitForSingleObject(host.process.hProcess, 3000);
        check(waited == WAIT_OBJECT_0, "shutdown 之后进程没有退出");
        DWORD code = 1;
        ::GetExitCodeProcess(host.process.hProcess, &code);
        check(code == 0, "退出码不是 0");
        return failures == 0;
    }
};

std::string readText(const std::wstring& path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return {};
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return text;
}

std::wstring folderOf(const std::wstring& exe)
{
    return exe.substr(0, exe.find_last_of(L"\\/"));
}

Json manifestOf(const std::wstring& exe)
{
    const std::string text = readText(folderOf(exe) + L"\\plugin.json");
    const auto manifest = Json::parse(text);
    check(manifest.has_value(), "plugin.json 读不到或不是 JSON");
    return manifest ? *manifest : Json(Json::Object {});
}

} // namespace

// ---------------------------------------------------------------- scenarios

// The manifest the plugin library cares about, without any host.
static void scenarioManifest(const std::wstring& exe)
{
    const Json manifest = manifestOf(exe);
    if (!manifest.isObject())
        return;
    check(manifest["id"].toString() == "tabortao.dinox-search", "id 不是 tabortao.dinox-search");
    const std::string version = manifest["version"].toString();
    check(version.size() >= 5 && version.find('.') != std::string::npos, "version 不像 x.y.z");
    check(manifest["author"].toString() == "tabortao", "author 不是 tabortao");
    check(manifest["license"].toString() == "MIT", "license 不是 MIT");
    check(manifest["homepage"].toString() == "https://github.com/tabortao/winshun-dinox-search",
          "homepage 不对");
    check(manifest["settingsWindow"].toBool(), "没有开 settingsWindow");
    check(manifest["runtime"]["mode"].toString() == "resident", "runtime.mode 不是 resident");
    check(manifest["runtime"]["program"].toString() == "dinox-search.exe", "runtime.program 不对");
    check(manifest["runtime"]["sandbox"].toString() == "normal", "sandbox 不是 normal");

    const std::wstring folder = folderOf(exe);
    const std::string icon = manifest["icon"].toString();
    check(!icon.empty() && icon.size() > 4 && icon.substr(icon.size() - 4) != ".svg", "icon 缺失或者是 SVG");
    check(::GetFileAttributesW((folder + L"\\" + winshun::wide(icon)).c_str()) != INVALID_FILE_ATTRIBUTES,
          "icon 文件不在插件文件夹里");
    check(::GetFileAttributesW((folder + L"\\README.md").c_str()) != INVALID_FILE_ATTRIBUTES,
          "插件文件夹里没有 README.md（官方 check 要求）");
    check(::GetFileAttributesW((folder + L"\\dinox-search.exe").c_str()) != INVALID_FILE_ATTRIBUTES,
          "插件文件夹里没有 dinox-search.exe");

    // 权限：起子进程 + 打开 dinoxapp:// 要 processes，设置窗口要 ui
    bool processes = false, ui = false, fileReads = false;
    for (const Json& permission : manifest["permissions"].toArray()) {
        if (permission.isString()) {
            const std::string name = permission.toString();
            processes = processes || name == "processes";
            ui = ui || name == "ui";
        } else if (permission.has("files:read")) {
            fileReads = true;
        }
    }
    check(processes, "权限里没有 processes（起 dino、打开 dinoxapp:// 都要它）");
    check(ui, "权限里没有 ui（设置窗口要它）");
    check(fileReads, "权限里没有 files:read（要读 %APPDATA%\\npm 找 dino）");

    // 设置项：九个，类型都得是宿主能写回的
    const Json::Array declared = manifest["settings"].toArray();
    check(declared.size() == 9, "设置项不是 9 个");
    const char* wanted[] = {"cliPath", "nodePath", "appPath", "mode", "tags", "boxes", "timeoutMs",
                            "maxResults", "offline"};
    for (const char* key : wanted) {
        bool found = false;
        for (const Json& setting : declared) {
            if (setting["key"].toString() == key) {
                found = true;
                const std::string type = setting["type"].toString();
                check(type != "password", std::string(key) + " 是 password，宿主不会把值写回");
            }
        }
        check(found, std::string("设置里没有 ") + key);
    }

    // 命令：关键字 dino、动作齐、有 ai 描述
    const Json::Array commands = manifest["commands"].toArray();
    check(commands.size() == 1, "命令不是 1 个");
    if (commands.empty())
        return;
    const Json& command = commands.front();
    check(command["id"].toString() == "search", "命令 id 不是 search");
    bool hasKeyword = false;
    for (const Json& keyword : command["keyword"].toArray())
        hasKeyword = hasKeyword || keyword.toString() == "dino";
    check(hasKeyword, "关键字里没有 dino");
    bool open = false, copy = false, copyref = false, gear = false;
    for (const Json& action : command["actions"].toArray()) {
        const std::string id = action["id"].toString();
        if (id == "open")
            open = true;
        else if (id == "copy")
            copy = true;
        else if (id == "copyref")
            copyref = true;
        else if (id == "settings")
            gear = true;
    }
    check(open && copy && copyref, "清单缺 open / copy / copyref 动作");
    check(gear, "清单缺 settings 动作");
    check(!command["ai"]["description"].toString().empty(), "命令没有 ai.description");
    check(command["cache"]["seconds"].toInt(0) > 0, "没有 cache.seconds");
}

// 触发词：dino 关键词 + 两条正则（旧写法 dinox 也认）；dinoxxx / dinoxapi 不该触发。
static void scenarioTriggers(const std::wstring& exe)
{
    const Json manifest = manifestOf(exe);
    if (!manifest.isObject() || manifest["commands"].toArray().empty())
        return;
    struct Rule {
        std::wregex regex;
        int min;
        int max;
    };
    std::vector<Rule> rules;
    for (const Json& trigger : manifest["commands"].toArray().front()["triggers"].toArray()) {
        const std::string source = trigger["regex"].toString();
        if (source.empty())
            continue;
        try {
            rules.push_back({std::wregex(winshun::wide(source)),
                             static_cast<int>(trigger["minLength"].toInt(0)),
                             static_cast<int>(trigger["maxLength"].toInt(1000))});
        } catch (const std::regex_error&) {
            check(false, "正则编译不了：" + source);
        }
    }
    check(rules.size() >= 2, "正则触发少于两条");
    auto hits = [&rules](const std::wstring& text) {
        for (const Rule& rule : rules) {
            const int length = static_cast<int>(text.size());
            if (length < rule.min || length > rule.max)
                continue;
            if (std::regex_match(text, rule.regex))
                return true;
        }
        return false;
    };
    check(hits(L"dino项目管理"), "dino项目管理 不触发");
    check(hits(L"dino 项目管理"), "dino 项目管理 不触发");
    check(hits(L"dino:项目管理"), "dino:项目管理 不触发");
    check(hits(L"dino PM"), "dino PM 不触发");
    check(hits(L"dinox项目管理"), "旧写法 dinox项目管理 不触发了");
    check(hits(L"dinox 项目管理"), "旧写法 dinox 项目管理 不触发了");
    check(!hits(L"dinoxxx"), "dinoxxx 误触发");
    check(!hits(L"dinoxapi"), "dinoxapi 误触发");
    check(!hits(L"dinoxxx项目管理"), "dinoxxx项目管理 误触发");
    check(!hits(L"dinoxapi项目管理"), "dinoxapi项目管理 误触发");
    check(!hits(L"dino"), "单独 dino 触发了（应该只给提示行）");
    check(!hits(L"dinox"), "单独 dinox 触发了（应该只给提示行）");
    check(!hits(L"indi dino"), "indi dino 误触发");
}

// 文本处理：trim / compact（多行并一行）/ head（按字符边界截断）/ when（UTC 转本机时间）。
static void scenarioText(const std::wstring&)
{
    check(dx::trim("  a  ") == "a", "trim 不对");
    check(dx::compact("a" "\n" "\n" " b" "\t" "c") == "a b c", "compact 没有把换行和连续空格并成一个空格");
    check(dx::head("中文字符串", 2) == "中文…", "head 没有按字符边界截断");
    check(dx::head("abc", 10) == "abc", "head 把短字符串截了");
    check(dx::head("中文", 10) == "中文", "head 给没截断的字符串加了省略号");
    check(dx::when("nope") == "nope", "when 把认不出的时间串显示坏了");
    check(dx::when("2025-04-02 03:01:51Z").size() == 16, "when 认不出没有毫秒的时间");

    const std::string local = dx::when("2026-07-14 05:19:33.919Z");
    const bool shaped = local.size() == 16 && local[4] == '-' && local[7] == '-' && local[10] == ' '
        && local[13] == ':';
    check(shaped, "when 的格式不是 YYYY-MM-DD HH:MM");
    if (shaped) {
        // 05:19Z 换回本机时间，应当还是同一时刻：把结果当本机时间换回 UTC 再比。
        SYSTEMTIME utc{};
        utc.wYear = 2026;
        utc.wMonth = 7;
        utc.wDay = 14;
        utc.wHour = 5;
        utc.wMinute = 19;
        utc.wSecond = 33;
        FILETIME utcFile{};
        ::SystemTimeToFileTime(&utc, &utcFile);

        SYSTEMTIME back{};
        back.wYear = static_cast<WORD>(std::stoi(local.substr(0, 4)));
        back.wMonth = static_cast<WORD>(std::stoi(local.substr(5, 2)));
        back.wDay = static_cast<WORD>(std::stoi(local.substr(8, 2)));
        back.wHour = static_cast<WORD>(std::stoi(local.substr(11, 2)));
        back.wMinute = static_cast<WORD>(std::stoi(local.substr(14, 2)));
        back.wSecond = 0; // when() 只到分钟
        // 本机时间 → UTC：TzSpecificLocalTimeToSystemTime 反着用
        SYSTEMTIME backUtc{};
        FILETIME backFile{};
        const bool converted = ::TzSpecificLocalTimeToSystemTime(nullptr, &back, &backUtc) != FALSE
            && ::SystemTimeToFileTime(&backUtc, &backFile) != FALSE;
        check(converted, "本机时间换不回 UTC");

        ULARGE_INTEGER a{};
        a.LowPart = utcFile.dwLowDateTime;
        a.HighPart = utcFile.dwHighDateTime;
        ULARGE_INTEGER b{};
        b.LowPart = backFile.dwLowDateTime;
        b.HighPart = backFile.dwHighDateTime;
        const long long seconds =
            (static_cast<long long>(a.QuadPart) - static_cast<long long>(b.QuadPart)) / 10000000LL;
        check(seconds > -120 && seconds < 120, "when 没有把 UTC 换成本机时间");
    }
}

// initialize：名字与协议版本。
static void scenarioProtocol(const std::wstring& exe)
{
    Run run;
    if (!run.up(exe, settings()))
        return;
    check(run.result.isObject(), "initialize 的回答不是对象");
    check(run.result["name"].toString() == "Dinox 笔记搜索", "插件的名字不对");
    run.close();
}

// 空关键词：只有一行提示，不调 CLI。
static void scenarioHint(const std::wstring& exe)
{
    Run run;
    if (!run.up(exe, settings({{"cliPath", wideToUtf8(fake().ok)}})))
        return;
    if (run.query("")) {
        check(run.items().size() == 1, "空关键词不止一行");
        check(!run.items().empty() && itemText(run.items().front(), "id") == "hint", "空关键词没有提示行");
        check(!run.items().empty() && run.items().front()["valid"].toBool(true) == false,
              "空关键词的提示行没有 valid=false");
    }
    run.close();
}

// 真结果：标题、第二行、copy、data、details。
static void scenarioResults(const std::wstring& exe)
{
    Run run;
    if (!run.up(exe, settings({{"cliPath", wideToUtf8(fake().ok)}})))
        return;
    if (run.query("project")) {
        const auto& items = run.items();
        check(items.size() == 3, "两条结果 + 一行设置，数量不对");
        check(!items.empty() && itemText(items.front(), "id") == "note-1", "第一行不是 note-1");
        check(!items.empty() && itemText(items.front(), "title") == "Project plan", "标题不是笔记标题");
        check(!items.empty() && itemText(items.front(), "subtitle").find("Projects") != std::string::npos,
              "第二行没有文件夹");
        check(!items.empty() && itemText(items.front(), "subtitle").find("work") != std::string::npos,
              "第二行没有标签");
        check(!items.empty() && itemText(items.front(), "subtitle").find("2026-07-14") != std::string::npos,
              "第二行没有时间");
        check(!items.empty() && itemText(items.front(), "copy") == "First note body line one",
              "copy 不是正文");
        check(items.size() > 1 && itemText(items[1], "copy") == "Second note", "没有正文时 copy 没用标题");
        check(!items.empty() && items.front()["data"]["url"].toString()
                  == "dinoxapp://note/details/note-1",
              "data.url 不是 dinoxapp://note/details/<id>");
        check(!items.empty() && items.front()["details"].toBool(false), "结果行没有 details:true");
    }
    run.close();
}

// 没结果：一行「没有找到」，不编造结果。
static void scenarioEmpty(const std::wstring& exe)
{
    Run run;
    if (!run.up(exe, settings({{"cliPath", wideToUtf8(fake().empty)}})))
        return;
    if (run.query("nothing")) {
        check(anyTitle(run.items(), "没有找到"), "空结果没有说没有找到");
        check(run.items().size() >= 1 && run.items().front()["valid"].toBool(true) == false,
              "空结果的提示行没有 valid=false");
    }
    run.close();
}

// dino 报错：把它的原话摆出来，别假装有结果。
static void scenarioFailure(const std::wstring& exe)
{
    Run run;
    if (!run.up(exe, settings({{"cliPath", wideToUtf8(fake().fail)}})))
        return;
    if (run.query("project")) {
        check(run.items().size() >= 2, "报错时没有提示行");
        check(anyTitle(run.items(), "dino 搜索失败"), "没有说搜索失败");
        bool explains = false;
        for (const Json& item : run.items()) {
            if (itemText(item, "subtitle").find("better-sqlite3") != std::string::npos)
                explains = true;
        }
        check(explains, "没有把 dino 的原话（better-sqlite3）摆出来");
        check(!anyTitle(run.items(), "note-1"), "报错时编造了结果");
        bool settingsRow = false;
        for (const Json& item : run.items())
            settingsRow = settingsRow || itemText(item, "id") == "setup";
        check(settingsRow, "报错时没有「设置」行");
    }
    run.close();
}

// 输出不是 JSON：说看不懂，不猜。
static void scenarioJunk(const std::wstring& exe)
{
    Run run;
    if (!run.up(exe, settings({{"cliPath", wideToUtf8(fake().junk)}})))
        return;
    if (run.query("project"))
        check(anyTitle(run.items(), "看不懂"), "输出不是 JSON 时没有说看不懂");
    run.close();
}

// CLI 找不到：说清楚找过哪里、下一步怎么办。
static void scenarioMissing(const std::wstring& exe)
{
    Run run;
    if (!run.up(exe, settings({{"cliPath", "C:\\definitely\\not\\here\\dinox.js"}})))
        return;
    if (run.query("project")) {
        check(anyTitle(run.items(), "找不到 dino 命令行"), "没找到 CLI 时没有说清楚");
        bool namesPath = false;
        for (const Json& item : run.items())
            if (itemText(item, "subtitle").find("definitely") != std::string::npos)
                namesPath = true;
        check(namesPath, "没有把设置里的路径写出来");
        bool next = false;
        for (const Json& item : run.items())
            if (itemText(item, "title").find("npm i -g") != std::string::npos)
                next = true;
        check(next, "没有给下一步（npm i -g @dinoxx/dinox-cli）");
    }
    run.close();
}

// 超时：按设置的上限停，不无限等。
static void scenarioTimeout(const std::wstring& exe)
{
    Run run;
    if (!run.up(exe, settings({{"cliPath", wideToUtf8(fake().slow)}, {"timeoutMs", 500}})))
        return;
    if (run.query("project")) {
        check(anyTitle(run.items(), "500 ms"), "超时提示没写上限");
        check(anyTitle(run.items(), "返回"), "超时提示不像超时");
    }
    run.close();
}

// 三个动作：复制正文、复制笔记链接、打开。
static void scenarioActions(const std::wstring& exe)
{
    Run run;
    // appPath 指到一个不存在的文件：本机就算装了 Dinox 也不会真去启动它，
    // 这样测的是"打不开 App 时导出 Markdown"那条降级路。
    if (!run.up(exe, settings({{"cliPath", wideToUtf8(fake().ok)},
                               {"appPath", wideToUtf8(tempDir() + L"/no-such-Dinox.exe")}})))
        return;
    if (!run.query("project")) {
        run.close();
        return;
    }
    const Json front = run.items().empty() ? Json(Json::Object {}) : run.items().front();
    const std::string id = itemText(front, "id");

    {
        const auto answer = run.host.call("action", Json(Json::Object {
                                                           {"command", "search"},
                                                           {"action", "copy"},
                                                           {"item", front},
                                                       }),
                                          5000);
        if (answer) {
            const auto& effects = (*answer)["effects"].toArray();
            bool copied = false;
            for (const Json& effect : effects)
                copied = copied || (effect["type"].toString() == "copy"
                                    && effect["text"].toString().find("FULL TEXT LINE ONE") != std::string::npos);
            check(copied, "copy 没有复制 note detail 的全文");
        } else {
            check(false, "copy 没有回答");
        }
    }
    {
        const auto answer = run.host.call("action", Json(Json::Object {
                                                           {"command", "search"},
                                                           {"action", "copyref"},
                                                           {"item", front},
                                                       }),
                                          5000);
        if (answer) {
            const auto& effects = (*answer)["effects"].toArray();
            bool linked = false;
            for (const Json& effect : effects) {
                const std::string text = effect["text"].toString();
                if (effect["type"].toString() == "copy"
                    && text.find("[Project plan](dinoxapp://note/details/" + id + ")") != std::string::npos)
                    linked = true;
            }
            check(linked, "copyref 没有复制 [标题](dinoxapp://note/details/ID)");
        } else {
            check(false, "copyref 没有回答");
        }
    }
    {
        const auto answer = run.host.call("action", Json(Json::Object {
                                                           {"command", "search"},
                                                           {"action", "open"},
                                                           {"item", front},
                                                       }),
                                          8000);
        if (answer) {
            const auto& effects = (*answer)["effects"].toArray();
            bool deep = false, local = false, told = false;
            for (const Json& effect : effects) {
                const std::string type = effect["type"].toString();
                if (type == "open" && effect["url"].toString()
                    == "dinoxapp://note/details/" + id)
                    deep = true;
                if (type == "open" && effect["path"].toString().find("exported-note.md") != std::string::npos)
                    local = true;
                if (type == "notify" && effect["text"].toString().find("Dinox") != std::string::npos)
                    told = true;
            }
            // 装了 Dinox 桌面版就开 dinoxapp://；没装就导出 Markdown 打开并说一声。
            check(deep || local, "open 既没打开 dinoxapp:// 也没打开导出的 Markdown");
            check(deep || told, "降级打开时没有告诉用户");
        } else {
            check(false, "open 没有回答");
        }
    }
    run.close();
}

// details：元数据 + 正文。
static void scenarioDetails(const std::wstring& exe)
{
    Run run;
    if (!run.up(exe, settings({{"cliPath", wideToUtf8(fake().ok)}})))
        return;
    if (!run.query("project")) {
        run.close();
        return;
    }
    if (run.items().empty()) {
        run.close();
        return;
    }
    const auto answer = run.host.call("details", Json(Json::Object {
                                                     {"item", run.items().front()},
                                                     {"text", "project"},
                                                 }),
                                      5000);
    if (answer) {
        const std::string text = (*answer)["text"].toString();
        check(text.find("文件夹：Projects") != std::string::npos, "details 没有文件夹");
        check(text.find("笔记 ID：note-1") != std::string::npos, "details 没有笔记 ID");
        check(text.find("second preview line") != std::string::npos, "details 没有 note preview 的正文");
        check(text.find("共 40 行") != std::string::npos, "details 没说还有多少行");
    } else {
        check(false, "details 没有回答");
    }
    run.close();
}

// `mode` = semantic: dino 按意思找（note semantic），行里带相关度。
static void scenarioSemantic(const std::wstring& exe)
{
    Run run;
    if (!run.up(exe, settings({{"cliPath", wideToUtf8(fake().sem)}, {"mode", "semantic"}})))
        return;
    if (run.query("how to manage a project")) {
        check(run.items().size() >= 3, "语义搜索结果太少");
        if (!run.items().empty()) {
            const Json& front = run.items().front();
            check(itemText(front, "id") == "note-9", "语义搜索第一条不是 note-9");
            const std::string subtitle = itemText(front, "subtitle");
            check(subtitle.find("相关度 42%") != std::string::npos, "语义结果没有相关度");
            check(subtitle.find("Projects") != std::string::npos, "语义结果没有文件夹");
        }
    }
    run.close();
}

// --tags / --boxes：窗口里填的筛选条件要原样进 dino 的参数。
static void scenarioFilters(const std::wstring& exe)
{
    ::DeleteFileW(fake().argsLog.c_str());
    Run run;
    if (!run.up(exe, settings({{"cliPath", wideToUtf8(fake().args)},
                               {"tags", "work"},
                               {"boxes", "Projects"}})))
        return;
    if (run.query("project"))
        check(!run.items().empty(), "带筛选的搜索没有结果");
    run.close();

    std::ifstream in(fake().argsLog);
    std::string argv((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    check(argv.find("note search") != std::string::npos, "没有调用 note search");
    check(argv.find("--tags work") != std::string::npos, "没有把 --tags 传给 dino");
    check(argv.find("--boxes Projects") != std::string::npos, "没有把 --boxes 传给 dino");
    check(argv.find("--select notes.id,notes.title,notes.summary") != std::string::npos,
          "关键词搜索没有用 --select 收窄字段");
    std::printf("      argv：%s\n", argv.c_str());
}

// Enter 打开：本机没注册 dinoxapp:// 时，插件带着笔记链接启动 Dinox.exe——这正是
// 注册表里那条命令会做的事。这里用 stub-app 替身，验证参数真的传对了。
static void scenarioOpenApp(const std::wstring& exe)
{
    // 本机注册了协议的话，Enter 走 ShellExecute，替身收不到东西：说一声跳过。
    if (dx::appRegistered()) {
        std::printf("      跳过：本机注册了 dinoxapp://，Enter 直接交给 Windows\n");
        return;
    }
    const std::wstring stub = ownDir() + L"stub-app.exe";
    const std::wstring log = ownDir() + L"stub-app.argv.txt";
    if (::GetFileAttributesW(stub.c_str()) == INVALID_FILE_ATTRIBUTES) {
        check(false, "找不到 stub-app.exe（构建产物）");
        return;
    }
    ::DeleteFileW(log.c_str());

    Run run;
    if (!run.up(exe, settings({{"cliPath", wideToUtf8(fake().ok)},
                               {"appPath", wideToUtf8(stub)}})))
        return;
    if (!run.query("project")) {
        run.close();
        return;
    }
    const Json front = run.items().empty() ? Json(Json::Object {}) : run.items().front();
    const std::string id = itemText(front, "id");
    const auto answer = run.host.call("action", Json(Json::Object {
                                                       {"command", "search"},
                                                       {"action", "open"},
                                                       {"item", front},
                                                   }),
                                      8000);
    if (!answer) {
        check(false, "open 没有回答");
        run.close();
        return;
    }
    std::string got;
    for (int i = 0; i < 60 && got.empty(); ++i) {
        std::ifstream file(log);
        if (file)
            got.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
        if (got.empty())
            ::Sleep(50);
    }
    check(got.find(std::string("dinoxapp://note/details/") + id) != std::string::npos,
          "启动 Dinox.exe 时没带上这条笔记的链接");
    bool hid = false;
    for (const Json& effect : (*answer)["effects"].toArray())
        hid = hid || effect["type"].toString() == "hide";
    check(hid, "在 Dinox 里打开之后没有收起搜索框");
    run.close();
}

// 设置窗口：ui_open 里六个输入框、当前生效、三个按钮。
static void scenarioSettingsWindow(const std::wstring& exe)
{
    Run run;
    if (!run.up(exe, settings()))
        return;
    run.host.call("showSettings", Json(Json::Object {}), 5000);
    Json spec;
    if (!run.host.waitTool("ui_open", spec, 8000)) {
        check(false, "showSettings 之后没有发 ui_open");
        run.close();
        return;
    }
    const std::string title = spec["title"].toString();
    check(title.find("设置") != std::string::npos, "窗口标题不像设置页");
    const std::string body = spec["body"].dump();
    for (const char* id : {"cliPath", "nodePath", "appPath", "mode", "tags", "boxes", "timeoutMs",
                           "maxResults", "offline", "effective", "testout"})
        check(body.find(std::string("\"") + id + "\"") != std::string::npos,
              std::string("窗口里没有控件 ") + id);
    const std::string footer = spec["footer"].dump();
    for (const char* id : {"save", "reset", "test"})
        check(footer.find(std::string("\"") + id + "\"") != std::string::npos,
              std::string("窗口底部没有按钮 ") + id);
    check(body.find("Plugin.tabortao.dinox-search") != std::string::npos, "没写配置在 WinShun.ini 的哪一段");
    check(body.find("dinoxapp://") != std::string::npos || body.find("Dinox.exe") != std::string::npos
              || body.find("Dinox 桌面版") != std::string::npos,
          "没写打开方式（dinoxapp:// 注册、带链接启动 Dinox.exe，或导出 Markdown 的降级）");
    std::printf("      ui_open：%s\n", title.c_str());
    run.close();
}

// 改表单再保存：值回到宿主（宿主才是往 WinShun.ini 写 Setting.* 的人）。
static void scenarioSave(const std::wstring& exe)
{
    Run run;
    if (!run.up(exe, settings()))
        return;
    run.host.call("showSettings", Json(Json::Object {}), 5000);
    Json spec;
    if (!run.host.waitTool("ui_open", spec, 8000)) {
        check(false, "没有打开窗口");
        run.close();
        return;
    }
    Json values(Json::Object {{"cliPath", "C:\\tools\\dinox.js"},
                              {"nodePath", "C:\\node\\node.exe"},
                              {"mode", "semantic"},
                              {"tags", "work"},
                              {"boxes", "Projects"},
                              {"timeoutMs", 4500},
                              {"maxResults", 33},
                              {"offline", true}});
    run.host.event("change", "maxResults", values);
    run.host.event("click", "save", values);
    Json params;
    if (run.host.waitNotification("winshun/settings/update", params, 8000)) {
        const Json& sent = params["settings"];
        std::printf("      sent：%s\n", sent.dump().c_str());
        check(sent["cliPath"].toString() == "C:\\tools\\dinox.js", "保存没有把 cliPath 送回去");
        check(sent["nodePath"].toString() == "C:\\node\\node.exe", "保存没有把 nodePath 送回去");
        check(sent["timeoutMs"].toInt(0) == 4500, "保存没有把 timeoutMs 送回去");
        check(sent["timeoutMs"].isNumber(), "timeoutMs 不是数字，宿主会忽略它");
        check(sent["maxResults"].toInt(0) == 33, "保存没有把 maxResults 送回去");
        check(sent["offline"].toBool() == true, "保存没有把 offline 送回去");
        check(sent["mode"].toString() == "semantic", "保存没有把 mode 送回去");
        check(sent["tags"].toString() == "work", "保存没有把 tags 送回去");
        check(sent["boxes"].toString() == "Projects", "保存没有把 boxes 送回去");
        std::printf("      settings/update：timeoutMs=%d maxResults=%d offline=%s\n",
                    static_cast<int>(sent["timeoutMs"].toInt(0)), static_cast<int>(sent["maxResults"].toInt(0)),
                    sent["offline"].toBool() ? "true" : "false");
    } else {
        check(false, "保存没有发 winshun/settings/update");
    }
    run.close();
}

// 重置为自动：每一个设置回到默认值。
static void scenarioReset(const std::wstring& exe)
{
    Run run;
    if (!run.up(exe, settings({{"cliPath", "C:\\x.js"}, {"nodePath", "C:\\n.exe"}, {"timeoutMs", 9000},
                               {"maxResults", 40}, {"offline", true}})))
        return;
    run.host.call("showSettings", Json(Json::Object {}), 5000);
    Json spec;
    if (!run.host.waitTool("ui_open", spec, 8000)) {
        check(false, "没有打开窗口");
        run.close();
        return;
    }
    run.host.event("click", "reset", Json(Json::Object {}));
    Json params;
    if (run.host.waitNotification("winshun/settings/update", params, 8000)) {
        const Json& sent = params["settings"];
        std::printf("      sent：%s\n", sent.dump().c_str());
        check(sent["cliPath"].toString().empty(), "重置后 cliPath 不是空");
        check(sent["nodePath"].toString().empty(), "重置后 nodePath 不是空");
        check(sent["timeoutMs"].toInt(0) == 3000, "重置后 timeoutMs 不是 3000");
        check(sent["maxResults"].toInt(0) == 20, "重置后 maxResults 不是 20");
        check(sent["offline"].toBool() == false, "重置后 offline 不是 false");
        check(sent["mode"].toString() == "keyword", "重置后 mode 不是 keyword");
        check(sent["tags"].toString().empty() && sent["boxes"].toString().empty(),
              "重置后 tags / boxes 不是空");
    } else {
        check(false, "重置没有发 winshun/settings/update");
    }
    run.close();
}

// 测试连接：两行，带耗时和结果。
static void scenarioTest(const std::wstring& exe)
{
    Run run;
    if (!run.up(exe, settings({{"cliPath", wideToUtf8(fake().ok)}})))
        return;
    run.host.call("showSettings", Json(Json::Object {}), 5000);
    Json spec;
    if (!run.host.waitTool("ui_open", spec, 8000)) {
        check(false, "没有打开窗口");
        run.close();
        return;
    }
    run.host.event("click", "test", Json(Json::Object {}));
    Json patch;
    if (run.host.waitTool("ui_update", patch, 20000)) {
        const std::string text = patch.dump();
        check(text.find("dino --version") != std::string::npos, "测试结果里没有 version 那行");
        check(text.find("dino doctor") != std::string::npos, "测试结果里没有 doctor 那行");
        check(text.find("healthy") != std::string::npos, "doctor 那行没说体检结论");
        check(text.find("dino meta stats") != std::string::npos, "测试结果里没有 stats 那行");
        check(text.find("3.5.2") != std::string::npos, "version 那行没有版本号");
        check(text.find("792") != std::string::npos, "stats 那行没有笔记数");
        check(text.find("ms") != std::string::npos, "测试结果没有耗时");
        std::printf("      ui_update：%s\n", patch["patch"]["testout"]["text"].toString().c_str());
    } else {
        check(false, "测试连接没有更新界面");
    }
    run.close();
}

// 本机真的 dinox：中文关键词、无空格正则、关键字模式。
static void scenarioReal(const std::wstring& exe)
{
    Run run;
    if (!run.up(exe, settings()))
        return;
    if (run.query("项目管理", "keyword")) {
        const auto& items = run.items();
        check(!items.empty() && itemText(items.front(), "id") != "hint", "中文关键词没有结果");
        check(!items.empty() && items.front()["data"].isObject(), "结果没有 data");
        check(!items.empty() && itemText(items.front(), "subtitle").size() > 0, "结果没有第二行");
    }
    if (run.query("dino项目管理", "regex", "dino项目管理")) {
        const auto& items = run.items();
        check(!items.empty() && itemText(items.front(), "id") != "hint", "dino项目管理 没有结果");
        bool clean = true;
        for (const Json& item : items)
            if (itemText(item, "title").find("dino项目管理") != std::string::npos)
                clean = false;
        check(clean, "触发词 dino 还留在关键词里");
    }
    run.close();
}

// ---------------------------------------------------------------- main

int main(int argc, char** argv)
{
    if (argc < 2) {
        std::printf("用法：protocol-test.exe <plugin folder> [--offline] [<scenario> …]\n");
        return 2;
    }
    const std::wstring folder = winshun::wide(argv[1]);
    const std::wstring exe = folder + L"\\dinox-search.exe";
    if (::GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES) {
        std::printf("找不到 %ls，先构建\n", exe.c_str());
        return 2;
    }

    bool offline = false;
    std::vector<std::string> wanted;
    for (int i = 2; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--offline")
            offline = true;
        else
            wanted.push_back(arg);
    }
    auto run = [&wanted](const std::string& name, void (*scenario)(const std::wstring&),
                         const std::wstring& exePath) {
        if (!wanted.empty() && std::find(wanted.begin(), wanted.end(), name) == wanted.end())
            return;
        current = name;
        std::printf("  %s\n", name.c_str());
        scenario(exePath);
    };

    const auto started = std::chrono::steady_clock::now();
    run("manifest", scenarioManifest, exe);
    run("triggers", scenarioTriggers, exe);
    run("text", scenarioText, exe);
    run("protocol", scenarioProtocol, exe);
    run("hint", scenarioHint, exe);
    run("results", scenarioResults, exe);
    run("empty", scenarioEmpty, exe);
    run("failure", scenarioFailure, exe);
    run("junk", scenarioJunk, exe);
    run("missing", scenarioMissing, exe);
    run("timeout", scenarioTimeout, exe);
    run("actions", scenarioActions, exe);
    run("filters", scenarioFilters, exe);
    run("semantic", scenarioSemantic, exe);
    run("open-app", scenarioOpenApp, exe);
    run("details", scenarioDetails, exe);
    run("settings-window", scenarioSettingsWindow, exe);
    run("save", scenarioSave, exe);
    run("reset", scenarioReset, exe);
    run("test", scenarioTest, exe);
    if (!offline)
        run("real", scenarioReal, exe);
    else
        std::printf("  real（本机 dinox）跳过：--offline\n");

    const long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - started)
                             .count();
    std::printf("\n%d 个失败，%lld ms%s\n", failures, ms, offline ? "（--offline）" : "");
    return failures == 0 ? 0 : 1;
}