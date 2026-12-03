#include "asio_client_reactor.hpp"

#include <asio.hpp>
#ifdef _WIN32
#include <asio/windows/stream_handle.hpp>
#include <windows.h>
#else
#include <cstring>
#include <sys/un.h>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>


#include "framework/core/native_thread.hpp"
#include "framework/core/sleep.hpp"
#include "framework/core/spin_lock.hpp"

namespace fw::detail {

namespace {

constexpr std::size_t kReadChunk = 64u * 1024u;
constexpr std::size_t kWriteChunk = 64u * 1024u;
constexpr auto kTick = std::chrono::milliseconds(50);

using ReadHandler = std::function<void(const asio::error_code&, std::size_t)>;
using WriteHandler = std::function<void(const asio::error_code&, std::size_t)>;

struct IStream {
    virtual ~IStream() = default;
    virtual void async_read_some(asio::mutable_buffer buffer, ReadHandler handler) = 0;
    virtual void async_write_some(asio::const_buffer buffer, WriteHandler handler) = 0;
    virtual void close() = 0;
};

struct TcpStream final : IStream {
    explicit TcpStream(asio::io_context& io) : socket(io) {}

    void async_read_some(asio::mutable_buffer buffer, ReadHandler handler) override {
        socket.async_read_some(buffer, std::move(handler));
    }
    void async_write_some(asio::const_buffer buffer, WriteHandler handler) override {
        socket.async_write_some(buffer, std::move(handler));
    }
    void close() override {
        asio::error_code ignored;
        socket.close(ignored);
    }

    asio::ip::tcp::socket socket;
};

#ifndef _WIN32
struct LocalStream final : IStream {
    explicit LocalStream(asio::io_context& io) : socket(io) {}

    void async_read_some(asio::mutable_buffer buffer, ReadHandler handler) override {
        socket.async_read_some(buffer, std::move(handler));
    }
    void async_write_some(asio::const_buffer buffer, WriteHandler handler) override {
        socket.async_write_some(buffer, std::move(handler));
    }
    void close() override {
        asio::error_code ignored;
        socket.close(ignored);
    }

    asio::local::stream_protocol::socket socket;
};

std::string unix_socket_path(const std::string& name) { return "/tmp/" + name + ".sock"; }
#endif

#ifdef _WIN32
struct PipeStream final : IStream {
    PipeStream(asio::io_context& io, HANDLE handle) : stream(io, handle) {}

    void async_read_some(asio::mutable_buffer buffer, ReadHandler handler) override {
        stream.async_read_some(buffer, std::move(handler));
    }
    void async_write_some(asio::const_buffer buffer, WriteHandler handler) override {
        stream.async_write_some(buffer, std::move(handler));
    }
    void close() override {
        asio::error_code ignored;
        stream.close(ignored);
    }

    asio::windows::stream_handle stream;
};

std::wstring pipe_path(const std::string& name) {
    if (name.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, 0, name.data(),
                                         static_cast<int>(name.size()), nullptr, 0);
    if (size <= 0) return {};
    std::wstring wide(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, name.data(), static_cast<int>(name.size()),
                        wide.data(), size);
    return L"\\\\.\\pipe\\" + wide;
}
#endif

void complete_stopped(const std::shared_ptr<ClientRequest>& req) {
    if (!req || req->done.exchange(true)) return;
    try {
        if (req->on_complete) {
            req->on_complete(make_error(ErrorCode::NetworkError, "客户端 reactor 已停止"));
        }
    } catch (...) {
        // stop() 中逐个收口：一个回调抛异常不得阻断后续请求完成。
    }
    // 不在 io 线程清空 reactor_keepalive：那会析构 reactor 并 join 当前线程。
}

bool rejected_before_io(const std::shared_ptr<ClientRequest>& req) {
    const bool cancelled = req->cancel && req->cancel->is_cancelled() &&
                           !req->delivered.load(std::memory_order_acquire);
    return req->done.load(std::memory_order_acquire) || cancelled ||
           detail::expired(req->deadline);
}

// 与 native 客户端同理：io 线程内完成请求时不能释放最后一个 reactor 强引用，
// 否则 ~Impl()->stop()->join(当前 io 线程) 会死锁/抛异常。摘除后由 stop() 在
// 调用线程统一释放。
struct ReactorRefs {
    void add(const std::shared_ptr<ClientRequest>& req) {
        auto keepalive = std::move(req->reactor_keepalive);
        auto callback = std::make_shared<ClientRequest::Complete>(std::move(req->on_complete));
        std::lock_guard<fw::SpinLock> lock(mu);
        if (keepalive) refs.push_back(std::move(keepalive));
        if (*callback) refs.push_back(std::move(callback));
    }

