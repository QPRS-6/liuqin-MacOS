// SM8475 Iris2 HFI Gen1. Packet sizes are bytes; ring indices are words.
#pragma once
#include <stdint.h>

namespace liuqin_hfi1 {
enum class Domain : uint32_t { Encode = 1, Decode = 2 };
enum class Codec : uint32_t { H264 = 2, HEVC = 0x2000 };
enum class State { Closed, Open, Loaded, Running, Failed };
enum class Action { Open, Load, Start, Stop, Release, Close };
enum class Reply { Unrelated, Malformed, Rejected, Accepted };

struct Packet {
    uint32_t words[8];
};
inline Packet init() { return {{12, 0x10001, 1}}; }
inline Packet version() { return {{16, 0x10006, 1, 6}}; }

// Called under the queue owner's lock. The producer publishes the write
// index only after making both fragments visible to the VPU.
inline bool append(volatile uint32_t *ring, uint32_t capacity, uint32_t read,
                   uint32_t &write, const Packet &packet)
{
    const uint32_t bytes = packet.words[0];
    if (!ring || read >= capacity || write >= capacity || bytes < 8 ||
        bytes > sizeof packet.words || (bytes & 3)) return false;
    const uint32_t freeWords = read > write ? read - write : capacity - write + read;
    if (bytes / 4 >= freeWords) return false;
    uint32_t cursor = write;
    for (uint32_t i = 0; i < bytes / 4; ++i) {
        ring[cursor] = packet.words[i];
        if (++cursor == capacity) cursor = 0;
    }
    write = cursor;
    return true;
}

struct QueueHeader {
    uint32_t status, address, type, words, packetSize, dropped;
    uint32_t rxWatermark, txWatermark, rxRequest, txRequest, rxIrq, txIrq, read, write;
};
struct QueueTable {
    uint32_t version, bytes, offset, stride, count, active;
    uint64_t cookie;
    char name[256];
    QueueHeader q[3];
};
static_assert(sizeof(QueueHeader) == 56 && sizeof(QueueTable) == 456);
constexpr uint32_t queueBytes = 1u << 20;
constexpr uint32_t queueWords = queueBytes / 4;
// Gen2 packets may straddle the end of a ring. Keep a linear cursor for
// validating nested packet lengths, reducing it only at the memory boundary.
struct RingView {
    const volatile uint32_t *words;
    uint32_t operator[](unsigned pos) const { return words[pos%queueWords]; }
    uint8_t byte(unsigned pos,unsigned n) const {
        return uint8_t((*this)[pos+n/4] >> (8*(n%4)));
    }
};
template<class Visit>
inline void ringFragments(unsigned pos,unsigned count,Visit visit) {
    unsigned first=queueWords-pos;
    if (first>count) first=count;
    if (first) visit(pos,0u,first);
    if (count>first) visit(0u,first,count-first);
}
constexpr uint32_t regionBytes = 3 * queueBytes + 4096;

// Host-only state. Use the CPU mapping, never an address from a firmware-writable header.
struct Transport {
    volatile QueueTable *table;
    volatile uint32_t *rings[3];
    bool prepare(void *memory, uint32_t bytes, uint32_t iova)
    {
        if (!memory || (reinterpret_cast<uintptr_t>(memory) & 7) || bytes < regionBytes ||
            (iova & 4095) || iova < 0x25800000 || iova > 0xe0000000u - regionBytes) return false;
        auto *t = static_cast<QueueTable *>(memory);
        *t = {0, sizeof(QueueTable), 288, sizeof(QueueHeader), 3, 3, 0, "iris-hfi-queues", {}};
        for (unsigned i = 0; i < 3; ++i) {
            uint32_t off = sizeof(QueueTable) + i * queueBytes;
            rings[i] = reinterpret_cast<uint32_t *>(static_cast<uint8_t *>(memory) + off);
            t->q[i] = {1, iova + off, 0x01010000u | i, queueWords, 0, 0,
                       1, 1, i == 2 ? 0u : 1u, 0, 0, 0, 0, 0};
        }
        table = t;
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        return true;
    }
    // Requires a coherent DMA mapping. The caller rings the doorbell when notify is set.
    bool send(const Packet &p, bool &notify)
    {
        notify = false;
        if (!table) return false;
        auto &q = table->q[0];
        uint32_t cursor = q.write;
        q.txRequest = 1;
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        if (!append(rings[0], queueWords, __atomic_load_n(&q.read, __ATOMIC_ACQUIRE), cursor, p))
            return false;
        q.txRequest = 0;
        __atomic_store_n(&q.write, cursor, __ATOMIC_RELEASE);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        notify = q.rxRequest != 0;
        return true;
    }
    enum class Result { Empty, Ready, Invalid, TooSmall };
    Result receive(unsigned i, uint32_t *out, uint32_t capacityWords, bool &notify)
    {
        notify = false;
        if (!table || !out || i < 1 || i > 2) return Result::Invalid;
        auto &q = table->q[i];
        uint32_t r = q.read;
        uint32_t w = __atomic_load_n(&q.write, __ATOMIC_ACQUIRE);
        if (r >= queueWords || w >= queueWords) return Result::Invalid;
        if (r == w) {
            q.rxRequest = i == 1;
            __atomic_thread_fence(__ATOMIC_SEQ_CST);
            w = __atomic_load_n(&q.write, __ATOMIC_ACQUIRE);
            if (w >= queueWords) return Result::Invalid;
            if (r == w) return Result::Empty;
        }
        const uint32_t available = (w + queueWords - r) % queueWords;
        const uint32_t bytes = rings[i][r];
        if (bytes < 8 || (bytes & 3) || bytes / 4 > available) return Result::Invalid;
        if (bytes / 4 > capacityWords) return Result::TooSmall;
        out[0] = bytes;
        for (uint32_t n = 1; n < bytes / 4; ++n) out[n] = rings[i][(r + n) % queueWords];
        r = (r + bytes / 4) % queueWords;
        q.rxRequest = i == 1 && r == w;
        __atomic_store_n(&q.read, r, __ATOMIC_RELEASE);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        notify = q.txRequest != 0;
        return Result::Ready;
    }
};

struct Session {
    uint32_t id;
    Domain domain;
    Codec codec;
    State state = State::Closed;
    State next = State::Closed;
    uint32_t expected = 0;
    uint32_t error = 0;

