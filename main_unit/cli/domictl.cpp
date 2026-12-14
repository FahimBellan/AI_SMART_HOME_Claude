/**
 * @file domictl.cpp
 * @brief Command line tool for the Domi Hub (use it over SSH on the Pi).
 *        Talks to the local REST API. Run `domictl help` for commands.
 *        See docs/08_CLI.md.
 */
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "httplib.h"
#include "json.hpp"

using nlohmann::json;

namespace {

struct Ctx {
    std::string host = "127.0.0.1";
    int port = 8080;
    std::string token;
    bool raw_json = false;
};

[[noreturn]] void die(const std::string &m)
{
    std::fprintf(stderr, "domictl: %s\n", m.c_str());
    std::exit(1);
}

std::string readToken()
{
    if (const char *t = std::getenv("DOMI_TOKEN")) return t;
    const char *home = std::getenv("HOME");
    std::vector<std::string> paths = {"/var/lib/domi/api_token"};
    if (home) paths.push_back(std::string(home) + "/.config/domi/token");
    for (const auto &p : paths) {
        std::ifstream f(p);
        std::string t;
        if (f >> t) return t;
    }
    return "";
}

json call(const Ctx &c, const std::string &method, const std::string &path, const json &body = json(),
          const std::string &raw_body = "", const std::string &ctype = "application/json")
{
    httplib::Client cli(c.host, c.port);
    cli.set_read_timeout(40);
    cli.set_connection_timeout(5);
    httplib::Headers h;
    if (!c.token.empty()) h.emplace("Authorization", "Bearer " + c.token);
    const std::string b = raw_body.empty() ? (body.is_null() ? "" : body.dump()) : raw_body;
    httplib::Result r;
    if (method == "GET") r = cli.Get(path, h);
    else if (method == "POST") r = cli.Post(path, h, b, ctype);
    else if (method == "PUT") r = cli.Put(path, h, b, ctype);
    else if (method == "PATCH") r = cli.Patch(path, h, b, ctype);
    else if (method == "DELETE") r = cli.Delete(path, h);
    if (!r) die("cannot reach the hub at " + c.host + ":" + std::to_string(c.port) + " (" + httplib::to_string(r.error()) + ")");
    json j;
    try {
        j = json::parse(r->body);
    } catch (...) {
        j = r->body;
    }
    if (r->status == 401) die("not authorised: set DOMI_TOKEN or run as a user that can read /var/lib/domi/api_token");
    if (r->status >= 400) die("error " + std::to_string(r->status) + ": " + (j.is_object() ? j.value("error", r->body) : r->body));
    return j;
}

std::string onoff(bool b) { return b ? "ON " : "off"; }

void printDevices(const json &devs)
{
    std::printf("%-6s %-7s %-22s %-12s %-14s %-8s %-7s %s\n", "ID", "TYPE", "NAME", "ROOM", "PART", "FW", "ONLINE", "LINK");
    for (const auto &d : devs) {
        std::printf("%-6d %-7s %-22.22s %-12.12s %-14.14s %-8s %-7s %s\n", d["id"].get<int>(), d["type"].get<std::string>().c_str(),
                    d["name"].get<std::string>().c_str(), d["room"].get<std::string>().c_str(),
                    d["part_number"].get<std::string>().c_str(), d["fw_version"].get<std::string>().c_str(),
                    d.value("online", false) ? "yes" : "NO", d.value("link", "").c_str());
    }
}

void printDevice(const json &d)
{
    std::printf("Device %d  %s  (%s, %s)\n", d["id"].get<int>(), d["name"].get<std::string>().c_str(), d["type"].get<std::string>().c_str(),
                d["part_number"].get<std::string>().c_str());
    std::printf("  firmware %s  core %s  hw rev %d  serial %s\n", d["fw_version"].get<std::string>().c_str(),
                d["core_version"].get<std::string>().c_str(), d["hw_rev"].get<int>(), d["serial"].get<std::string>().c_str());
    std::printf("  online %s  link %s  uptime %us  error events %d\n", d.value("online", false) ? "yes" : "NO",
                d.value("link", "").c_str(), d.value("uptime_s", 0u), d.value("error_events", 0));
    for (const auto &o : d["outputs"]) {
        std::printf("  out %2d  %s  %-24s %-10s %s%s\n", o["port"].get<int>(), onoff(o["state"].get<bool>()).c_str(),
                    o["name"].get<std::string>().c_str(), o["room"].get<std::string>().c_str(), o["kind"].get<std::string>().c_str(),
                    o["auto_off_s"].get<int>() ? (" auto-off " + std::to_string(o["auto_off_s"].get<int>()) + "s").c_str() : "");
    }
    for (const auto &i : d["inputs"]) std::printf("  in  %2d  %s\n", i["index"].get<int>(), i["name"].get<std::string>().c_str());
    for (const auto &s : d["sensors"]) {
        std::printf("  sensor %d %-12s %-20s %s\n", s["index"].get<int>(), s["kind"].get<std::string>().c_str(),
                    s["name"].get<std::string>().c_str(), s.contains("value") ? s["value"].dump().c_str() : "-");
    }
}

void help()
{
    std::puts(
        "domictl - Domi Hub command line\n"
        "usage: domictl [--host H] [--port P] [--token T] [--json] <command>\n\n"
        "  status                         hub status, bus statistics\n"
        "  devices                        list devices with firmware versions\n"
        "  device <id>                    details of one device\n"
        "  on|off|toggle <id> <port>      switch an output\n"
        "  pulse <id> <port> <ms>         switch on for <ms> milliseconds\n"
        "  pending                        devices waiting to be added\n"
        "  adopt <temp_id> [name] [room]  add a waiting device\n"
        "  reject <temp_id>               ignore a waiting device\n"
        "  rename <id> <name> [room]      rename a device\n"
        "  output <id> <port> <key=value>...  configure an output (name=, room=, kind=, auto_off_s=, interlock_with=, default_on=)\n"
        "  input <id> <index> <name>      name a button\n"
        "  remove <id> [--keep-config]    remove a device (factory-resets it)\n"
        "  identify|reboot|diag <id>      blink / reboot / diagnostics\n"
        "  errors <id> [--clear]          device error log (flash)\n"
        "  faults [--all]                 active faults (or all)\n"
        "  ack <fault_id|all>             acknowledge faults\n"
        "  logs [lines] [level]           hub log tail\n"
        "  loglevel <debug|info|warn|error>\n"
        "  rooms | room add <name> [floor] | room rm <id>\n"
        "  bindings                       list button bindings\n"
        "  bind <src> <input> <event> <dst> <port> [toggle|on|off|pulse] [led]\n"
        "  unbind <binding_id>\n"
        "  scenes | scene run <id> | scene rm <id> | scene add <json>\n"
        "  automations | automation add <json> | automation rm <id>\n"
        "  fw list | fw jobs | fw check | fw upload <file.dfw> | fw update <id> [version] | fw cancel <id>\n"
        "  events                         stream live events (Ctrl-C to stop)\n"
        "  api <METHOD> <path> [json]     raw API call\n");
}

} // namespace

