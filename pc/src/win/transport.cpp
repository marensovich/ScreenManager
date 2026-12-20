#include "transport.h"

#include <mstcpip.h>
#include <ws2tcpip.h>

#include "core/log.h"
#include "util.h"

namespace td::win {

bool winsock_init() {
    static bool ok = [] {
        WSADATA w;
        return WSAStartup(MAKEWORD(2, 2), &w) == 0;
    }();
    return ok;
}

Connection::Connection(SOCKET s) : s_(s) {
    BOOL nodelay = TRUE;
    setsockopt(s_, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nodelay), sizeof nodelay);
    // A moderate kernel buffer keeps backpressure visible to the encoder loop (stale frames are not encoded).
    int sndbuf = 512 * 1024;
    setsockopt(s_, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&sndbuf), sizeof sndbuf);
    int rcvbuf = 256 * 1024;
    setsockopt(s_, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&rcvbuf), sizeof rcvbuf);
}

Connection::~Connection() {
    close();
    if (reader_.joinable()) reader_.join();
    if (sender_.joinable()) sender_.join();
    if (s_ != INVALID_SOCKET) closesocket(s_);
}

void Connection::start(MessageFn on_message, ClosedFn on_closed) {
    on_message_ = std::move(on_message);
    on_closed_ = std::move(on_closed);
    reader_ = std::thread([this] { reader(); });
    sender_ = std::thread([this] { sender(); });
}

void Connection::mark_closed() {
    closed_ = true;
    cv_.notify_all();
    drained_cv_.notify_all();
    if (!closed_reported_.exchange(true) && on_closed_) on_closed_();
}

void Connection::close() {
    if (closed_.exchange(true)) return;
    // Let the sender flush a pending BYE: shutdown after the queue drained briefly.
    {
        std::unique_lock lk(mu_);
        drained_cv_.wait_for(lk, std::chrono::milliseconds(200), [&] { return control_.empty(); });
    }
    shutdown(s_, SD_BOTH);
    cv_.notify_all();
    drained_cv_.notify_all();
}

void Connection::send_control(std::vector<uint8_t> msg) {
    if (closed_) return;
    {
        std::lock_guard lk(mu_);
        control_.push_back(std::move(msg));
    }
    cv_.notify_one();
}

void Connection::send_video(std::shared_ptr<EncodedFrame> f) {
    if (closed_) return;
    video_backlog_++;
    {
        std::lock_guard lk(mu_);
        video_.push_back(std::move(f));
    }
    cv_.notify_one();
}

void Connection::send_bulk(std::vector<uint8_t> msg) {
    if (closed_) return;
    {
        std::lock_guard lk(mu_);
        bulk_.push_back(std::move(msg));
    }
    cv_.notify_one();
}

size_t Connection::bulk_pending() const {
    std::lock_guard lk(mu_);
    return bulk_.size() + bulk_inflight_;
}

bool Connection::wait_bulk_drained(DWORD timeout_ms) {
    std::unique_lock lk(mu_);
    return drained_cv_.wait_for(lk, std::chrono::milliseconds(timeout_ms),
                                [&] { return closed_ || (bulk_.empty() && bulk_inflight_ == 0); }) &&
           !closed_;
}

bool Connection::write_all(const WSABUF* in, DWORD count) {
    WSABUF bufs[4];
    for (DWORD i = 0; i < count; ++i) bufs[i] = in[i];
    DWORD first = 0;
    while (first < count) {
        DWORD sent = 0;
        if (WSASend(s_, bufs + first, count - first, &sent, 0, nullptr, nullptr) != 0) return false;
        bytes_sent_ += sent;
        while (first < count && sent >= bufs[first].len) {
            sent -= bufs[first].len;
            ++first;
        }
        if (first < count) {
            bufs[first].buf += sent;
            bufs[first].len -= sent;
        }
    }
    return true;
}

