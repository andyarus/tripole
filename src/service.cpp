#include "tripole/service.hpp"
#include "tripole/archive.hpp"
#include "tripole/codec.h"

#include <boost/asio.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <deque>
#include <exception>
#include <functional>
#include <iostream>
#include <limits.h>
#include <memory>
#include <mutex>
#include <poll.h>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <unistd.h>
#include <utility>

namespace tripole {
namespace {

namespace asio = boost::asio;
using Tcp = asio::ip::tcp;
using Error = boost::system::error_code;
using Clock = std::chrono::steady_clock;

struct Job {
    Bytes frame;
    bool timeout;
    Clock::time_point arrived;
};

// Поток ввода — единственный производитель. Он начинает читать заголовок
// только при наличии свободного места. Возобновление возвращается через Asio.
class Worker {
public:
    Worker(asio::io_context& io, std::function<void()> resume, const std::string& path)
        : io_(io), resume_(std::move(resume)),
          archive_(path.empty() ? nullptr : std::make_unique<Archive>(path)),
          thread_([this] { run(); })
    {}

    ~Worker() { drain(); }

    bool submit(Job job)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (queue_.size() >= limit) throw std::logic_error("queue overflow");
        queue_.push_back(std::move(job));
        ++received_;
        if (peak_ < limit && queue_.size() == limit) std::cerr << "QUEUE_FULL\n";
        peak_ = std::max(peak_, queue_.size());
        ready_.notify_one();
        return queue_.size() < limit;
    }

    void finish()
    {
        drain();
        // Точный ранг p95 для последних 6000 результатов. Память ограничена
        // независимо от длительности работы службы.
        const auto n = std::min<std::uint64_t>(processed_, latency_.size());
        const auto rank = n ? (95 * n + 99) / 100 - 1 : 0;
        if (n) std::nth_element(latency_.begin(), latency_.begin() + rank, latency_.begin() + n);
        std::cerr << "received=" << received_ << " processed=" << processed_
                  << " peak_queue=" << peak_ << " p95_us=" << latency_[rank]
                  << " samples=" << n << '\n';
        if (failure_) std::rethrow_exception(failure_);
    }

private:
    void drain()
    {
        if (!thread_.joinable()) return;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
            drain_deadline_ = Clock::now() + std::chrono::milliseconds(1500);
        }
        ready_.notify_one();
        thread_.join();
    }

    // Единственный писатель. Если читатель stdout остановлен, не блокируем
    // приём сигнала завершения. Порции до PIPE_BUF включительно атомарны в Linux.
    void write_line(std::string line)
    {
        line += '\n';
        std::size_t offset = 0;
        while (offset < line.size()) {
            pollfd out{STDOUT_FILENO, POLLOUT, 0};
            const int ready = ::poll(&out, 1, 100);
            if (ready < 0 && errno == EINTR) continue;
            if (ready < 0) throw std::system_error(errno, std::generic_category(), "poll stdout");
            if (!ready) {
                std::lock_guard<std::mutex> lock(mutex_);
                if (stopping_ && Clock::now() >= drain_deadline_)
                    throw std::runtime_error("stdout: timeout during shutdown");
                continue;
            }
            const auto count = std::min<std::size_t>(PIPE_BUF, line.size() - offset);
            const auto written = ::write(out.fd, line.data() + offset, count);
            if (written < 0 && (errno == EINTR || errno == EAGAIN)) continue;
            if (written <= 0) throw std::system_error(errno, std::generic_category(), "write stdout");
            offset += static_cast<std::size_t>(written);
        }
    }

    void run() noexcept
    {
        try {
            for (;;) {
                std::unique_lock<std::mutex> lock(mutex_);
                ready_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
                if (queue_.empty()) return;
                const bool resume = !stopping_ && queue_.size() == limit;
                Job job = std::move(queue_.front());
                queue_.pop_front();
                lock.unlock();
                if (resume) asio::post(io_, resume_);

                auto report = analyze(job.frame, job.timeout);
                if (archive_) archive_->publish(job.frame, report);
                const auto elapsed = Clock::now() - job.arrived;
                latency_[processed_ % latency_.size()] =
                    std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count();
                write_line(std::move(report.json));
                ++processed_;
            }
        } catch (...) {
            failure_ = std::current_exception(); // Читается только после join.
            io_.stop();
        }
    }

