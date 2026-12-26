#include "CLI11.hpp"
#include "gomoku.hpp"
#include "httplib.h"
#include "nlohmann/json.hpp"
#include <algorithm>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>
#include <syncstream>
#include <thread>
#include <type_traits>
namespace
{
using httplib::Request, httplib::Response;
using nlohmann::json;
using std::chrono::duration_cast;
// 区分timeout使用的类型TimeoutDuration和本程序使用的milliseconds，兼容未来可能更改timeout的类型
using std::chrono::milliseconds;
using TimeoutDuration = std::remove_cvref_t<decltype(gomoku::Search::Options::timeout)>;
using namespace std::chrono_literals;
constexpr milliseconds PollInterval = 20ms;
void respond_json(Response &res, const json &data, int status = 200)
{
    res.status = status;
    res.set_header("Cache-Control", "no-store"); // 取消HTTP缓存
    res.set_content(data.dump(), "application/json");
}
void respond_error(Response &res, int status, std::string_view message)
{
    respond_json(res, {{"error", message}}, status);
}
bool is_json_request(const Request &req)
{
    std::string type = req.get_header_value("Content-Type");
    if (auto pos = type.find(';'); pos != std::string::npos)
        type.resize(pos);
    const auto first = type.find_first_not_of(" \t");
    if (first == std::string::npos)
        return false;
    type = type.substr(first, type.find_last_not_of(" \t") - first + 1);
    std::transform(type.begin(), type.end(), type.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return type == "application/json";
}
// nlohmann::json的get<T>()不会自动检查整数转换是否溢出，这里手动实现读取非负整数
std::uint64_t read_unsigned(const json &value, const std::string &name)
{
    if (!value.is_number_integer() || (!value.is_number_unsigned() && value.get<std::int64_t>() < 0))
        throw std::invalid_argument(name + " must be a non-negative integer");
    return value.get<std::uint64_t>();
}
gomoku::Grid parse_grid(const json &data)
{
    if (!data.is_object() || !data.contains("board"))
        throw std::invalid_argument("Expected a JSON object with a board");
    const json &board = data.at("board");
    if (!board.is_array() || board.size() != gomoku::Cells)
        throw std::invalid_argument("board must contain " + std::to_string(gomoku::Cells) + " cells");
    gomoku::Grid grid{};
    for (std::size_t i = 0; i < grid.size(); i++)
    {
        const std::uint64_t cell = read_unsigned(board[i], "Each cell");
        if (cell == gomoku::Empty || cell == gomoku::Black || cell == gomoku::White)
            grid[i] = static_cast<std::uint8_t>(cell);
        else
            throw std::invalid_argument("Each cell must be 0, 1 or 2");
    }
    return grid;
}
gomoku::Search::Options parse_options(const json &data)
{
    gomoku::Search::Options options;
    if (data.contains("timeout"))
    {
        const std::uint64_t value = read_unsigned(data.at("timeout"), "timeout");
        if (value > static_cast<std::uint64_t>(milliseconds::max().count()))
            throw std::invalid_argument("timeout is out of range for milliseconds");
        options.timeout = duration_cast<TimeoutDuration>(milliseconds(value));
    }
    if (data.contains("node_limit"))
        options.node_limit = read_unsigned(data.at("node_limit"), "node_limit");
    if (data.contains("depth"))
    {
        const std::uint64_t value = read_unsigned(data.at("depth"), "depth");
        if (value == 0 || value > gomoku::Cells)
            throw std::invalid_argument("depth must be between 1 and " + std::to_string(gomoku::Cells));
        options.depth = static_cast<int>(value);
    }
    return options;
}
json result_to_json(const gomoku::Search::Result &result)
{
    return {
        {"move", result.move},
        {"score", result.score},
        {"depth", result.depth},
        {"nodes", result.nodes},
        {"evals", result.evals},
        {"hits", result.hits},
        {"leaf_hits", result.leaf_hits},
        {"proof", result.proof},
        {"elapsed_ms", duration_cast<milliseconds>(result.elapsed).count()},
        {"interrupted", result.interrupted}
    };
}
void handle_exception(const Request &req, Response &res, std::exception_ptr ep)
{
    try
    {
        std::rethrow_exception(ep);
    }
    catch (const std::invalid_argument &e)
    {
        respond_error(res, 400, e.what());
        return;
    }
    catch (const std::exception &e)
    {
        std::osyncstream(std::cerr) << req.method << ' ' << req.path << ": " << e.what() << '\n';
    }
    catch (...)
    {
        std::osyncstream(std::cerr) << req.method << ' ' << req.path << ": Unknown exception\n";
    }
    respond_error(res, 500, "Internal server error");
}
void handle_think(const Request &req, Response &res, gomoku::Engine &engine, std::timed_mutex &search_mutex)
{
    if (!is_json_request(req))
    {
        respond_error(res, 415, "Expected Content-Type: application/json");
        return;
    }
    const json data = json::parse(req.body, nullptr, false);
    if (data.is_discarded())
        throw std::invalid_argument("Invalid JSON");
    const auto grid = parse_grid(data);
    const auto options = parse_options(data);

    gomoku::Search::Result result;
    {
        std::unique_lock lock(search_mutex, std::defer_lock);
        while (!lock.try_lock_for(PollInterval))
        {
            if (req.is_connection_closed())
                return;
        }
        if (req.is_connection_closed())
            return;
        std::stop_source source;
        std::mutex watcher_mutex;
        std::condition_variable_any wake;
        // 轮询监听连接是否关闭
        std::jthread watcher([&](std::stop_token stop) { // 这个stop_token用于jthread析构时打断等待
            std::unique_lock watcher_lock(watcher_mutex);
            while (!stop.stop_requested())
            {
                if (req.is_connection_closed())
                {
                    source.request_stop();
                    return;
                }
                // 使用C++20支持stop_token的wait_for，使搜索结束后无需再等待一个轮询周期
                wake.wait_for(watcher_lock, stop, PollInterval, [] { return false; });
            }
        });
        result = engine.think(grid, options, source.get_token());
    }
    if (!req.is_connection_closed())
        respond_json(res, result_to_json(result));
}
} // namespace
int main(int argc, char *argv[])
try
{
    // 使用CLI11解析命令行参数
    std::string model_path = "model.lcl";
    std::string ui_dir = "ui/dist";
    std::string host = "127.0.0.1";
    int port = 8080;
    bool heuristic = false;
    bool no_ui = false;
    CLI::App app("Gomoku HTTP server");
    CLI::Option *model_option = app.add_option("-m,--model", model_path, "Model file path")->capture_default_str();
    CLI::Option *ui_option = app.add_option("-u,--ui", ui_dir, "Static UI directory")->capture_default_str();
    app.add_option("--host", host, "Listen address")->capture_default_str();
    app.add_option("-p,--port", port, "Listen port")->check(CLI::Range(1, 65535))->capture_default_str();
    app.add_flag("--heuristic", heuristic, "Use heuristic evaluation without a model")->excludes(model_option);
    app.add_flag("--no-ui", no_ui, "Run the HTTP API without serving the UI")->excludes(ui_option);
    CLI11_PARSE(app, argc, argv);

    gomoku::Engine engine = heuristic ? gomoku::Engine() : gomoku::Engine(model_path);
    std::timed_mutex search_mutex;

    httplib::Server server;
    server.set_exception_handler(handle_exception);
    server.set_error_handler([](const Request &req, Response &res) {
        if (req.path.starts_with("/api/") && res.body.empty()) // 为空的错误HTTP响应加上JSON错误信息，不影响已经设置了错误信息的响应
            respond_error(res, res.status, "HTTP error " + std::to_string(res.status));
    });
    // 健康检查接口
    server.Get("/api/health", [](const Request &, Response &res) {
        respond_json(res, {{"status", "ok"}});
    });
    // 五子棋引擎接口
    server.Post("/api/think", [&](const Request &req, Response &res) {
        handle_think(req, res, engine, search_mutex);
    });
    if (!no_ui)
    {
        // 尝试挂载网页UI构建产物
        if (std::filesystem::is_regular_file(std::filesystem::path(ui_dir) / "index.html"))
        {
            if (!server.set_mount_point("/", ui_dir))
                throw std::runtime_error("Failed to mount UI: " + ui_dir);
            std::cout << "UI: " << ui_dir << '\n';
        }
        else if (ui_option->count() != 0)
            throw std::runtime_error("UI index.html not found: " + ui_dir);
        else
            std::cout << "UI not found; running in API-only mode\n";
    }
    if (!server.bind_to_port(host, port))
        throw std::runtime_error("Failed to bind " + host + ':' + std::to_string(port));
    const std::string url_host = host.find(':') == std::string::npos ? host : "[" + host + "]"; // 兼容IPv4和IPv6
    std::cout << "Model: " << (heuristic ? "heuristic" : model_path) << '\n'
              << "Listening on http://" << url_host << ':' << port << std::endl;
    return server.listen_after_bind() ? 0 : 1;
}
catch (const std::exception &e)
{
    std::cerr << "Server: " << e.what() << '\n';
    return 1;
}