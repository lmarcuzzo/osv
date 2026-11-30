/*
 * httpserver-api plugin: REST control of the Click Modular Router.
 *
 * Endpoints (api-doc/listings/click_plugin.json), unchanged since 2017:
 *   GET  /click_plugin/version             Click plugin version
 *   GET  /click_plugin/running             is Click running
 *   POST /click_plugin/start               start Click with /func.click
 *   POST /click_plugin/stop                stop Click
 *   GET  /click_plugin/read_file           contents of /func.click
 *   POST /click_plugin/write_file          write ?content= to ?path=
 *   GET  /click_plugin/vnf_identification  VNF header of /func.click
 *   GET  /click_plugin/metrics             CPU, disk, memory, net RX/TX
 *   GET  /click_plugin/log                 Click's stderr
 *
 * 2026: ported to the current httpserver-api plugin interface and to Click
 * running on the OSv network stack (no DPDK; ports are FromOSvDevice /
 * ToOSvDevice elements).
 */
#include "click_plugin.hh"
#include "ClickMetrics.hh"
#include "VNFHeader.hh"
#include "autogen/click_plugin.json.hh"

#include <osv/app.hh>
#include <osv/sched.hh>

#include <fstream>
#include <memory>
#include <mutex>
#include <streambuf>
#include <string>
#include <unistd.h>
#include <unordered_map>
#include <vector>

