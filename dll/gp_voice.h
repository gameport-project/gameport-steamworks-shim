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
#include <deque>
#include <map>
#include <memory>
#include <mutex>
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
