// Tries Steam Voice (dll/gp_voice.cpp) without a microphone: what it hears is given to it. Run by android/test_voice.sh.
#include "../../dll/gp_voice.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <random>
#include <string>
#include <thread>

using namespace gp_voice;

#define CHECK(x) do { if (!(x)) { printf("FAILED line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

static std::vector<int16_t> tone(double hz, int rate, double seconds, double level = 8000)
{
    std::vector<int16_t> out((size_t)(rate * seconds));
    for (size_t i = 0; i < out.size(); ++i) out[i] = (int16_t)(level * sin(2 * M_PI * hz * i / rate));
    return out;
}

/** How strong [hz] is in [pcm], as the height of a tone. */
static double strength(const std::vector<int16_t> &pcm, double hz, int rate, size_t from = 0)
{
    double a = 0, b = 0;
    for (size_t i = from; i < pcm.size(); ++i) { a += pcm[i] * cos(2 * M_PI * hz * i / rate); b += pcm[i] * sin(2 * M_PI * hz * i / rate); }
    return 2 * sqrt(a * a + b * b) / (double)(pcm.size() - from);
}

static std::vector<uint8_t> packetOf(Outbox &box, uint64_t id, uint32_t size = 20000)
{
    std::vector<uint8_t> out(size);
    uint32_t n = 0;
    CHECK(box.take(id, true, out.data(), size, &n, false, nullptr, 0, nullptr, 0) == Result::OK);
    out.resize(n);
    return out;
}

static std::vector<int16_t> soundOf(Inbox &in, const std::vector<uint8_t> &packet, uint32_t rate)
{
    std::vector<int16_t> out(100000);
    uint32_t n = 0;
    CHECK(in.decompress(packet.data(), packet.size(), out.data(), out.size() * 2, &n, rate) == Result::OK);
    out.resize(n / 2);
    return out;
}

