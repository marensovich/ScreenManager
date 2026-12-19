// TCP transport to the tablet (localhost:27183, reached by the tablet through `adb reverse`).
// One socket, multiplexed by message type; a dedicated sender thread drains three queues:
//   control (cursor, blank, pong, config...) > video slices > bulk (speed test blocks, decode test).
// Control messages are interleaved between video slices so the cursor never waits behind a frame.
#pragma once

#include <winsock2.h>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "core/protocol.h"

namespace td::win {

bool winsock_init();

struct EncodedFrame {
    std::vector<uint8_t> data;                       // Annex-B access unit
    std::vector<std::pair<size_t, size_t>> slices;   // (offset, size) groups, see h264::group_slices
    proto::VideoHeader header;                       // slice/slices/send_us filled by the sender
    uint64_t ready_ns = 0;                           // bitstream ready (local clock)
};

class Connection {
public:
    using MessageFn = std::function<void(proto::StreamParser::Message&&)>;
    using ClosedFn = std::function<void()>;

    explicit Connection(SOCKET s);
    ~Connection();
    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;

    void start(MessageFn on_message, ClosedFn on_closed);
    void close();
    bool open() const { return !closed_; }

    void send_control(std::vector<uint8_t> msg);
    void send_video(std::shared_ptr<EncodedFrame> f);
    void send_bulk(std::vector<uint8_t> msg);

    // Frames queued or currently being written.
    int video_backlog() const { return video_backlog_.load(); }
    size_t bulk_pending() const;
    // Blocks until all queued bulk data was handed to the socket (or the connection closed).
    bool wait_bulk_drained(DWORD timeout_ms);

    uint64_t bytes_sent() const { return bytes_sent_.load(); }

private:
    void reader();
    void sender();
    bool write_all(const WSABUF* bufs, DWORD count);
    void mark_closed();

    SOCKET s_;
    std::atomic<bool> closed_{false};
    std::atomic<bool> closed_reported_{false};
    MessageFn on_message_;
    ClosedFn on_closed_;
    std::thread reader_, sender_;

    mutable std::mutex mu_;
    std::condition_variable cv_, drained_cv_;
    std::deque<std::vector<uint8_t>> control_, bulk_;
    std::deque<std::shared_ptr<EncodedFrame>> video_;
    std::atomic<int> video_backlog_{0};
    size_t bulk_inflight_ = 0;
    std::atomic<uint64_t> bytes_sent_{0};
};

class Listener {
public:
    ~Listener();
    bool start(uint16_t port, std::function<void(SOCKET)> on_accept);
    void stop();

private:
    SOCKET ls_ = INVALID_SOCKET;
    std::atomic<bool> stop_{false};
    std::thread thread_;
};

}  // namespace td::win
