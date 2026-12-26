#pragma once
// GamePort: Steam Voice (ISteamUser's StartVoiceRecording, GetVoice, DecompressVoice). On a device without Steam nobody records the microphone for the game nor turns the packets of the other
// players into sound, so the shim does both. It is built with the Android shim only (GP_VOICE, see android/build_shim.sh).
//
// The packets are Steam's own, so that a player of the PC or of the Steam Frame version can be on the other side: the SteamID (8 bytes, little endian), then blocks made of a type (1 byte) and a
// number (2 bytes): 11 the sample rate, 6 the length of the Opus frames that follow, 0 a number of silent samples; and a CRC-32 of all that at the end. Each Opus frame comes with its length and
// its number (2 bytes each); a length of 0xFFFF says that the numbers start again from 0. The frames are 20 ms of mono sound at 24,000 Hz.
//
// Nothing is opened, allocated or started before the game asks, and nothing at all when GamePort switches it off for the game (see mode()).
#include <stdint.h>
#include <stddef.h>
#include <array>
#include <atomic>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

struct OpusEncoder;
struct OpusDecoder;

namespace gp_voice {

constexpr int kRate = 24000;
constexpr int kFrame = kRate / 50;

/** The same values as Steam's EVoiceResult. */
enum class Result { OK = 0, NotInitialized = 1, NotRecording = 2, NoData = 3, BufferTooSmall = 4, DataCorrupted = 5 };

uint32_t crc32(const uint8_t *data, size_t size);

/** Changes the sample rate of a stream of mono sound, a piece at a time, with a low-pass filter so that what the lower rate cannot carry does not fold back. */
class Resampler {
public:
    Resampler(int from, int to);
    void push(const int16_t *in, size_t count, std::vector<int16_t> &out);
    int from() const { return from_; }
    int to() const { return to_; }

private:
    /** The weights of the filter for each place between two samples of the input, made once for a pair of rates. */
    struct Filter {
        int half = 0, phases = 0;
        std::vector<float> weights;
    };
    static std::shared_ptr<const Filter> filterOf(int from, int to);

    int from_, to_;
    std::shared_ptr<const Filter> filter_;
    /** The input not entirely used yet, and the place in it of the next sample to make, in 1/to_ of an input sample. */
    std::vector<float> kept_;
    int64_t at_ = 0;
};

/** Tells speech from the silence between two sentences: nothing is sent for a player who does not speak. */
class Gate {
public:
    bool open(const int16_t *frame, size_t count);
    void reset() { *this = Gate(); }

private:
    double floor_ = 100;
    int hold_ = 0;
};

/** What the microphone heard and the game did not take yet. */
class Outbox {
public:
    ~Outbox();
    /** A new recording: what is left of the one before goes. */
    void begin();
    /** Mono sound at kRate. */
    void feed(const int16_t *pcm, size_t count);
    bool empty();
    /** False when there is nothing. */
    bool available(uint32_t *compressed, uint32_t *uncompressed, uint32_t rate);
    Result take(uint64_t steamId, bool wantCompressed, void *dest, uint32_t size, uint32_t *written, bool wantRaw, void *rawDest, uint32_t rawSize, uint32_t *rawWritten, uint32_t rawRate);

    /** What became of the frames of the microphone, for the log: read, never sent because nobody spoke, and thrown away because the game came too late for them. Emptied by who reads them. */
    struct Counts { std::atomic<uint32_t> read{0}, held{0}, late{0}; } counts;

private:
    struct Frame {
        uint16_t number;
        std::vector<uint8_t> opus;
        std::vector<int16_t> pcm;
    };
    void encode(const std::vector<int16_t> &pcm);

    std::mutex lock_;
    OpusEncoder *encoder_ = nullptr;
    Gate gate_;
    std::vector<int16_t> partial_;
    /** The last frames held back by the gate: they go first when it opens, so that a word does not lose its beginning. */
    std::deque<std::vector<int16_t>> before_;
    std::deque<Frame> frames_;
    uint16_t next_ = 0;
};

/** Turns the packets of the other players into sound: each speaker has a decoder of their own, which remembers the frame before. */
class Inbox {
public:
    ~Inbox();
    Result decompress(const void *packet, uint32_t size, void *dest, uint32_t destSize, uint32_t *written, uint32_t rate);

private:
    struct Speaker {
        OpusDecoder *decoder = nullptr;
        int rate = 0;
        uint16_t next = 0;
        Resampler *resampler = nullptr;
        uint64_t used = 0;
    };
    bool decode(const uint8_t *data, size_t size, uint32_t rate, std::vector<int16_t> &out);
    void forget(Speaker &speaker);

