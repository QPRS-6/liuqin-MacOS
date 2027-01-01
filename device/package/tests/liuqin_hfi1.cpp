#include "../LiuqinHfi1.h"
#include <cassert>
using namespace liuqin_hfi1;

int main()
{
    alignas(4096) static uint8_t area[regionBytes];
    Transport transport{};
    assert(!transport.prepare(area, sizeof area, 0xdff00000));
    assert(transport.prepare(area, sizeof area, 0x25800000));
    bool notify = false;
    assert(transport.send(init(), notify) && notify);
    assert(transport.table->q[0].write == 3 && transport.rings[0][1] == 0x10001);
    auto &q = transport.table->q[1];
    q.read = queueWords - 1;
    q.write = 3;
    q.txRequest = 1;
    transport.rings[1][queueWords - 1] = 20;
    uint32_t msg[4];
    using Result = Transport::Result;
    assert(transport.receive(1, msg, 4, notify) == Result::Invalid);
    transport.rings[1][queueWords - 1] = 16;
    transport.rings[1][0] = 0x20001;
    assert(transport.receive(1, msg, 3, notify) == Result::TooSmall);
    assert(transport.receive(1, msg, 4, notify) == Result::Ready && notify);
    assert(msg[1] == 0x20001 && q.read == 3 && q.rxRequest == 1);
    assert(transport.receive(1, msg, 4, notify) == Result::Empty);
    // Gen2: exercise every split of a header plus payload, including a
    // producer ending exactly at zero and a version string across the end.
    RingView view{transport.rings[1]};
    for (unsigned tail=1;tail<=33;++tail) {
        const unsigned start=queueWords-tail;
        unsigned copied=0;
        ringFragments(start,32,[&](unsigned at,unsigned src,unsigned len) {
            assert(at+len<=queueWords && src==copied);
            for (unsigned i=0;i<len;++i) transport.rings[1][at+i]=0x41424300u+src+i;
            copied+=len;
        });
        assert(copied==32);
        for (unsigned i=0;i<32;++i) {
            assert(view[start+i]==0x41424300u+i);
            assert(view.byte(start,i*4)==i && view.byte(start,i*4+3)=='A');
        }
    }
    uint32_t ring[9] = {}, w = 7;
    auto send = [&](Packet p) { return append(ring, 9, 7, w, p); };
    Session s{42, Domain::Decode, Codec::HEVC};
    assert(!s.command(Action::Start, send));
    assert(s.command(Action::Open, send));
    assert(w == 3 && ring[7] == 20 && ring[8] == 0x10007 &&
           ring[0] == 42 && ring[1] == 2 && ring[2] == 0x2000);
    assert(!send(version()) && w == 3);
    assert(!s.command(Action::Open, send));
    uint32_t reply[] = {20, 0x20006, 43, 0, 0};
    assert(s.receive(reply, 20) == Reply::Unrelated);
    reply[2] = 42;
    assert(s.receive(reply, 16) == Reply::Malformed);
    assert(s.receive(reply, 20) == Reply::Accepted);
    Packet size{};
    assert(s.frameSize(size, 1, 1920, 1080) && size.words[7] == 1080);
    assert(!s.command(Action::Load, [](Packet){ return false; }));
    assert(!s.expected && s.state == State::Open);
    Session enc{77, Domain::Encode, Codec::H264};
    assert(enc.command(Action::Open, [](Packet p){ return p.words[3] == 1 && p.words[4] == 2; }));
    uint32_t failed[] = {16, 0x20006, 77, 5};
    assert(enc.receive(failed, 16) == Reply::Rejected && enc.error == 5);
    assert(!enc.command(Action::Load, send));
}
