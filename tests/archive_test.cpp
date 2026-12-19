#include "tripole/archive.hpp"

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <dirent.h>
#include <fstream>
#include <ftw.h>
#include <iostream>
#include <iterator>
#include <memory>
#include <set>
#include <stdexcept>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <system_error>
#include <unistd.h>

namespace {

void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

int remove_entry(const char* file, const struct stat*, int, struct FTW*) {
    return ::remove(file);
}

struct Scratch {
    Scratch() {
        char pattern[] = "/tmp/tripole-archive-XXXXXX";
        require(::mkdtemp(pattern) != nullptr, "mkdtemp");
        path = pattern;
    }
    ~Scratch() { ::nftw(path.c_str(), remove_entry, 16, FTW_DEPTH | FTW_PHYS); }
    std::string path;
};

std::set<std::string> entries(const std::string& path) {
    const auto close = [](DIR* dir) { ::closedir(dir); };
    std::unique_ptr<DIR, decltype(close)> dir(::opendir(path.c_str()), close);
    require(dir != nullptr, "opendir " + path);
    std::set<std::string> names;
    while (const auto* entry = ::readdir(dir.get())) {
        const std::string name = entry->d_name;
        if (name != "." && name != "..") names.insert(name);
    }
    return names;
}

std::string contents(const std::string& path) {
    std::ifstream stream(path, std::ios::binary);
    require(stream.good(), "open " + path);
    return std::string(std::istreambuf_iterator<char>(stream), {});
}

template <typename F>
void expect_failure(F operation, int error) {
    try {
        operation();
    } catch (const std::system_error& e) {
        require(e.code().value() == error, e.what());
        return;
    }
    throw std::runtime_error("expected archive operation to fail");
}

void test_records(const std::string& root) {
    using namespace tripole;
    Archive archive(root + "/");
    auto runs = entries(root);
    require(runs.size() == 1 && runs.begin()->find("run-") == 0, "single run");
    const std::string run = root + "/" + *runs.begin();
    const Report report{0, R"({"session_id":2})"};
    const Bytes frame{0, 1, 255};
    archive.publish(frame, report);
    archive.publish({42}, report);
    archive.publish({13}, {2, R"({"transfer":"interrupted"})"});
    archive.publish({99}, {3, R"({"transfer":"rejected"})"});

    require(contents(run + "/00000001/frame.trp") == std::string("\0\1\xff", 3),
            "preserve all binary bytes");
    require(contents(run + "/00000001/report.json") == report.json + "\n",
            "preserve report");
    require(contents(run + "/00000002/frame.trp") == "*", "repeat measurement ID");
    const std::set<std::string> journal{"report.json"};
    require(entries(run + "/00000003") == journal, "incomplete frame was archived");
    require(entries(run + "/00000004") == journal, "bad frame was archived");

    const auto collision = run + "/00000005";
    require(::mkdir(collision.c_str(), 0700) == 0, "collision setup");
    expect_failure([&] { archive.publish(frame, report); }, EEXIST);
    require(entries(collision).empty(), "destination was overwritten");
    require(entries(run).size() == 5, "staging directory left after rename failure");
    archive.publish(frame, report);
    require(contents(run + "/00000006/report.json") == report.json + "\n", "retry");

    Archive restarted(root);
    restarted.publish({43}, report);
    require(entries(root).size() == 2, "restart reused run folder");
    require(contents(run + "/00000002/frame.trp") == "*", "old entry changed");
    expect_failure([&] { Archive bad(run + "/00000002/frame.trp"); }, ENOTDIR);
}

// The worker writes a complete frame, then a short report and EFBIG.
// Restrict only the child process so the rest of the tests are unaffected.
void test_partial_write(const std::string& root) {
    tripole::Archive archive(root);
    const auto pid = ::fork();
    require(pid != -1, "fork");
    if (pid == 0) {
        const struct rlimit limit{4, 4};
        if (::signal(SIGXFSZ, SIG_IGN) == SIG_ERR || ::setrlimit(RLIMIT_FSIZE, &limit) != 0)
            ::_exit(2);
        try {
            archive.publish({1, 2, 3}, {0, R"({"session_id":1})"});
        } catch (const std::system_error& e) {
            ::_exit(e.code().value() == EFBIG ? 0 : 3);
        } catch (...) {
            ::_exit(4);
        }
        ::_exit(5);
    }
    int status = 0;
    require(::waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0,
            "partial write must propagate EFBIG");
    const auto runs = entries(root);
    require(runs.size() == 1 && entries(root + "/" + *runs.begin()).empty(),
            "partial record leaked");
}

} // namespace

int main() {
    try {
        Scratch temp;
        test_records(temp.path + "/nested/records");
        test_partial_write(temp.path + "/short");
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
