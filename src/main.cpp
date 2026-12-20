#include "tripole/codec.h"
#include "tripole/report.hpp"
#ifdef TRIPOLE_SERVICE
#include "tripole/service.hpp"
#endif

#ifdef _WIN32
#include <cstdio>
#include <cwchar>
#include <fcntl.h>
#include <io.h>
#endif
#include <csignal>
#include <fstream>
#include <iostream>
#include <string>

namespace {
using tripole::Bytes;
using tripole::Report;

// Read at most one validated frame and one extra byte. Never allocate
// according to a length from an unchecked header or to an entire file.
template <typename Path> Report replay(const Path* name) {
    std::ifstream in(name, std::ios::binary);
    if (!in) return tripole::io_error();
    Bytes data(TRP_HEADER_SIZE);
    in.read(reinterpret_cast<char*>(data.data()), TRP_HEADER_SIZE);
    if (in.bad()) return tripole::io_error();
    data.resize(static_cast<std::size_t>(in.gcount()));
    const auto length = tripole::frame_size(data);
    if (length) {
        const auto tail = length + 1 - TRP_HEADER_SIZE;
        data.resize(length + 1);
        in.read(reinterpret_cast<char*>(data.data() + TRP_HEADER_SIZE),
                static_cast<std::streamsize>(tail));
        if (in.bad()) return tripole::io_error();
        data.resize(TRP_HEADER_SIZE + static_cast<std::size_t>(in.gcount()));
    }
    return tripole::analyze(data);
}

int usage() {
    std::cerr << "tripole replay FILE.trp\n"
#ifdef TRIPOLE_SERVICE
              << "tripole serve [--port 45454] [--timeout-ms 2000] [--archive DIR]\n"
#endif
              ;
    return 64;
}
#ifdef TRIPOLE_SERVICE
int number(const std::string& s, int limit) {
    if (s.empty()) return -1;
    int n=0;
    for (char ch : s) {
        if (ch<'0' || ch>'9') return -1;
        n=n*10+(ch-'0');
        if (n>limit) return -1;
    }
    return n;
}
#endif
}
#ifdef _WIN32
int wmain(int argc, wchar_t** argv) {
    const bool isReplay = argc == 3 && std::wcscmp(argv[1], L"replay") == 0;
    if (_setmode(_fileno(stdout), _O_BINARY) == -1) return 4;
#else
int main(int argc, char** argv) {
    const bool isReplay = argc == 3 && std::string(argv[1]) == "replay";
#ifdef SIGPIPE
    std::signal(SIGPIPE, SIG_IGN);
#endif
#endif
    try {
        if (isReplay) {
            const auto result=replay(argv[2]);
            std::cout << result.json << std::endl;
            if (!std::cout) return 4;
            if (result.exit_code) std::cerr << "Cannot use measurement" << '\n';
            return result.exit_code;
        }
#ifdef TRIPOLE_SERVICE
        if (argc>=2 && std::string(argv[1])=="serve") {
            int port=45454, timeout=2000;
            std::string archive;
            for (int i=2; i<argc; i+=2) {
                if (i+1>=argc) return usage();
                const std::string option=argv[i], value=argv[i+1];
                if (option=="--port") port=number(value,65535);
                else if (option=="--timeout-ms") timeout=number(value,600000);
                else if (option=="--archive" && !value.empty()) archive=value;
                else return usage();
                if (port<0 || timeout<1) return usage();
            }
            return tripole::serve(static_cast<std::uint16_t>(port),archive,timeout);
        }
#endif
#ifdef _WIN32
        if (argc == 2 && std::wcscmp(argv[1], L"--help") == 0) { usage(); return 0; }
#else
        if (argc==2 && std::string(argv[1])=="--help") { usage(); return 0; }
#endif
        return usage();
    } catch (const std::exception& ex) {
        std::cerr << "tripole: " << ex.what() << '\n';
        return 4;
    }
}
