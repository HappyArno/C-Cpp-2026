#include "gomoku.hpp"
#include "httplib.h"
#include "nlohmann/json.hpp"
#include <exception>
#include <iostream>
#include <mutex>
using nlohmann::json;
int main(int argc, char *argv[])
{
    using httplib::Request, httplib::Response;
    using std::chrono::milliseconds;
    httplib::Server server;
    server.set_exception_handler([](const Request &req, Response &res, std::exception_ptr ep) {
        try
        {
            std::rethrow_exception(ep);
        }
        catch (const json::exception &e)
        {
            res.status = 400;
            res.set_content(
                json{{"error", e.what()}}.dump(),
                "application/json"
            );
            return;
        }
        catch (const std::invalid_argument &e)
        {
            res.status = 400;
            res.set_content(
                json{{"error", e.what()}}.dump(),
                "application/json"
            );
            return;
        }
        catch (const std::exception &e)
        {
            std::cerr << e.what() << '\n';
        }
        catch (...)
        {
            std::cerr << "Unknown exception\n";
        }
        res.status = 500;
        res.set_content(
            R"({"error":"Internal server error"})",
            "application/json"
        );
    });
    gomoku::Engine engine("model.lcl");
    std::mutex search_mutex;
    server.Post("/api/think", [&](const Request &req, Response &res) {
        const json data = json::parse(req.body);
        if (!data.is_object() || !data.contains("board"))
            throw std::invalid_argument("Expected a JSON object with a board");
        const json &board = data.at("board");
        if (!board.is_array() || board.size() != gomoku::Cells)
            throw std::invalid_argument("board must contain 225 cells");
        gomoku::Grid grid;
        for (std::size_t i = 0; i < gomoku::Cells; i++)
        {
            const auto cell = board.at(i);
            if (!cell.is_number_integer() || (cell != gomoku::Empty && cell != gomoku::Black && cell != gomoku::White))
                throw std::invalid_argument("Each cell must be 0, 1 or 2");
            grid[i] = cell.get<std::uint8_t>();
        }
        gomoku::Search::Options options;
        if (data.contains("timeout"))
            options.timeout = milliseconds(data.at("timeout").get<std::int64_t>());
        if (data.contains("node_limit"))
            options.node_limit = data.at("node_limit").get<std::uint64_t>();
        gomoku::Search::Result result;
        {
            std::lock_guard lock(search_mutex);
            if (req.is_connection_closed())
                return;
            std::stop_source source;
            std::jthread watcher([&](std::stop_token stop) {
                while (!stop.stop_requested())
                {
                    if (req.is_connection_closed())
                    {
                        source.request_stop();
                        return;
                    }
                    std::this_thread::sleep_for(milliseconds(20));
                }
            });
            result = engine.think(grid, options, source.get_token());
        }
        const json result_json = {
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
        res.set_content(result_json.dump(), "application/json");
    });
    return server.listen("127.0.0.1", 8080) ? 0 : 1;
}