namespace httpserver {
namespace api {
namespace click_plugin {

using namespace std;
using namespace json;
using namespace click_plugin_json;

static const std::string click_ver = "2.0";
static const std::string function_file = "/func.click";
static const std::string log_file = "/click_errors.txt";
static const int control_port = 8001;

static std::mutex lock;
static shared_ptr<osv::application> click_app;
static pid_t click_tid = 0;
static unique_ptr<ClickMetrics> metrics;

// Must be called with lock held.
static bool is_running_locked()
{
    if (!click_tid) {
        return false;
    }
    bool alive = false;
    sched::with_thread_by_id(click_tid, [&](sched::thread* t) {
        alive = t && t->get_status() != sched::thread::status::terminated;
    });
    if (!alive) {
        metrics.reset();
        if (click_app) {
            click_app->join();
            click_app.reset();
        }
        click_tid = 0;
    }
    return alive;
}

static std::string start_click()
{
    std::lock_guard<std::mutex> guard(lock);
    if (is_running_locked()) {
        return "Click is already running";
    }
    // Click reads its function from /func.click and listens on the
    // ControlSocket for metrics and hot reconfiguration.  Its stderr goes to
    // the log file read by /click_plugin/log (see CLICK_LOG_FILE in click.cc).
    std::vector<std::string> args = {
        "/click", "--allow-reconfigure", "-p", std::to_string(control_port), function_file
    };
    std::unordered_map<std::string, std::string> env = {{"CLICK_LOG_FILE", log_file}};
    try {
        click_app = osv::application::run(args[0], args, true, &env);
    } catch (const std::exception& e) {
        return std::string("Error starting Click: ") + e.what();
    }
    click_tid = click_app->get_main_thread_id();
    // Wait for the ControlSocket (or for Click to exit on a bad function).
    for (int i = 0; i < 50 && is_running_locked(); i++) {
        ControlSocket probe("127.0.0.1", control_port);
        if (probe.connected()) {
            metrics.reset(new ClickMetrics(click_tid, control_port));
            return "Sucess: PID " + std::to_string(click_tid);
        }
        usleep(100 * 1000);
    }
    if (!is_running_locked()) {
        return "Error: Click exited, see /click_plugin/log";
    }
    return "Sucess: PID " + std::to_string(click_tid);
}

static std::string stop_click()
{
    std::lock_guard<std::mutex> guard(lock);
    if (!is_running_locked()) {
        return "Click is not running";
    }
    if (metrics) {
        metrics->finish();
    }
    click_app->request_termination();
    for (int i = 0; i < 50; i++) {
        if (!is_running_locked()) {
            return "Success";
        }
        usleep(100 * 1000);
    }
    return "Error while stopping";
}

// Rates (CPU, Net) are computed between two samples.  Requests closer than
// this share the last sample, so several clients (browser tabs, scripts) do
// not shorten each other's measurement window.
static const long min_sample_interval_ms = 400;
static json::Metrics last_metrics;
static long last_metrics_ms = 0;

static json::Metrics get_metrics()
{
    std::lock_guard<std::mutex> guard(lock);
    using namespace std::chrono;
    long now = duration_cast<milliseconds>(osv::clock::wall::now().time_since_epoch()).count();
    bool running = is_running_locked() && metrics;
    if (running && last_metrics_ms && now - last_metrics_ms < min_sample_interval_ms) {
        return last_metrics;
    }
    json::Metrics out;
    out.time_ms = now;
    auto add = [&](int id, const char* name, long value) {
        json::Metric m;
        m.id = id;
        m.name = name;
        m.value = value;
        out.list.push(m);
    };
    add(0, "CPU Usage", running ? metrics->getCPU() : 0);
    add(1, "Disk Usage", running ? metrics->getDisk() : 0);
    add(2, "Memory Usage", running ? metrics->getMemory() : 0);
    add(3, "Net TX", running ? metrics->getNetTX() : 0);
    add(4, "Net RX", running ? metrics->getNetRX() : 0);
    last_metrics = out;
    last_metrics_ms = running ? now : 0;
    return out;
}

static json::VNF_id get_vnf_desc()
{
    json::VNF_id desc;
    // Assign one by one: json_element's copy assignment also copies the
    // field name, so a chained a = b = "" would rename the fields.
    desc.id = "";
    desc.version = "";
    desc.name = "";
    desc.description = "";
    desc.provider = "";
    std::lock_guard<std::mutex> guard(lock);
    if (is_running_locked()) {
        VNFHeader header;
        if (header.headerValidate(function_file)) {
            desc.id = header.headerGet(VNF_ID);
            desc.version = header.headerGet(VNF_VERSION);
            desc.name = header.headerGet(VNF_NAME);
            desc.description = header.headerGet(VNF_DESCRIPTION);
            desc.provider = header.headerGet(VNF_PROVIDER);
        }
    }
    return desc;
}

static std::string read_whole(const std::string& path, bool& ok)
{
    ifstream in(path);
    ok = in.is_open();
    if (!ok) {
        return "";
    }
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

class click_file_writer : public handler_base {
    void handle(const std::string& path, parameters* parts,
                const http::server::request& req, http::server::reply& rep) override
    {
        std::string file = req.get_query_param("path");
        std::string content = req.get_query_param("content");
        if (file.empty()) {
            file = function_file;
        }
        ofstream out(file);
        if (!out.is_open()) {
            reply500(rep, "Cannot write " + file);
            return;
        }
        out << content;
        out.close();
        rep.content.append("OK!!");
        set_headers(rep, "string");
    }
};

void init(routes& routes)
{
    click_plugin_json_init_path("Click Modular Router API");

    click_version.set_handler([](const_req req) {
        return click_ver;
    });

    click_is_running.set_handler([](const_req req) {
        std::lock_guard<std::mutex> guard(lock);
        return is_running_locked();
    });

    click_start.set_handler([](const_req req) {
        return start_click();
    });

    click_stop.set_handler([](const_req req) {
        return stop_click();
    });

    click_vnf_id.set_handler([](const_req req) {
        return get_vnf_desc();
    });

    click_write_file.set_handler(new click_file_writer());

    click_read_file.set_handler([](const_req req) {
        bool ok;
        std::string s = read_whole(function_file, ok);
        return ok ? s : std::string("Error Opening File");
    });

    click_log.set_handler([](const_req req) {
        bool ok;
        std::string s = read_whole(log_file, ok);
        if (!ok) {
            std::lock_guard<std::mutex> guard(lock);
            return std::string(is_running_locked() ? "" : "Click is not running");
        }
        return s;
    });

    click_metrics.set_handler([](const_req req) {
        return get_metrics();
    });
}

}
}
}

extern "C" void httpserver_plugin_register_routes(httpserver::routes* routes)
{
    httpserver::api::click_plugin::init(*routes);
}