    void clear() {
        std::lock_guard<fw::SpinLock> lock(mu);
        refs.clear();
    }

    fw::SpinLock mu;
    std::vector<std::shared_ptr<void>> refs;
};

} // namespace

struct AsioClientReactor::Impl : public std::enable_shared_from_this<Impl> {
    struct State {
        explicit State(asio::io_context& io)
            : strand(asio::make_strand(io)), timer(io) {}

        asio::strand<asio::io_context::executor_type> strand;
        std::shared_ptr<ClientRequest> req;
        std::unique_ptr<IStream> stream;
        asio::steady_timer timer;
        bool connected{false};
    };

    Impl() : work_(asio::make_work_guard(io_)) {}

    ~Impl() { stop(); }

    WsaGuard wsa_;
    asio::io_context io_;
    std::optional<asio::executor_work_guard<asio::io_context::executor_type>> work_;
    std::vector<fw::detail::NativeThread> workers_;
    std::atomic<bool> running_{false};

    fw::SpinLock queue_lock_;
    std::vector<std::shared_ptr<ClientRequest>> submissions_;

    fw::SpinLock states_lock_;
    std::map<std::uint64_t, std::shared_ptr<State>> states_;
    ReactorRefs deferred;

    void start() {
        if (running_.exchange(true)) return;
        for (std::size_t i = 0; i < 2; ++i) {
            workers_.emplace_back([self = shared_from_this()] { self->io_.run(); });
        }
    }

    void stop() {
        if (!running_.exchange(false)) return;
        if (work_) work_->reset();
        io_.stop();
        for (auto& worker : workers_) {
            if (worker.joinable()) worker.join();
        }
        workers_.clear();

        // io_context 已停，残余请求在此收口，确保等待方一定能醒来。
        std::vector<std::shared_ptr<State>> remaining;
        {
            std::lock_guard<fw::SpinLock> lock(states_lock_);
            for (auto& [id, state] : states_) {
                (void)id;
                remaining.push_back(state);
            }
            states_.clear();
        }
        for (auto& state : remaining) {
            if (state->stream) state->stream->close();
            complete_stopped(state->req);
        }
        std::vector<std::shared_ptr<ClientRequest>> queued;
        {
            std::lock_guard<fw::SpinLock> lock(queue_lock_);
            for (auto& req : submissions_) queued.push_back(req);
            submissions_.clear();
        }
        for (auto& req : queued) complete_stopped(req);
        // 已回到调用线程：此时释放 reactor 自引用不会 self-join
        deferred.clear();
    }

    void submit(const std::shared_ptr<ClientRequest>& request) {
        if (!request) return;
        bool rejected = false;
        {
            std::lock_guard<fw::SpinLock> lock(queue_lock_);
            rejected = !running_.load(std::memory_order_acquire);
            if (!rejected) submissions_.push_back(request);
        }
        if (rejected) {
            complete_stopped(request);
            return;
        }
        asio::post(io_, [weak = weak_from_this()] {
            if (auto self = weak.lock()) self->drain_submissions();
        });
    }