int main()
{
    // Normal unless asked for, by the whole word; off wins.
    CHECK(modeOf(nullptr) == Mode::Normal && modeOf("") == Mode::Normal && modeOf("presence,steam_voice_offs") == Mode::Normal);
    CHECK(modeOf("steam_voice_call") == Mode::Call && modeOf("presence,steam_voice_call,x") == Mode::Call);
    CHECK(modeOf("steam_voice_off") == Mode::Off && modeOf("steam_voice_call,steam_voice_off") == Mode::Off);

    CHECK(crc32((const uint8_t *)"123456789", 9) == 0xCBF43926u);

    // The resampler: the length, the tone kept, and nothing folded back from above what the lower rate carries.
    for (int to : {11025, 16000, 22050, 24000, 44100, 48000}) {
        Resampler r(48000, to);
        std::vector<int16_t> out;
        const auto in = tone(1000, 48000, 1);
        for (size_t i = 0; i < in.size(); i += 441) r.push(in.data() + i, std::min<size_t>(441, in.size() - i), out);
        CHECK(abs((int)out.size() - to) < to / 100);
        CHECK(fabs(strength(out, 1000, to, 500) - 8000) < 400);
    }
    {
        Resampler r(48000, 24000);
        std::vector<int16_t> out;
        const auto in = tone(17000, 48000, 1);
        r.push(in.data(), in.size(), out);
        CHECK(strength(out, 7000, 24000, 500) < 80);
    }

    const uint64_t me = 0x0110000112345678ull;

    // Silence, and the hiss of a room: nothing to send.
    {
        Outbox box;
        std::vector<int16_t> quiet(kRate, 0);
        box.feed(quiet.data(), quiet.size());
        CHECK(box.empty());
        std::mt19937 random(1);
        for (auto &s : quiet) s = (int16_t)((int)(random() % 61) - 30);
        box.feed(quiet.data(), quiet.size());
        CHECK(box.empty());
        uint32_t n = 9;
        CHECK(box.take(me, true, quiet.data(), 1000, &n, false, nullptr, 0, nullptr, 0) == Result::NoData && n == 0);
    }

    // From one side to the other, a packet at a time as a game does it, at each rate a game may ask for.
    for (uint32_t rate : {11025u, 16000u, 22050u, 24000u, 44100u, 48000u}) {
        Outbox box;
        Inbox in;
        std::vector<int16_t> heard;
        const auto said = tone(440, kRate, 2);
        for (size_t i = 0; i < said.size(); i += 267) {
            box.feed(said.data() + i, std::min<size_t>(267, said.size() - i));
            if (box.empty()) continue;
            uint32_t size = 0, raw = 0;
            box.available(&size, &raw, rate);
            CHECK(size > 22 && raw > 0);
            const auto packet = packetOf(box, me, size);
            CHECK(packet.size() == size);
            uint64_t id;
            memcpy(&id, packet.data(), 8);
            CHECK(id == me && packet[8] == 11 && (packet[9] | packet[10] << 8) == 24000 && packet[11] == 6);
            const auto sound = soundOf(in, packet, rate);
            heard.insert(heard.end(), sound.begin(), sound.end());
        }
        CHECK(abs((int)heard.size() - 2 * (int)rate) < (int)rate / 20);
        CHECK(fabs(strength(heard, 440, rate, rate / 4) - 8000) < 1600);
    }

    // A voice passes in a quiet or a noisy room, when it is weak and when it does not stop.
    for (auto room : {std::pair<double, double>{5, 50}, {20, 80}, {60, 150}, {100, 250}, {5, 1000}, {100, 2000}}) {
        std::mt19937 random(3);
        std::normal_distribution<double> noise(0, room.first);
        for (bool steady : {true, false}) {
            Gate gate;
            int sent = 0, spoken = 0;
            for (int i = 0; i < (steady ? 450 : 3000); ++i) {
                // A minute of sentences of two seconds with a pause of one, or one sound that lasts eight seconds without a breath.
                const bool speaks = i >= 50 && (steady || i % 150 < 100);
                int16_t frame[kFrame];
                for (int k = 0; k < kFrame; ++k) frame[k] = (int16_t)(noise(random) + (speaks ? room.second * 1.414 * sin(0.115 * k) : 0));
                const bool open = gate.open(frame, kFrame);
                if (speaks) { ++spoken; sent += open; }
            }
            CHECK(sent > spoken * 95 / 100);
        }
    }

    // A buffer too small for everything gets what fits, the rest comes next; one too small for a single frame is told so and loses nothing.
    {
        Outbox box;
        const auto said = tone(440, kRate, 0.4);
        box.feed(said.data(), said.size());
        uint8_t tiny[10];
        uint32_t n = 5;
        CHECK(box.take(me, true, tiny, sizeof tiny, &n, false, nullptr, 0, nullptr, 0) == Result::BufferTooSmall && n == 0);
        Inbox in;
        size_t total = 0;
        int packets = 0;
        while (!box.empty()) { total += soundOf(in, packetOf(box, me, 300), 24000).size(); ++packets; }
        CHECK(packets > 1 && total == said.size());
    }

    // A game that does not read for a long time gets the last moment, not all of it, and it fits in the buffer Steam suggests at any rate.
    {
        Outbox box;
        const auto said = tone(440, kRate, 5);
        box.feed(said.data(), said.size());
        Inbox in;
        const auto packet = packetOf(box, me);
        std::vector<int16_t> out(11000);
        uint32_t n = 0;
        CHECK(in.decompress(packet.data(), packet.size(), out.data(), 22000, &n, 24000) == Result::OK && n >= 0.4 * kRate * 2);
    }

    // The uncompressed sound, alone and with the packet.
    for (uint32_t rate : {11025u, 24000u, 48000u}) {
        Outbox box;
        const auto said = tone(440, kRate, 0.3);
        box.feed(said.data(), said.size());
        uint32_t size = 0, raw = 0, wrote = 0, wroteRaw = 0;
        box.available(&size, &raw, rate);
        std::vector<uint8_t> packet(size);
        std::vector<int16_t> pcm(raw / 2);
        CHECK(box.take(me, true, packet.data(), size, &wrote, true, pcm.data(), raw, &wroteRaw, rate) == Result::OK);
        CHECK(wrote == size && wroteRaw <= raw && abs((int)wroteRaw / 2 - (int)rate * 3 / 10) < 40);
        pcm.resize(wroteRaw / 2);
        CHECK(fabs(strength(pcm, 440, rate) - 8000) < 500);
        CHECK(box.empty());
    }

    // Asked again with a larger buffer, the same packet gives the same sound, once through the decoder.
    {
        Outbox box;
        const auto said = tone(440, kRate, 0.2);
        box.feed(said.data(), said.size());
        const auto packet = packetOf(box, me);
        Inbox one, two;
        uint32_t need = 0;
        CHECK(one.decompress(packet.data(), packet.size(), nullptr, 0, &need, 48000) == Result::BufferTooSmall && need == 48000 / 5 * 2);
        CHECK(soundOf(one, packet, 48000) == soundOf(two, packet, 48000));
    }

    // Lost packets are made up when few, two speakers do not mix, and a new recording starts clean.
    {
        Outbox box;
        Inbox in;
        const auto said = tone(440, kRate, 0.1);
        box.feed(said.data(), said.size());
        CHECK(soundOf(in, packetOf(box, me), 24000).size() == said.size());
        box.feed(said.data(), said.size() / 5 * 2);
        packetOf(box, me);  // Lost: two frames.
        box.feed(said.data(), said.size());
        const auto last = packetOf(box, me);
        CHECK(soundOf(in, last, 24000).size() == said.size() + 2 * kFrame);
        box.begin();
        box.feed(said.data(), said.size());
        CHECK(soundOf(in, packetOf(box, me), 24000).size() == said.size());
        for (uint64_t id = 1; id < 200; ++id) { box.begin(); box.feed(said.data(), said.size()); CHECK(soundOf(in, packetOf(box, id), 24000).size() == said.size()); }
    }

    // A pause told by the other side does not fill the buffer with silence, and an empty frame lasts as long as another.
    {
        std::vector<uint8_t> odd = {1, 0, 0, 0, 1, 0, 0x10, 1, 11, 0xC0, 0x5D, 0, 0xFF, 0xFF, 6, 4, 0, 0, 0, 0, 0};
        const uint32_t crc = crc32(odd.data(), odd.size());
        for (int i = 0; i < 4; ++i) odd.push_back((uint8_t)(crc >> (8 * i)));
        Inbox in;
        CHECK(soundOf(in, odd, 24000).size() == (size_t)kRate / 10 + kFrame);
    }

    // Whatever comes from the network never does more than being refused: cut, changed, or made up with a right checksum.
    {
        Outbox box;
        const auto said = tone(440, kRate, 0.3);
        box.feed(said.data(), said.size());
        const auto good = packetOf(box, me);
        Inbox in;
        std::vector<int16_t> out(200000);
        uint32_t n = 0;
        for (size_t cut = 0; cut < good.size(); ++cut) CHECK(in.decompress(good.data(), cut, out.data(), out.size() * 2, &n, 24000) != Result::OK && n == 0);
        std::mt19937 random(2);
        for (int round = 0; round < 20000; ++round) {
            std::vector<uint8_t> bad(good.begin(), good.begin() + 8 + random() % (good.size() - 12));
            for (int k = random() % 6; k >= 0; --k) bad[random() % bad.size()] = (uint8_t)random();
            const uint32_t crc = crc32(bad.data(), bad.size());
            for (int i = 0; i < 4; ++i) bad.push_back((uint8_t)(crc >> (8 * i)));
            const Result result = in.decompress(bad.data(), bad.size(), out.data(), out.size() * 2, &n, round % 2 ? 48000 : 22050);
            CHECK(result == Result::OK || result == Result::DataCorrupted);
        }
    }
    // The line of the log: what became of the frames and what the game was answered, once every five seconds, then from zero again.
    {
        Trace trace;
        Outbox box;
        std::string line;
        const auto has = [&line](const char *text) { return line.find(text) != std::string::npos; };
        CHECK(!trace.due(box.counts, 1000, line));
        const std::vector<int16_t> silence(kFrame * 50, 0);
        const auto said = tone(440, kRate, 1);
        box.feed(silence.data(), silence.size());
        box.feed(said.data(), said.size());
        trace.heard(8000, 300, 2);
        trace.heard(10, 0, 1);
        for (int i = 0; i < 4; ++i) trace.asked(i ? Result::NoData : Result::OK);
        const auto packet = packetOf(box, me);
        trace.taken(Result::OK, packet.size(), 3500);
        trace.taken(Result::NotRecording, 0, 3600);
        CHECK(!trace.due(box.counts, 5999, line) && line.empty());
        CHECK(trace.due(box.counts, 6000, line));
        CHECK(has("in 5.0 s, microphone loudest 8000, average 100, 100 frame(s) read, 45 held back as silence, 35 too old"));
        CHECK(has("1 packet(s) given") && has("last packet 2.5 s ago") && has("GetVoice: 0 no data, 1 not recording, 0 too small"));
        CHECK(has("GetAvailableVoice: 4 call(s), 1 ok, 3 no data, 0 not recording"));
        CHECK(!has(std::to_string(me).c_str()));
        CHECK(!trace.due(box.counts, 10999, line) && trace.due(box.counts, 11000, line));
        CHECK(has("loudest 0, average 0, 0 frame(s) read") && has("0 packet(s) given (0 bytes), last packet 7.5 s ago") && has("0 call(s)"));
    }

    // A Start and a Stop have their line, but a game that calls them at every frame does not fill the log.
    {
        Trace trace;
        std::string line;
        CHECK(trace.event(Event::NewRecording, 0, line) && line == "voice: Start, a new recording");
        CHECK(trace.event(Event::Stopped, 10, line) && trace.event(Event::SameRecording, 20, line) && line.find("same recording") != std::string::npos);
        CHECK(trace.event(Event::AlreadyRecording, 30, line) && !trace.event(Event::AlreadyRecording, 60000, line));
        int written = 0;
        for (int i = 0; i < 6000; ++i) written += trace.event(i % 2 ? Event::SameRecording : Event::Stopped, 100000 + i * 10, line);
        CHECK(written == 6 * Trace::kEvents);
        Outbox box;
        CHECK(!trace.due(box.counts, 0, line) && trace.due(box.counts, 5000, line) && line.find("3004 Start, 3001 Stop") != std::string::npos);
    }

    // The threads of the game and of the microphone count at the same time: nothing is lost, and the lines are not written twice.
    {
        Trace trace;
        Outbox box;
        std::atomic<int64_t> now{0};
        std::atomic<unsigned> lines{0}, calls{0};
        std::string first;
        trace.due(box.counts, 0, first);
        const auto told = [](const std::string &line) { return (unsigned)atoi(line.c_str() + line.find("GetAvailableVoice: ") + 19); };
        std::vector<std::thread> threads;
        for (int t = 0; t < 4; ++t) threads.emplace_back([&, t] {
            for (int i = 0; i < 20000; ++i) {
                if (t == 0) { trace.heard(i, 1, 1); continue; }
                trace.asked(Result::NoData);
                std::string line;
                if (trace.due(box.counts, now += 1, line)) { ++lines; calls += told(line); }
            }
        });
        for (auto &thread : threads) thread.join();
        std::string line;
        CHECK(trace.due(box.counts, 1000000, line));
        CHECK(calls + told(line) == 60000 && lines >= 11 && lines <= 12);
    }
    printf("voice_test: all passed\n");
}