    // send must synchronously enqueue or fail without publishing the packet.
    template<class Send> bool command(Action action, Send send)
    {
        if (!id || expected || state == State::Failed) return false;
        struct Transition { State from, to; uint32_t request, reply; };
        constexpr Transition transitions[] = {
            {State::Closed, State::Open, 0x10007, 0x20006},
            {State::Open, State::Loaded, 0x211001, 0x221001},
            {State::Loaded, State::Running, 0x211002, 0x221002},
            {State::Running, State::Loaded, 0x211003, 0x221003},
            {State::Loaded, State::Open, 0x21100c, 0x22100a},
            {State::Open, State::Closed, 0x10008, 0x20007},
        };
        unsigned i = static_cast<unsigned>(action);
        if (i >= sizeof transitions / sizeof *transitions) return false;
        const auto &t = transitions[i];
        if (state != t.from) return false;
        Packet p = {{12, t.request, id}};
        if (action == Action::Open) {
            if ((domain != Domain::Encode && domain != Domain::Decode) ||
                (codec != Codec::H264 && codec != Codec::HEVC)) return false;
            p.words[0] = 20;
            p.words[3] = static_cast<uint32_t>(domain);
            p.words[4] = static_cast<uint32_t>(codec);
        }
        if (!send(p)) return false;
        expected = t.reply;
        next = t.to;
        return true;
    }

    bool frameSize(Packet &p, uint32_t port, uint32_t w, uint32_t h) const
    {
        if (state != State::Open || expected || (port != 1 && port != 2) ||
            !w || !h || w > 8192 || h > 8192) return false;
        p = {{32, 0x11001, id, 1, 0x1001, port, w, h}};
        return true;
    }

    Reply receive(const uint32_t *msg, uint32_t bytes)
    {
        if (!msg || bytes < 8 || (bytes & 3) || msg[0] != bytes) return Reply::Malformed;
        if (!expected || msg[1] != expected) return Reply::Unrelated;
        if (bytes < 16) return Reply::Malformed;
        if (msg[2] != id) return Reply::Unrelated;
        if (!msg[3] && expected == 0x20006 && bytes < 20) return Reply::Malformed;
        error = msg[3];
        expected = 0;
        state = error ? State::Failed : next;
        return error ? Reply::Rejected : Reply::Accepted;
    }
};
}