    void drain_submissions() {
        for (;;) {
            if (!running_.load(std::memory_order_acquire)) return;
            std::shared_ptr<ClientRequest> request;
            {
                std::lock_guard<fw::SpinLock> lock(queue_lock_);
                if (submissions_.empty()) return;
                request = std::move(submissions_.back());
                submissions_.pop_back();
            }
            if (rejected_before_io(request)) {
                const bool cancelled = request->cancel &&
                                       request->cancel->is_cancelled() &&
                                       !request->delivered.load(std::memory_order_acquire);
                auto state = std::make_shared<State>(io_);
                state->req = request;
                finish(state, fail_client_result(request,
                           cancelled ? "调用已取消" : "请求超时"));
                continue;
            }
            begin_request(std::move(request));
        }
    }

    void begin_request(std::shared_ptr<ClientRequest> request) {
        auto state = std::make_shared<State>(io_);
        state->req = std::move(request);
        {
            std::lock_guard<fw::SpinLock> lock(states_lock_);
            states_[state->req->id] = state;
        }
        arm_timer(state);

        const auto& req = state->req;
#ifdef _WIN32
        if (req->is_pipe) {
            const HANDLE handle = CreateFileW(pipe_path(req->path).c_str(),
                                              GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                                              OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
            if (handle == INVALID_HANDLE_VALUE) {
                finish(state, fail_client_result(req, "命名管道连接失败"));
                return;
            }
            state->stream = std::make_unique<PipeStream>(io_, handle);
            state->connected = true;
            asio::post(state->strand, [weak = weak_from_this(), state] {
                if (auto self = weak.lock()) self->post_write(state);
            });
            return;
        }
#endif
        if (req->is_pipe) {
#ifndef _WIN32
            auto stream = std::make_unique<LocalStream>(io_);
            auto& socket = stream->socket;
            socket.async_connect(
                asio::local::stream_protocol::endpoint(unix_socket_path(req->path)),
                asio::bind_executor(
                    state->strand,
                    [weak = weak_from_this(), state, stream = std::move(stream)](
                        const asio::error_code& connect_ec) mutable {
                        auto self = weak.lock();
                        if (!self) return;
                        if (connect_ec) {
                            self->finish(state,
                                         fail_client_result(state->req, "连接服务端失败"));
                            return;
                        }
                        state->stream = std::move(stream);
                        state->connected = true;
                        self->post_write(state);
                    }));
#endif
            return;
        }

        asio::error_code ec;
        const auto address = asio::ip::make_address(req->host, ec);
        if (ec) {
            finish(state, fail_client_result(req, "非法的服务端地址: " + req->host));
            return;
        }
        auto stream = std::make_unique<TcpStream>(io_);
        auto& socket = stream->socket;
        socket.async_connect(
            asio::ip::tcp::endpoint(address, req->port),
            asio::bind_executor(
                state->strand,
                [weak = weak_from_this(), state, stream = std::move(stream)](
                    const asio::error_code& connect_ec) mutable {
                    auto self = weak.lock();
                    if (!self) return;
                    if (connect_ec) {
                        self->finish(state, fail_client_result(state->req, "连接服务端失败"));
                        return;
                    }
                    asio::error_code ignored;
                    stream->socket.set_option(asio::ip::tcp::no_delay(true), ignored);
                    state->stream = std::move(stream);
                    state->connected = true;
                    self->post_write(state);
                }));
    }

    void arm_timer(const std::shared_ptr<State>& state) {
        state->timer.expires_after(kTick);
        auto weak = weak_from_this();
        state->timer.async_wait(asio::bind_executor(
            state->strand, [weak, state](const asio::error_code& ec) {
                if (ec) return;
                auto self = weak.lock();
                if (!self || state->req->done.load()) return;
                const bool cancelled = state->req->cancel &&
                                       state->req->cancel->is_cancelled() &&
                                       !state->req->delivered.load();
                if (cancelled) {
                    self->finish(state, fail_client_result(state->req, "调用已取消"));
                    return;
                }
                if (detail::expired(state->req->deadline)) {
                    self->finish(state, fail_client_result(state->req, "请求超时"));
                    return;
                }
                self->arm_timer(state);
            }));
    }

    void post_write(const std::shared_ptr<State>& state) {
        const auto& req = state->req;
        if (req->done.load() || !state->stream) return;
        if (req->sent >= req->wire.size()) {
            req->delivered.store(true);
            post_read(state);
            return;
        }
        const auto chunk = std::min(kWriteChunk, req->wire.size() - req->sent);
        auto buffer = std::make_shared<std::string>(req->wire.data() + req->sent, chunk);
        auto weak = weak_from_this();
        state->stream->async_write_some(
            asio::buffer(*buffer),
            asio::bind_executor(
                state->strand,
                [weak, state, buffer](const asio::error_code& ec, std::size_t bytes) {
                    auto self = weak.lock();
                    if (!self || state->req->done.load()) return;
                    if (ec || bytes == 0) {
                        self->finish(state, fail_client_result(state->req, "发送请求失败"));
                        return;
                    }
                    state->req->sent += bytes;
                    self->post_write(state);
                }));
    }

    void post_read(const std::shared_ptr<State>& state) {
        const auto& req = state->req;
        if (req->done.load() || !state->stream) return;
        auto buffer = std::make_shared<std::array<char, kReadChunk>>();
        auto weak = weak_from_this();
        state->stream->async_read_some(
            asio::buffer(*buffer),
            asio::bind_executor(
                state->strand,
                [weak, state, buffer](const asio::error_code& ec, std::size_t bytes) {
                    auto self = weak.lock();
                    if (!self || state->req->done.load()) return;
                    if (ec || bytes == 0) {
                        self->finish(state, fail_client_result(
                                                state->req, "等待响应失败（对端关闭）"));
                        return;
                    }
                    auto& request = state->req;
                    request->rx_buf.append(buffer->data(), bytes);
                    std::string frame;
                    bool fatal = false;
                    while (!fatal) {
                        if (!request->extractor->extract(request->rx_buf, frame, fatal)) break;
                        self->finish(state, Result<std::string>(frame));
                        return;
                    }
                    if (fatal) {
                        self->finish(state, make_error(ErrorCode::ProtocolError,
                                                       "响应帧格式错误"));
                        return;
                    }
                    self->post_read(state);
                }));
    }

    void finish(const std::shared_ptr<State>& state, Result<std::string> result) {
        const auto& req = state->req;
        if (req->done.exchange(true)) return;
        state->timer.cancel();
        if (state->stream) state->stream->close();
        // 用户回调异常不得穿透 io 线程（否则 run() 终止）或中断下面的收尾，
        // 否则 reactor 自引用无法摘除、states_ 无法清理，可能造成 self-join。
        try {
            if (req->on_complete) req->on_complete(std::move(result));
        } catch (...) {
        }
        // 必须在 states_.erase / handler 析构释放 request 之前摘除 reactor 自引用
        deferred.add(req);
        std::lock_guard<fw::SpinLock> lock(states_lock_);
        states_.erase(req->id);
    }
};

AsioClientReactor::AsioClientReactor()
    : impl_(std::make_shared<Impl>()) {
    impl_->start();
}

AsioClientReactor::~AsioClientReactor() { stop(); }

void AsioClientReactor::submit(std::shared_ptr<ClientRequest> request) {
    if (!request) return;
    if (request->id == 0) request->id = next_request_id();
    if (request->deadline == SteadyTime{}) {
        request->deadline = deadline_after_ms(kMaxWaitMs);
    }
    request->reactor_keepalive = shared_from_this();
    impl_->submit(std::move(request));
}

void AsioClientReactor::stop() { impl_->stop(); }

} // namespace fw::detail
