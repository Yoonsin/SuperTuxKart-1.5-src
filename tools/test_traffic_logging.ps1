$ErrorActionPreference = 'Stop'
$repo = Split-Path $PSScriptRoot -Parent
$work = Join-Path $repo 'build/traffic-log-check'
New-Item -ItemType Directory -Force -Path $work | Out-Null
$utf8 = New-Object Text.UTF8Encoding($false)
$source = [IO.File]::ReadAllText((Join-Path $repo 'src/network/stk_host.cpp'))
$methods = ''
foreach ($name in @('updateNetworkStats', 'updateTrafficLogging', 'writeTrafficLog')) {
    $match = [regex]::Match($source, '(?ms)^void STKHost::' + $name + '\(.*?^}')
    if (!$match.Success) { throw "Cannot find $name" }
    $methods += $match.Value + "`n"
}
$header = [IO.File]::ReadAllText((Join-Path $repo 'src/network/stk_host.hpp'))
$fields = [regex]::Match($header, '(?s)    std::atomic<double> m_upload_speed;.*?    void updateNetworkStats\(\);').Value
if (!$fields) { throw 'Cannot find traffic state' }
$test = @'
#include <atomic>
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <locale>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>
#ifdef WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif
namespace fs = std::filesystem;
struct StkTime { static uint64_t now; static uint64_t getMonoTimeMs() { return now; } };
uint64_t StkTime::now = 0;
struct ENetHost { uint32_t totalSentData = 0, totalReceivedData = 0; };
struct Network { ENetHost host; ENetHost* getENetHost() { return &host; } };
struct NetworkTimerSynchronizer { bool synced = true; bool isSynchronised() { return synced; } };
struct NetworkConfig {
    bool server = false;
    static NetworkConfig* get() { static NetworkConfig c; return &c; }
    bool isServer() { return server; }
};
struct FileManager {
    std::string root;
    bool checkAndCreateDirectoryP(const std::string& p) {
        std::error_code e; fs::create_directories(fs::u8path(p), e); return !e;
    }
    bool fileExists(const std::string& p) { return fs::exists(fs::u8path(p)); }
    std::string getUserConfigFile(const std::string& n) { return root + "/" + n; }
} manager, *file_manager = &manager;
namespace FileUtils {
int opens = 0;
FILE* fopenU8Path(const std::string& path, const char* mode) {
    ++opens;
#ifdef WIN32
    return _wfopen(fs::u8path(path).c_str(), L"w");
#else
    return fopen(path.c_str(), mode);
#endif
}
}
namespace Log {
int errors = 0;
template<class... T> void info(const char*, const char*, T...) {}
template<class... T> void error(const char*, const char*, T...) { ++errors; }
}
class STKHost {
public:
    static bool m_traffic_log_enabled;
    static std::string m_traffic_log_directory;
    Network net;
    NetworkTimerSynchronizer timer;
    NetworkTimerSynchronizer* m_nts = &timer;
    std::atomic<int64_t> m_network_timer{ -120000 };
    bool shutdown = false;
__FIELDS__
    STKHost() {
        m_upload_speed = m_download_speed = 0;
        m_speed_sample_ms = m_sent_bytes = m_received_bytes = 0;
        m_traffic_sample_ms = m_traffic_sent_bytes = m_traffic_received_bytes = 0;
        m_traffic_collecting = false; m_traffic_race_active = false;
        m_traffic_failed = false;
    }
    Network* getNetwork() { return &net; }
    bool requestedShutdown() { return shutdown; }
    uint32_t getClientPingToServer() { return 25; }
    void updateTrafficLogging(bool active);
    void tick(uint64_t ms, uint32_t sent = 0, uint32_t received = 0) {
        StkTime::now = ms; net.host.totalSentData += sent;
        net.host.totalReceivedData += received; updateNetworkStats();
    }
};
bool STKHost::m_traffic_log_enabled = false;
std::string STKHost::m_traffic_log_directory;
__METHODS__
using Row = std::vector<std::string>;
std::vector<Row> read(const fs::path& path) {
    std::ifstream in(path); std::vector<Row> rows; std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        Row cells; size_t start = 0, end;
        while ((end = line.find(',', start)) != std::string::npos) {
            cells.push_back(line.substr(start, end - start)); start = end + 1;
        }
        cells.push_back(line.substr(start)); assert(cells.size() == 13);
        rows.push_back(cells);
    }
    return rows;
}
std::vector<fs::path> files(const fs::path& dir) {
    std::vector<fs::path> result;
    if (fs::exists(dir)) for (const auto& f : fs::directory_iterator(dir))
        if (f.path().extension() == ".csv") result.push_back(f.path());
    return result;
}
bool closeEnough(double a, double b) { return std::abs(a - b) < 0.000001; }
int main(int argc, char** argv) {
    assert(argc == 2); fs::path base = fs::u8path(argv[1]);
    manager.root = (base / "default-config-0.10").u8string();
    fs::create_directories(fs::u8path(manager.root));
    {
        STKHost h; h.updateTrafficLogging(true); h.tick(1100, 1000, 2000);
        h.updateTrafficLogging(false); assert(files(fs::u8path(manager.root)).empty());
        assert(!h.m_traffic_collecting && FileUtils::opens == 0);
    }
    STKHost::m_traffic_log_enabled = true;
    {
        STKHost h; h.tick(100, 10000, 20000); // Lobby traffic must be excluded.
        h.updateTrafficLogging(true); h.tick(200);
        h.tick(1200, 10240, 20480); h.updateTrafficLogging(true);
        assert(files(fs::u8path(manager.root)).empty() && FileUtils::opens == 0);
        assert(h.m_traffic_pending_records.size() == 1); // RAM only during the race.
        h.timer.synced = false;
        h.tick(2250, 5376, 10752); h.updateTrafficLogging(false);
        assert(FileUtils::opens == 0); // Wait for the listening thread's final interval.
        assert(closeEnough(h.m_upload_speed.load(), 5120));
        h.tick(2500, 1280, 2560); h.updateTrafficLogging(false);
        auto logs = files(fs::u8path(manager.root)); assert(logs.size() == 1);
        auto rows = read(logs[0]); assert(rows.size() == 4);
        assert(FileUtils::opens == 1 && h.m_traffic_pending_records.empty());
        assert(rows[0][0] == "client_time_ms");
        assert(closeEnough(std::stod(rows[1][9]), 10)); assert(closeEnough(std::stod(rows[1][11]), 81.92));
        assert(rows[1][6] == "1000" && rows[2][6] == "1050" && rows[3][6] == "250");
        uint64_t sent = 0, received = 0;
        for (size_t i = 1; i < rows.size(); ++i) {
            const auto& r = rows[i];
            assert(std::stoll(r[1]) == std::stoll(r[0]) + std::stoll(r[2]));
            assert(closeEnough(std::stod(r[5]), 12.5));
            const double rate = std::stod(r[7]) * 1000 / std::stod(r[6]);
            assert(closeEnough(std::stod(r[9]), rate / 1024));
            assert(closeEnough(std::stod(r[11]), rate * 8 / 1000));
            sent += std::stoull(r[7]); received += std::stoull(r[8]);
        }
        assert(sent == 16896 && received == 33792 && rows[2][3] == "0");
        // A second race gets a new file, even within the same wall-clock second.
        h.updateTrafficLogging(true); h.tick(2600); h.tick(3600, 1024, 2048);
        h.updateTrafficLogging(false); h.tick(3600); h.updateTrafficLogging(false);
        assert(files(fs::u8path(manager.root)).size() == 2 && FileUtils::opens == 2);
    }
    STKHost::m_traffic_log_directory = (base / fs::u8path(u8"\uD55C\uAE00 \uACBD\uB85C/custom")).u8string();
    {
        STKHost h; h.updateTrafficLogging(true); h.tick(4000);
        h.shutdown = true; h.tick(4250, 256, 512); h.updateTrafficLogging(false);
        auto logs = files(fs::u8path(STKHost::m_traffic_log_directory)); assert(logs.size() == 1);
        auto rows = read(logs[0]); assert(rows.size() == 2 && rows[1][6] == "250");
        assert(closeEnough(std::stod(rows[1][9]), 1) && closeEnough(std::stod(rows[1][12]), 16.384));
    }
    {
        STKHost h; h.updateTrafficLogging(true); h.tick(5000);
        h.updateTrafficLogging(false); h.tick(5000, 1); h.updateTrafficLogging(false);
        auto logs = files(fs::u8path(STKHost::m_traffic_log_directory)); assert(logs.size() == 2);
        bool found = false;
        for (const auto& path : logs) {
            auto rows = read(path);
            if (rows[1][6] == "0") { assert(rows[1][7] == "1" && rows[1][9].empty()); found = true; }
        }
        assert(found); // Preserve sub-ms bytes without dividing by zero.
    }
    {
        NetworkConfig::get()->server = true;
        STKHost h; h.m_nts = nullptr; h.m_network_timer = 100;
        const int before = FileUtils::opens;
        h.updateTrafficLogging(true); h.tick(6000); assert(h.m_traffic_collecting);
        // The ENet host counter aggregates all peers' traffic.
        h.tick(7000, 1000 + 2000, 500 + 700); h.updateTrafficLogging(true);
        assert(FileUtils::opens == before && h.m_traffic_pending_records.size() == 1);
        h.updateTrafficLogging(false); h.tick(7250, 300, 120); h.updateTrafficLogging(false);
        assert(FileUtils::opens == before + 1 && h.m_traffic_pending_records.empty());
        bool found = false;
        for (const auto& path : files(fs::u8path(STKHost::m_traffic_log_directory))) {
            if (path.filename().string().find("traffic_log_server_") != 0) continue;
            const auto rows = read(path); assert(rows.size() == 3);
            assert(rows[0][0] == "server_local_time_ms");
            assert(rows[1][0] == "7000" && rows[1][1] == "6900" && rows[1][2] == "-100");
            assert(rows[1][3].empty() && rows[1][4].empty() && rows[1][5].empty());
            assert(std::stoull(rows[1][7]) + std::stoull(rows[2][7]) == 3300);
            assert(std::stoull(rows[1][8]) + std::stoull(rows[2][8]) == 1320);
            assert(closeEnough(std::stod(rows[1][11]), 24));
            found = true;
        }
        assert(found);
        NetworkConfig::get()->server = false;
    }
    std::ofstream(base / "blocked") << "file";
    STKHost::m_traffic_log_directory = (base / "blocked/child").u8string();
    {
        STKHost h; h.updateTrafficLogging(true); h.tick(7000); h.tick(8000, 1);
        h.updateTrafficLogging(true); assert(!h.m_traffic_failed);
        h.updateTrafficLogging(false); h.tick(8250);
        h.updateTrafficLogging(false); assert(h.m_traffic_failed && !h.m_traffic_race_active);
        assert(Log::errors == 1);
    }
    puts("PASS: RAM-only race sampling, batch save, server totals, timing, units, paths, shutdown, errors");
}
'@
$test = $test.Replace('__FIELDS__', $fields).Replace('__METHODS__', $methods)
[IO.File]::WriteAllText((Join-Path $work 'test.cpp'), $test, $utf8)
[IO.File]::WriteAllText((Join-Path $work 'CMakeLists.txt'), @'
cmake_minimum_required(VERSION 3.15)
project(traffic_log_check LANGUAGES CXX)
add_executable(traffic_log_check test.cpp)
target_compile_features(traffic_log_check PRIVATE cxx_std_17)
if(MSVC)
    target_compile_options(traffic_log_check PRIVATE /utf-8 /UNDEBUG)
    target_compile_definitions(traffic_log_check PRIVATE WIN32 _CRT_SECURE_NO_WARNINGS)
else()
    target_compile_options(traffic_log_check PRIVATE -UNDEBUG)
endif()
'@, $utf8)
& cmake -S $work -B (Join-Path $work 'compiled') -G 'Visual Studio 17 2022' -A x64
if ($LASTEXITCODE -ne 0) { throw 'Traffic check configure failed' }
& cmake --build (Join-Path $work 'compiled') --config Release -- /v:minimal /nologo
if ($LASTEXITCODE -ne 0) { throw 'Traffic check build failed' }
$output = Join-Path $work ('output-' + [Guid]::NewGuid().ToString('N'))
& (Join-Path $work 'compiled/Release/traffic_log_check.exe') $output
if ($LASTEXITCODE -ne 0) { throw 'Traffic check failed' }