int main(int argc, char **argv)
{
    Ctx c;
    std::vector<std::string> a;
    for (int i = 1; i < argc; i++) {
        const std::string s = argv[i];
        if (s == "--host" && i + 1 < argc) c.host = argv[++i];
        else if (s == "--port" && i + 1 < argc) c.port = std::atoi(argv[++i]);
        else if (s == "--token" && i + 1 < argc) c.token = argv[++i];
        else if (s == "--json") c.raw_json = true;
        else a.push_back(s);
    }
    if (c.token.empty()) c.token = readToken();
    if (a.empty() || a[0] == "help" || a[0] == "-h" || a[0] == "--help") {
        help();
        return 0;
    }
    auto need = [&](size_t n) { if (a.size() < n) die("missing arguments, see 'domictl help'"); };
    auto out = [&](const json &j) { std::cout << j.dump(2) << std::endl; };
    const std::string cmd = a[0];

    if (cmd == "status") {
        out(call(c, "GET", "/api/v1/system"));
    } else if (cmd == "devices") {
        const json d = call(c, "GET", "/api/v1/devices");
        c.raw_json ? out(d) : printDevices(d);
    } else if (cmd == "device") {
        need(2);
        const json d = call(c, "GET", "/api/v1/devices/" + a[1]);
        c.raw_json ? out(d) : printDevice(d);
    } else if (cmd == "on" || cmd == "off" || cmd == "toggle") {
        need(3);
        const json r = call(c, "POST", "/api/v1/devices/" + a[1] + "/outputs/" + a[2], {{"state", cmd}});
        std::printf("device %s port %s is now %s\n", a[1].c_str(), a[2].c_str(), r.value("state", false) ? "ON" : "off");
    } else if (cmd == "pulse") {
        need(4);
        out(call(c, "POST", "/api/v1/devices/" + a[1] + "/outputs/" + a[2], {{"pulse_ms", std::stoi(a[3])}}));
    } else if (cmd == "pending") {
        const json p = call(c, "GET", "/api/v1/pending");
        if (c.raw_json) out(p);
        else if (p.empty()) std::puts("no devices waiting");
        else for (const auto &x : p) std::printf("temp_id %u  %s %s serial %s fw %s via %s\n", x["temp_id"].get<uint32_t>(),
                                              x["type"].get<std::string>().c_str(), x["part_number"].get<std::string>().c_str(),
                                              x["serial"].get<std::string>().c_str(), x["fw_version"].get<std::string>().c_str(),
                                              x["link"].get<std::string>().c_str());
    } else if (cmd == "adopt") {
        need(2);
        const json r = call(c, "POST", "/api/v1/pending/" + a[1] + "/adopt",
                            {{"name", a.size() > 2 ? a[2] : ""}, {"room", a.size() > 3 ? a[3] : ""}});
        std::printf("added as device %d\n", r["id"].get<int>());
    } else if (cmd == "reject") {
        need(2);
        call(c, "DELETE", "/api/v1/pending/" + a[1]);
    } else if (cmd == "rename") {
        need(3);
        json b = {{"name", a[2]}};
        if (a.size() > 3) b["room"] = a[3];
        out(call(c, "PATCH", "/api/v1/devices/" + a[1], b));
    } else if (cmd == "output") {
        need(4);
        json b = json::object();
        for (size_t i = 3; i < a.size(); i++) {
            const auto eq = a[i].find('=');
            if (eq == std::string::npos) die("expected key=value, got " + a[i]);
            const std::string k = a[i].substr(0, eq), v = a[i].substr(eq + 1);
            if (k == "auto_off_s" || k == "interlock_with") b[k] = std::stoi(v);
            else if (k == "default_on" || k == "hidden") b[k] = (v == "1" || v == "true" || v == "yes");
            else b[k] = v;
        }
        out(call(c, "PATCH", "/api/v1/devices/" + a[1] + "/outputs/" + a[2], b));
    } else if (cmd == "input") {
        need(4);
        out(call(c, "PATCH", "/api/v1/devices/" + a[1] + "/inputs/" + a[2], {{"name", a[3]}}));
    } else if (cmd == "remove") {
        need(2);
        const bool keep = a.size() > 2 && a[2] == "--keep-config";
        out(call(c, "DELETE", "/api/v1/devices/" + a[1] + (keep ? "?reset=0" : "")));
    } else if (cmd == "identify" || cmd == "reboot") {
        need(2);
        out(call(c, "POST", "/api/v1/devices/" + a[1] + "/" + cmd));
    } else if (cmd == "diag") {
        need(2);
        out(call(c, "GET", "/api/v1/devices/" + a[1] + "/diagnostics"));
    } else if (cmd == "errors") {
        need(2);
        if (a.size() > 2 && a[2] == "--clear") out(call(c, "DELETE", "/api/v1/devices/" + a[1] + "/errors"));
        else out(call(c, "GET", "/api/v1/devices/" + a[1] + "/errors"));
    } else if (cmd == "faults") {
        const bool all = a.size() > 1 && a[1] == "--all";
        const json f = call(c, "GET", std::string("/api/v1/faults") + (all ? "" : "?active=1"));
        if (c.raw_json) out(f);
        else if (f.empty()) std::puts("no faults");
        else for (const auto &x : f) std::printf("#%llu %-8s dev %-5d %-34s x%-3d %s%s\n", x["id"].get<unsigned long long>(),
                                              x["severity"].get<std::string>().c_str(), x["device"].get<int>(),
                                              x["name"].get<std::string>().c_str(), x["count"].get<int>(),
                                              x["message"].get<std::string>().c_str(), x["acked"].get<bool>() ? " (acked)" : "");
    } else if (cmd == "ack") {
        need(2);
        out(a[1] == "all" ? call(c, "POST", "/api/v1/faults/ack_all") : call(c, "POST", "/api/v1/faults/" + a[1] + "/ack"));
    } else if (cmd == "logs") {
        std::string q = "/api/v1/logs?lines=" + (a.size() > 1 ? a[1] : std::string("100"));
        if (a.size() > 2) q += "&level=" + a[2];
        for (const auto &l : call(c, "GET", q)) std::puts(l.get<std::string>().c_str());
    } else if (cmd == "loglevel") {
        need(2);
        out(call(c, "PUT", "/api/v1/logs/level", {{"level", a[1]}}));
    } else if (cmd == "rooms") {
        out(call(c, "GET", "/api/v1/rooms"));
    } else if (cmd == "room") {
        need(3);
        if (a[1] == "add") out(call(c, "POST", "/api/v1/rooms", {{"name", a[2]}, {"floor", a.size() > 3 ? std::stoi(a[3]) : 0}}));
        else if (a[1] == "rm") out(call(c, "DELETE", "/api/v1/rooms/" + a[2]));
        else die("room add|rm");
    } else if (cmd == "bindings") {
        out(call(c, "GET", "/api/v1/bindings"));
    } else if (cmd == "bind") {
        need(6);
        json b = {{"source", {{"device", std::stoi(a[1])}, {"input", std::stoi(a[2])}, {"event", a[3]}}},
                  {"target", {{"device", std::stoi(a[4])}, {"port", std::stoi(a[5])}}},
                  {"action", a.size() > 6 ? a[6] : "toggle"}};
        if (a.size() > 7) b["led"] = std::stoi(a[7]);
        out(call(c, "POST", "/api/v1/bindings", b));
    } else if (cmd == "unbind") {
        need(2);
        out(call(c, "DELETE", "/api/v1/bindings/" + a[1]));
    } else if (cmd == "scenes") {
        out(call(c, "GET", "/api/v1/scenes"));
    } else if (cmd == "scene") {
        need(3);
        if (a[1] == "run") out(call(c, "POST", "/api/v1/scenes/" + a[2] + "/run"));
        else if (a[1] == "rm") out(call(c, "DELETE", "/api/v1/scenes/" + a[2]));
        else if (a[1] == "add") out(call(c, "POST", "/api/v1/scenes", json::parse(a[2])));
        else die("scene run|rm|add");
    } else if (cmd == "automations") {
        out(call(c, "GET", "/api/v1/automations"));
    } else if (cmd == "automation") {
        need(3);
        if (a[1] == "add") out(call(c, "POST", "/api/v1/automations", json::parse(a[2])));
        else if (a[1] == "rm") out(call(c, "DELETE", "/api/v1/automations/" + a[2]));
        else die("automation add|rm");
    } else if (cmd == "fw") {
        need(2);
        if (a[1] == "list") out(call(c, "GET", "/api/v1/firmware"));
        else if (a[1] == "jobs") out(call(c, "GET", "/api/v1/firmware/jobs"));
        else if (a[1] == "check") out(call(c, "POST", "/api/v1/firmware/check"));
        else if (a[1] == "upload") {
            need(3);
            std::ifstream f(a[2], std::ios::binary);
            if (!f) die("cannot read " + a[2]);
            std::stringstream ss;
            ss << f.rdbuf();
            out(call(c, "POST", "/api/v1/firmware", json(), ss.str(), "application/octet-stream"));
        } else if (a[1] == "update") {
            need(3);
            out(call(c, "POST", "/api/v1/devices/" + a[2] + "/firmware", {{"version", a.size() > 3 ? a[3] : ""}}));
        } else if (a[1] == "cancel") {
            need(3);
            out(call(c, "DELETE", "/api/v1/devices/" + a[2] + "/firmware"));
        } else die("fw list|jobs|check|upload|update|cancel");
    } else if (cmd == "events") {
        httplib::Client cli(c.host, c.port);
        cli.set_read_timeout(3600);
        httplib::Headers h = {{"Authorization", "Bearer " + c.token}};
        cli.Get("/api/v1/events", h, [](const char *d, size_t n) {
            std::fwrite(d, 1, n, stdout);
            std::fflush(stdout);
            return true;
        });
    } else if (cmd == "api") {
        need(3);
        out(call(c, a[1], a[2], a.size() > 3 ? json::parse(a[3]) : json()));
    } else {
        help();
        return 2;
    }
    return 0;
}