    std::mutex lock_;
    std::map<uint64_t, Speaker> speakers_;
    uint64_t clock_ = 0;
    /** The last packet that did not fit in the game's buffer, already decoded: the game asks again with a larger one, and a frame must not go through its decoder twice. */
    std::vector<uint8_t> waitingPacket_;
    std::vector<int16_t> waitingSound_;
    uint32_t waitingRate_ = 0;
};

/** What a Start or a Stop of the game did. */
enum class Event { NewRecording, SameRecording, AlreadyRecording, Stopped, NotRecording };

/**
 * What went through, told in the log so that a report shows where a sound got lost: one line every five seconds at most, and one for a Start or a Stop. Never the sound itself, nor who speaks.
 * Called from the threads of the game and from the microphone's, which takes no lock and writes nothing here. The time is given, in milliseconds of a clock that only goes forward.
 */
class Trace {
public:
    /** From the microphone's thread: the loudest sample, the sum of all without their sign, and how many. */
    void heard(int loudest, uint64_t sum, uint32_t samples);
    /** The answer to GetAvailableVoice. */
    void asked(Result result);
    /** The answer to GetVoice. */
    void taken(Result result, uint32_t bytes, int64_t now);
    /** The answer to DecompressVoice. */
    void decoded(Result result, const void *packet, uint32_t size, const void *sound, uint32_t bytes, uint32_t room, uint32_t rate);
    /** The line of a Start or a Stop; false when it is not to be written: the same call again, or too many of them. They are all counted in the other line. */
    bool event(Event event, int64_t now, std::string &line);
    /** False when it is not time yet. The first one comes five seconds after the first call. */
    bool due(Outbox::Counts &frames, int64_t now, std::string &line);

    static constexpr int64_t kEvery = 5000;
    static constexpr int kEvents = 6;  // In kEventsTime.
    static constexpr int64_t kEventsTime = 10000;

private:
    /** By the value of Result; the last place is for any other. */
    using Answers = std::array<std::atomic<uint32_t>, 7>;
    static void count(Answers &answers, Result result);

    std::atomic<int64_t> next_{-1}, lastPacket_{-1};
    std::atomic<int> loudest_{0};
    std::atomic<uint64_t> sum_{0}, samples_{0};
    std::atomic<uint32_t> starts_{0}, stops_{0}, bytes_{0};
    Answers asked_{}, taken_{};

    std::mutex decodedLock_;
    std::set<uint64_t> speakers_;
    int decodedLoudest_ = 0;
    uint32_t decodedOk_ = 0, decodedSmall_ = 0, decodedRefused_ = 0, decodedBytes_ = 0, room_ = 0, rate_ = 0;

    std::mutex eventLock_;
    int64_t eventsFrom_ = 0;
    int events_ = 0;
    bool anyEvent_ = false;
    Event lastEvent_ = Event::NotRecording;
};

/** How the microphone is opened for a game. */
enum class Mode { Off, Normal, Call };

/**
 * The mode in [list], the comma separated options GamePort switched on for the game: normal without any, "steam_voice_call" records like a call (the sound of the game is taken out, which
 * may change how the system plays the other sounds), and "steam_voice_off" leaves the microphone alone and answers as before the shim could record. Off wins over the call.
 */
Mode modeOf(const char *list);
/** The mode of this run, read once from what GamePort gave the game at its start. */
Mode mode();

/** What the functions of ISteamUser call, when the mode is not off. */
void start();
void stop();
/** Steam is shut down: the microphone is closed and its thread has ended when this returns. */
void shutdown();
Result available(uint32_t *compressed, uint32_t *uncompressed, uint32_t rate);
Result take(uint64_t steamId, bool wantCompressed, void *dest, uint32_t size, uint32_t *written, bool wantRaw, void *rawDest, uint32_t rawSize, uint32_t *rawWritten, uint32_t rawRate);
Result decompress(const void *packet, uint32_t size, void *dest, uint32_t destSize, uint32_t *written, uint32_t rate);

}  // namespace gp_voice