    static constexpr std::size_t limit = 8;
    asio::io_context& io_;
    std::function<void()> resume_;
    std::unique_ptr<Archive> archive_;
    std::mutex mutex_;
    std::condition_variable ready_;
    std::deque<Job> queue_;
    bool stopping_ = false;
    Clock::time_point drain_deadline_;
    std::size_t peak_ = 0;
    std::uint64_t received_ = 0;
    std::uint64_t processed_ = 0;
    std::array<std::int64_t, 6000> latency_{};
    std::exception_ptr failure_;
    std::thread thread_;
};

// Все обработчики сокета, сигналов и таймера выполняются на одном потоке.
// Новый сеанс начинается только после последнего обработчика чтения старого.
class Server {
public:
    Server(std::uint16_t port, const std::string& path, int timeout_ms)
        : listener_(io_, {asio::ip::address_v4::loopback(), port}),
          timeout_(timeout_ms), worker_(io_, [this] { resume(); }, path)
    {}

    void run()
    {
        signals_.async_wait([this](Error ec, int) {
            if (!ec) io_.stop();
        });
        resume();
        std::cerr << "LISTENING 127.0.0.1:" << listener_.local_endpoint().port() << '\n';
        io_.run();

        // После stop обработчики не вызываются. Буфер живёт до закрытия
        // сокета. Результаты уже принятых кадров дописываются до выхода.
        Error ignored;
        listener_.close(ignored);
        socket_.close(ignored);
        worker_.finish();
    }

private:
    void resume()
    {
        if (socket_.is_open()) {
            read_header();
            return;
        }
        listener_.async_accept(socket_, [this](Error ec) {
            if (ec == asio::error::connection_aborted) return resume();
            if (ec) throw boost::system::system_error(ec);
            read_header();
        });
    }

    void read_header()
    {
        frame_.resize(TRP_HEADER_SIZE);
        read_stage(0);
    }

    void read_stage(std::size_t offset)
    {
        // Один абсолютный срок на весь заголовок или тело. Отмена таймера
        // не отзывает уже поставленный в очередь обработчик старого поколения.
        const auto generation = ++generation_;
        timed_out_ = false;
        timer_.expires_after(timeout_);
        timer_.async_wait([this, generation](Error ec) {
            if (ec || generation != generation_) return;
            timed_out_ = true;
            socket_.cancel();
        });
        // Если к приходу таймера очередная часть уже прочитана ядром ОС,
        // cancel() может не затронуть её. Запрещаем продолжение той же стадии.
        auto remaining = [this](Error ec, std::size_t) -> std::size_t {
            return ec || timed_out_ ? 0 : frame_.size();
        };
        asio::async_read(socket_, asio::buffer(frame_.data() + offset, frame_.size() - offset),
                         remaining, [this, offset](Error, std::size_t n) {
            const auto arrived = Clock::now();
            ++generation_;
            timer_.cancel();
            const auto received = offset + n;
            if (received < frame_.size()) {
                frame_.resize(received);
                close_session();
                // EOF в промежутке между кадрами не является усечённым заголовком.
                if (!received && !timed_out_) return resume();
            } else if (offset == 0) {
                const auto total = frame_size(frame_);
                if (!total) {
                    close_session(); // Нельзя доверять заявленной длине тела.
                } else if (total > TRP_HEADER_SIZE) {
                    frame_.resize(total);
                    return read_stage(TRP_HEADER_SIZE);
                }
            }
            if (worker_.submit({std::move(frame_), timed_out_, arrived})) resume();
        });
    }

    void close_session()
    {
        Error ignored;
        socket_.close(ignored);
    }

    asio::io_context io_;
    asio::signal_set signals_{io_, SIGTERM, SIGINT};
    Tcp::acceptor listener_;
    Bytes frame_;
    Tcp::socket socket_{io_};
    asio::steady_timer timer_{io_};
    std::chrono::milliseconds timeout_;
    std::uint64_t generation_ = 0;
    bool timed_out_ = false;
    Worker worker_;
};

} // namespace

int serve(std::uint16_t port, const std::string& archive, int timeout_ms)
{
    try {
        Server(port, archive, timeout_ms).run();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "IO: " << error.what() << '\n';
        return 4;
    }
}

} // namespace tripole