void Connection::sender() {
    boost_thread(L"Distribution");
    for (;;) {
        std::vector<uint8_t> msg;
        std::shared_ptr<EncodedFrame> frame;
        bool bulk = false;
        {
            std::unique_lock lk(mu_);
            cv_.wait(lk, [&] { return closed_ || !control_.empty() || !video_.empty() || !bulk_.empty(); });
            if (closed_ && control_.empty()) break;
            if (!control_.empty()) {
                msg = std::move(control_.front());
                control_.pop_front();
            } else if (!video_.empty()) {
                frame = video_.front();
                video_.pop_front();
            } else if (!bulk_.empty()) {
                msg = std::move(bulk_.front());
                bulk_.pop_front();
                bulk_inflight_ = 1;
                bulk = true;
            }
        }
        if (!msg.empty()) {
            WSABUF b{ULONG(msg.size()), reinterpret_cast<char*>(msg.data())};
            bool ok = write_all(&b, 1);
            if (bulk) {
                std::lock_guard lk(mu_);
                bulk_inflight_ = 0;
            }
            drained_cv_.notify_all();
            if (!ok) break;
            continue;
        }
        if (frame) {
            bool ok = true;
            auto n = frame->slices.size();
            for (size_t i = 0; i < n && ok; ++i) {
                proto::VideoHeader h = frame->header;
                h.slice = uint8_t(i);
                h.slices = uint8_t(n);
                uint64_t dt = (now_ns() - frame->ready_ns) / 1000;
                h.send_us = uint16_t(dt > 65535 ? 65535 : dt);
                uint8_t prefix[proto::kHeaderSize + proto::VideoHeader::kSize];
                auto [off, sz] = frame->slices[i];
                proto::encode_video_prefix(h, uint32_t(sz), prefix);
                WSABUF b[2] = {{ULONG(sizeof prefix), reinterpret_cast<char*>(prefix)},
                               {ULONG(sz), reinterpret_cast<char*>(frame->data.data() + off)}};
                ok = write_all(b, 2);
                // control messages (cursor) jump in between slices
                while (ok) {
                    std::vector<uint8_t> c;
                    {
                        std::lock_guard lk(mu_);
                        if (control_.empty()) break;
                        c = std::move(control_.front());
                        control_.pop_front();
                    }
                    WSABUF cb{ULONG(c.size()), reinterpret_cast<char*>(c.data())};
                    ok = write_all(&cb, 1);
                }
            }
            video_backlog_--;
            if (!ok) break;
        }
    }
    drained_cv_.notify_all();
    if (!closed_) {
        shutdown(s_, SD_BOTH);
        mark_closed();
    }
}

void Connection::reader() {
    proto::StreamParser parser;
    std::vector<uint8_t> buf(64 * 1024);
    for (;;) {
        int n = ::recv(s_, reinterpret_cast<char*>(buf.data()), int(buf.size()), 0);
        if (n <= 0) break;
        parser.feed(buf.data(), size_t(n));
        proto::StreamParser::Message m;
        while (parser.next(m)) on_message_(std::move(m));
        if (parser.error()) {
            TD_LOGW("protocol error from tablet (bad header)");
            send_control(proto::encode_bye(proto::ByeReason::ProtocolError));
            break;
        }
    }
    shutdown(s_, SD_BOTH);
    mark_closed();
}

// ------------------------------------------------------------------ Listener

Listener::~Listener() { stop(); }

bool Listener::start(uint16_t port, std::function<void(SOCKET)> on_accept) {
    winsock_init();
    // not inheritable: child processes (adb) must never hold the port
    ls_ = WSASocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, nullptr, 0, WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
    if (ls_ == INVALID_SOCKET) return false;
    BOOL excl = TRUE;
    setsockopt(ls_, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&excl), sizeof excl);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);  // adb reverse connects from the adb server on localhost
    if (::bind(ls_, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0 || ::listen(ls_, 4) != 0) {
        TD_LOGE("listen 127.0.0.1:%u failed: %d", port, WSAGetLastError());
        closesocket(ls_);
        ls_ = INVALID_SOCKET;
        return false;
    }
    stop_ = false;
    thread_ = std::thread([this, on_accept = std::move(on_accept)] {
        while (!stop_) {
            fd_set fs;
            FD_ZERO(&fs);
            FD_SET(ls_, &fs);
            timeval tv{0, 200000};
            int r = select(0, &fs, nullptr, nullptr, &tv);
            if (r <= 0) continue;
            SOCKET c = accept(ls_, nullptr, nullptr);
            if (c == INVALID_SOCKET) continue;
            SetHandleInformation(reinterpret_cast<HANDLE>(c), HANDLE_FLAG_INHERIT, 0);
            on_accept(c);
        }
    });
    TD_LOGI("listening on 127.0.0.1:%u", port);
    return true;
}

void Listener::stop() {
    stop_ = true;
    if (thread_.joinable()) thread_.join();
    if (ls_ != INVALID_SOCKET) closesocket(ls_);
    ls_ = INVALID_SOCKET;
}

}  // namespace td::win
