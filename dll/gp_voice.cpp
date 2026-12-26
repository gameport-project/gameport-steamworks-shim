// GamePort: Steam Voice, see gp_voice.h.
#ifdef GP_VOICE
#include "gp_voice.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <numeric>
#include <string>
#include <opus.h>

namespace gp_voice {

namespace {

constexpr size_t kMaxFrames = 20;          // 400 ms wait for the game at most: older sound is dropped, not played late, and one packet always fits, decoded, in the 22 KB buffer Steam suggests.
constexpr size_t kBefore = 5;              // 100 ms kept from before the gate opened.
constexpr int kHold = 25;                  // The gate stays open 500 ms after the last loud frame.
constexpr size_t kHeader = 8 + 3 + 3, kTail = 4, kFrameHeader = 4;
constexpr size_t kMaxSpeakers = 64;
constexpr int kMaxLost = 10;               // Beyond 200 ms, lost frames are not made up.
constexpr int kMaxSilence = 10;             // A pause told by the other side is played for a tenth of a second at most (1/10 s): all of it would only delay what comes after.
constexpr size_t kMaxSound = 48000 * 2;    // Two seconds for one packet, whatever it claims.

void put16(std::vector<uint8_t> &out, uint16_t v) { out.push_back((uint8_t)v); out.push_back((uint8_t)(v >> 8)); }
uint16_t get16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }

uint32_t validRate(uint32_t rate) { return rate < 8000 || rate > 48000 ? 11025 : rate; }

/** The most samples [frames] can give at [rate]. */
size_t rawSamples(size_t frames, uint32_t rate) { return frames ? (frames * kFrame * (uint64_t)rate + kRate - 1) / kRate + 1 : 0; }

}  // namespace

Mode modeOf(const char *list)
{
    const std::string all = "," + std::string(list ? list : "") + ",";
    if (all.find(",steam_voice_off,") != std::string::npos) return Mode::Off;
    return all.find(",steam_voice_call,") != std::string::npos ? Mode::Call : Mode::Normal;
}

Mode mode()
{
    static const Mode asked = modeOf(getenv("GAMEPORT_XR_WORKAROUNDS"));
    return asked;
}

uint32_t crc32(const uint8_t *data, size_t size)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < size; ++i) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1)));
    }
    return ~crc;
}

std::shared_ptr<const Resampler::Filter> Resampler::filterOf(int from, int to)
{
    static std::mutex *lock = new std::mutex();
    static auto *made = new std::map<std::pair<int, int>, std::shared_ptr<const Filter>>();
    std::lock_guard<std::mutex> guard(*lock);
    auto found = made->find({from, to});
    if (found != made->end()) return found->second;
    if (made->size() >= 16) made->clear();

    auto filter = std::make_shared<Filter>();
    const double cutoff = std::min(1.0, (double)to / from) * 0.92;
    const int half = (int)ceil(12 / cutoff);
    // The usual rates have few places between two samples (147 at most); for the others the nearest of 512 is close enough.
    filter->half = half;
    filter->phases = std::min(to / std::gcd(from, to), 512);
    filter->weights.reserve((size_t)filter->phases * half * 2);
    for (int phase = 0; phase < filter->phases; ++phase) {
        std::vector<double> row;
        double total = 0;
        for (int k = -half + 1; k <= half; ++k) {
            const double x = k - (double)phase / filter->phases;
            const double y = M_PI * x * cutoff;
            row.push_back((fabs(y) < 1e-9 ? 1.0 : sin(y) / y) * (0.5 + 0.5 * cos(M_PI * x / (half + 1))));
            total += row.back();
        }
        for (double w : row) filter->weights.push_back((float)(w / total));
    }
    (*made)[{from, to}] = filter;
    return filter;
}

Resampler::Resampler(int from, int to) : from_(from), to_(to)
{
    if (from == to) return;
    filter_ = filterOf(from, to);
    kept_.assign((size_t)filter_->half, 0.0f);
    at_ = (int64_t)filter_->half * to;
}

void Resampler::push(const int16_t *in, size_t count, std::vector<int16_t> &out)
{
    if (from_ == to_) {
        out.insert(out.end(), in, in + count);
        return;
    }
    const int half = filter_->half;
    for (size_t i = 0; i < count; ++i) kept_.push_back((float)in[i]);
    for (;;) {
        const int64_t whole = at_ / to_;
        if (whole + half >= (int64_t)kept_.size()) break;
        const float *weight = &filter_->weights[(size_t)((at_ % to_) * filter_->phases / to_) * half * 2];
        const float *sample = &kept_[(size_t)(whole - half + 1)];
        float sum = 0;
        for (int k = 0; k < half * 2; ++k) sum += weight[k] * sample[k];
        out.push_back((int16_t)lrintf(std::max(-32768.0f, std::min(32767.0f, sum))));
        at_ += from_;
    }
    const int64_t done = at_ / to_ - half;
    if (done > 0) {
        kept_.erase(kept_.begin(), kept_.begin() + (size_t)std::min<int64_t>(done, (int64_t)kept_.size()));
        at_ -= done * to_;
    }
}

bool Gate::open(const int16_t *frame, size_t count)
{
    double sum = 0;
    for (size_t i = 0; i < count; ++i) sum += (double)frame[i] * frame[i];
    const double level = count ? sqrt(sum / count) : 0;
    // The noise of the room: followed at once when it falls, very slowly when it rises, and never so high that a voice could not pass. Some noise sent is better than a voice lost.
    floor_ = level < floor_ ? level : std::min(150.0, floor_ + (level - floor_) * 0.001);
    if (level > std::max(30.0, floor_ * 1.8)) hold_ = kHold;
    else if (hold_ > 0) --hold_;
    return hold_ > 0;
}

Outbox::~Outbox() { if (encoder_) opus_encoder_destroy(encoder_); }

void Outbox::begin()
{
    std::lock_guard<std::mutex> guard(lock_);
    if (encoder_) opus_encoder_ctl(encoder_, OPUS_RESET_STATE);
    gate_.reset();
    partial_.clear();
    counts.held += (uint32_t)before_.size();
    before_.clear();
    frames_.clear();
    next_ = 0;
}

void Outbox::feed(const int16_t *pcm, size_t count)
{
    std::lock_guard<std::mutex> guard(lock_);
    partial_.insert(partial_.end(), pcm, pcm + count);
    size_t used = 0;
    while (partial_.size() - used >= (size_t)kFrame) {
        std::vector<int16_t> frame(partial_.begin() + used, partial_.begin() + used + kFrame);
        used += kFrame;
        ++counts.read;
        if (!gate_.open(frame.data(), frame.size())) {
            before_.push_back(std::move(frame));
            if (before_.size() > kBefore) {
                before_.pop_front();
                ++counts.held;
            }
            continue;
        }
        for (const auto &earlier : before_) encode(earlier);
        before_.clear();
        encode(frame);
    }
    partial_.erase(partial_.begin(), partial_.begin() + used);
}

void Outbox::encode(const std::vector<int16_t> &pcm)
{
    if (!encoder_) {
        int error = 0;
        encoder_ = opus_encoder_create(kRate, 1, OPUS_APPLICATION_VOIP, &error);
        if (!encoder_) return;
        opus_encoder_ctl(encoder_, OPUS_SET_BITRATE(32000));
        opus_encoder_ctl(encoder_, OPUS_SET_COMPLEXITY(5));
        opus_encoder_ctl(encoder_, OPUS_SET_SIGNAL(OPUS_SIGNAL_VOICE));
    }
    uint8_t packet[400];
    const int size = opus_encode(encoder_, pcm.data(), kFrame, packet, sizeof packet);
    if (size <= 0) return;
    frames_.push_back(Frame{next_++, std::vector<uint8_t>(packet, packet + size), pcm});
    if (frames_.size() > kMaxFrames) {
        frames_.pop_front();
        ++counts.late;
    }
}

bool Outbox::empty()
{
    std::lock_guard<std::mutex> guard(lock_);
    return frames_.empty();
}

bool Outbox::available(uint32_t *compressed, uint32_t *uncompressed, uint32_t rate)
{
    std::lock_guard<std::mutex> guard(lock_);
    size_t bytes = 0;
    for (const Frame &frame : frames_) bytes += kFrameHeader + frame.opus.size();
    if (compressed) *compressed = bytes ? (uint32_t)(kHeader + bytes + kTail) : 0;
    if (uncompressed) *uncompressed = (uint32_t)(rawSamples(frames_.size(), validRate(rate)) * 2);
    return !frames_.empty();
}

Result Outbox::take(uint64_t steamId, bool wantCompressed, void *dest, uint32_t size, uint32_t *written, bool wantRaw, void *rawDest, uint32_t rawSize, uint32_t *rawWritten, uint32_t rawRate)
{
    if (written) *written = 0;
    if (rawWritten) *rawWritten = 0;
    std::lock_guard<std::mutex> guard(lock_);
    if (frames_.empty()) return Result::NoData;
    wantCompressed = wantCompressed && dest;
    wantRaw = wantRaw && rawDest;
    if (!wantCompressed && !wantRaw) return Result::BufferTooSmall;
    rawRate = validRate(rawRate);

    // As many frames as fit in the buffers of the game: the rest is for its next call.
    size_t count = 0, bytes = 0;
    for (const Frame &frame : frames_) {
        const size_t more = bytes + kFrameHeader + frame.opus.size();
        if (wantCompressed && kHeader + more + kTail > size) break;
        if (wantRaw && rawSamples(count + 1, rawRate) * 2 > rawSize) break;
        bytes = more;
        ++count;
    }
    if (!count) return Result::BufferTooSmall;

    if (wantCompressed) {
        std::vector<uint8_t> out;
        out.reserve(kHeader + bytes + kTail);
        for (int i = 0; i < 8; ++i) out.push_back((uint8_t)(steamId >> (8 * i)));
        out.push_back(11);
        put16(out, kRate);
        out.push_back(6);
        put16(out, (uint16_t)bytes);
        for (size_t i = 0; i < count; ++i) {
            put16(out, (uint16_t)frames_[i].opus.size());
            put16(out, frames_[i].number);
            out.insert(out.end(), frames_[i].opus.begin(), frames_[i].opus.end());
        }
        const uint32_t crc = crc32(out.data(), out.size());
        for (int i = 0; i < 4; ++i) out.push_back((uint8_t)(crc >> (8 * i)));
        memcpy(dest, out.data(), out.size());
        if (written) *written = (uint32_t)out.size();
    }
    if (wantRaw) {
        std::vector<int16_t> in, out;
        for (size_t i = 0; i < count; ++i) in.insert(in.end(), frames_[i].pcm.begin(), frames_[i].pcm.end());
        // Made for this call alone, with a short silence after it so that its last samples come out too.
        Resampler resampler(kRate, (int)rawRate);
        resampler.push(in.data(), in.size(), out);
        if ((int)rawRate != kRate) {
            const std::vector<int16_t> silence(64, 0);
            resampler.push(silence.data(), silence.size(), out);
        }
        out.resize(std::min(out.size(), std::min<size_t>(rawSamples(count, rawRate) - 1, rawSize / 2)));
        memcpy(rawDest, out.data(), out.size() * 2);
        if (rawWritten) *rawWritten = (uint32_t)(out.size() * 2);
    }
    frames_.erase(frames_.begin(), frames_.begin() + count);
    return Result::OK;
}

Inbox::~Inbox() { for (auto &one : speakers_) forget(one.second); }

void Inbox::forget(Speaker &speaker)
{
    if (speaker.decoder) opus_decoder_destroy(speaker.decoder);
    delete speaker.resampler;
    speaker.decoder = nullptr;
    speaker.resampler = nullptr;
}

/** False when the packet is not one of Steam's, before anything of it reaches a decoder. */
bool Inbox::decode(const uint8_t *data, size_t size, uint32_t rate, std::vector<int16_t> &out)
{
    if (size < 8 + kTail) return false;
    const size_t end = size - kTail;
    if (crc32(data, end) != ((uint32_t)get16(data + end) | ((uint32_t)get16(data + end + 2) << 16))) return false;
    uint64_t id = 0;
    for (int i = 0; i < 8; ++i) id |= (uint64_t)data[i] << (8 * i);

    if (!speakers_.count(id) && speakers_.size() >= kMaxSpeakers) {
        auto oldest = std::min_element(speakers_.begin(), speakers_.end(), [](const auto &a, const auto &b) { return a.second.used < b.second.used; });
        forget(oldest->second);
        speakers_.erase(oldest);
    }
    Speaker &speaker = speakers_[id];
    speaker.used = ++clock_;

    // Opus decodes at any of its own rates, whatever the one of the encoder: at the one asked for when it is one of them, else at 48,000 Hz and brought to it.
    const bool own = rate == 8000 || rate == 12000 || rate == 16000 || rate == 24000 || rate == 48000;
    const int decoded = own ? (int)rate : 48000;
    if (!speaker.decoder || speaker.rate != decoded) {
        forget(speaker);
        int error = 0;
        speaker.decoder = opus_decoder_create(decoded, 1, &error);
        speaker.rate = decoded;
        speaker.next = 0;
        if (!speaker.decoder) return false;
    }
    if (!own && (!speaker.resampler || speaker.resampler->to() != (int)rate)) {
        delete speaker.resampler;
        speaker.resampler = new Resampler(decoded, (int)rate);
    }

    std::vector<int16_t> sound;
    int16_t piece[5760];  // 120 ms at 48,000 Hz, the longest an Opus packet holds.
    int length = decoded / 50;
    uint32_t sourceRate = kRate;
    size_t at = 8;
    while (at + 3 <= end && sound.size() < kMaxSound) {
        const uint8_t type = data[at];
        const uint16_t value = get16(data + at + 1);
        at += 3;
        if (type == 11) {
            if (value) sourceRate = value;
        } else if (type == 0) {
            const size_t silent = std::min<size_t>(std::min<uint64_t>((uint64_t)value * decoded / sourceRate, decoded / kMaxSilence), kMaxSound - sound.size());
            sound.insert(sound.end(), silent, 0);
        } else if (type == 6) {
            if (at + value > end) return false;
            const size_t stop = at + value;
            while (at + 2 <= stop && sound.size() < kMaxSound) {
                const uint16_t bytes = get16(data + at);
                at += 2;
                if (bytes == 0xFFFF) {
                    opus_decoder_ctl(speaker.decoder, OPUS_RESET_STATE);
                    speaker.next = 0;
                    continue;
                }
                if (at + 2 + bytes > stop) return false;
                const uint16_t number = get16(data + at);
                at += 2;
                const uint16_t lost = (uint16_t)(number - speaker.next);
                if (lost > kMaxLost) opus_decoder_ctl(speaker.decoder, OPUS_RESET_STATE);  // A gap too long, or the start of another recording.
                else for (int i = 0; i < lost; ++i) {
                    const int made = opus_decode(speaker.decoder, nullptr, 0, piece, length, 0);
                    if (made > 0) sound.insert(sound.end(), piece, piece + made);
                }
                // An empty frame is one the other side left out: made up like a lost one, for the usual length.
                const int made = opus_decode(speaker.decoder, bytes ? data + at : nullptr, bytes, piece, bytes ? (int)(sizeof piece / sizeof *piece) : length, 0);
                if (made > 0) {
                    sound.insert(sound.end(), piece, piece + made);
                    length = made;
                }
                speaker.next = (uint16_t)(number + 1);
                at += bytes;
            }
            at = stop;
        } else {
            return false;
        }
    }
    if (own) out = std::move(sound);
    else speaker.resampler->push(sound.data(), sound.size(), out);
    return true;
}

Result Inbox::decompress(const void *packet, uint32_t size, void *dest, uint32_t destSize, uint32_t *written, uint32_t rate)
{
    if (written) *written = 0;
    if (!packet || !size) return Result::NoData;
    rate = validRate(rate);
    const uint8_t *data = (const uint8_t *)packet;
    std::lock_guard<std::mutex> guard(lock_);
    std::vector<int16_t> sound;
    if (waitingRate_ == rate && waitingPacket_.size() == size && memcmp(waitingPacket_.data(), data, size) == 0) {
        sound = std::move(waitingSound_);
    } else if (!decode(data, size, rate, sound)) {
        return Result::DataCorrupted;
    }
    waitingPacket_.clear();
    waitingSound_.clear();
    waitingRate_ = 0;
    const size_t bytes = sound.size() * 2;
    if (written) *written = (uint32_t)bytes;
    if (bytes > destSize || (bytes && !dest)) {
        waitingPacket_.assign(data, data + size);
        waitingSound_ = std::move(sound);
        waitingRate_ = rate;
        return Result::BufferTooSmall;
    }
    if (bytes) memcpy(dest, sound.data(), bytes);
    return Result::OK;
}

void Trace::count(Answers &answers, Result result)
{
    const size_t at = (size_t)result;
    answers[at < answers.size() - 1 ? at : answers.size() - 1].fetch_add(1, std::memory_order_relaxed);
}

void Trace::heard(int loudest, uint64_t sum, uint32_t samples)
{
    int before = loudest_.load(std::memory_order_relaxed);
    while (loudest > before && !loudest_.compare_exchange_weak(before, loudest, std::memory_order_relaxed)) {}
    sum_.fetch_add(sum, std::memory_order_relaxed);
    samples_.fetch_add(samples, std::memory_order_relaxed);
}

void Trace::asked(Result result) { count(asked_, result); }

void Trace::taken(Result result, uint32_t bytes, int64_t now)
{
    count(taken_, result);
    if (result != Result::OK) return;
    bytes_.fetch_add(bytes, std::memory_order_relaxed);
    lastPacket_.store(now, std::memory_order_relaxed);
}

void Trace::decoded(Result result, const void *packet, uint32_t size, const void *sound, uint32_t bytes, uint32_t room, uint32_t rate)
{
    int loudest = 0;
    uint64_t from = 0;
    if (result == Result::OK) {
        // Only how many different people were heard is written, never who: a game that decodes its own player alone shows one.
        if (size >= sizeof from) memcpy(&from, packet, sizeof from);
        for (uint32_t i = 0; i + 1 < bytes; i += 2) {
            int16_t sample;
            memcpy(&sample, (const uint8_t *)sound + i, 2);
            loudest = std::max(loudest, abs((int)sample));
        }
    }
    std::lock_guard<std::mutex> guard(decodedLock_);
    if (result == Result::OK) {
        ++decodedOk_;
        if (speakers_.size() < kMaxSpeakers) speakers_.insert(from);
        decodedBytes_ += bytes;
        decodedLoudest_ = std::max(decodedLoudest_, loudest);
    } else if (result == Result::BufferTooSmall) {
        ++decodedSmall_;
    } else {
        ++decodedRefused_;
    }
    room_ = room;
    rate_ = rate;
}

bool Trace::event(Event event, int64_t now, std::string &line)
{
    const bool start = event == Event::NewRecording || event == Event::SameRecording || event == Event::AlreadyRecording;
    (start ? starts_ : stops_).fetch_add(1, std::memory_order_relaxed);
    std::lock_guard<std::mutex> guard(eventLock_);
    const bool nothing = event == Event::AlreadyRecording || event == Event::NotRecording;
    if (nothing && anyEvent_ && event == lastEvent_) return false;
    if (!anyEvent_ || now - eventsFrom_ >= kEventsTime) {
        eventsFrom_ = now;
        events_ = 0;
    }
    if (events_ >= kEvents) return false;
    ++events_;
    anyEvent_ = true;
    lastEvent_ = event;
    switch (event) {
        case Event::NewRecording: line = "voice: Start, a new recording"; break;
        case Event::SameRecording: line = "voice: Start just after a Stop, the same recording goes on"; break;
        case Event::AlreadyRecording: line = "voice: Start, already recording"; break;
        case Event::Stopped: line = "voice: Stop, the recording ends in a moment"; break;
        case Event::NotRecording: line = "voice: Stop, nothing was recorded"; break;
    }
    if (events_ == kEvents) line += " (the next ones are only counted for a while)";
    return true;
}

bool Trace::due(Outbox::Counts &frames, int64_t now, std::string &line)
{
    int64_t next = next_.load(std::memory_order_relaxed);
    if (next >= 0 && now < next) return false;
    // One thread alone takes the turn; the first call only starts the clock.
    if (!next_.compare_exchange_strong(next, now + kEvery, std::memory_order_relaxed) || next < 0) return false;

    const auto empty = [](std::atomic<uint32_t> &value) { return (unsigned)value.exchange(0, std::memory_order_relaxed); };
    std::array<unsigned, 7> asked, taken;
    unsigned askedAll = 0;
    for (size_t i = 0; i < asked.size(); ++i) {
        askedAll += asked[i] = empty(asked_[i]);
        taken[i] = empty(taken_[i]);
    }
    const uint64_t samples = samples_.exchange(0, std::memory_order_relaxed), sum = sum_.exchange(0, std::memory_order_relaxed);
    const int64_t last = lastPacket_.load(std::memory_order_relaxed);
    char since[48] = "no packet yet";
    if (last >= 0) snprintf(since, sizeof since, "last packet %.1f s ago", (double)std::max<int64_t>(0, now - last) / 1000);

    const auto add = [&line](const char *format, ...) {
        char text[320];
        va_list values;
        va_start(values, format);
        vsnprintf(text, sizeof text, format, values);
        va_end(values);
        line += text;
    };
    line.clear();
    // Longer than five seconds when the game made no call for a while.
    add("voice: in %.1f s, microphone loudest %d, average %u, %u frame(s) read, %u held back as silence, %u too old", (double)(now - next + kEvery) / 1000, loudest_.exchange(0, std::memory_order_relaxed),
        (unsigned)(samples ? sum / samples : 0), empty(frames.read), empty(frames.held), empty(frames.late));
    add("; %u packet(s) given (%u bytes), %s", taken[(size_t)Result::OK], empty(bytes_), since);
    add("; GetVoice: %u no data, %u not recording, %u too small", taken[(size_t)Result::NoData], taken[(size_t)Result::NotRecording], taken[(size_t)Result::BufferTooSmall]);
    add("; GetAvailableVoice: %u call(s), %u ok, %u no data, %u not recording", askedAll, asked[(size_t)Result::OK], asked[(size_t)Result::NoData], asked[(size_t)Result::NotRecording]);
    add("; %u Start, %u Stop", empty(starts_), empty(stops_));

    std::lock_guard<std::mutex> guard(decodedLock_);
    add("; %u decoded (%u bytes, loudest %d) from %u speaker(s), %u without room, %u refused, asked at %u Hz in %u bytes",
        decodedOk_, decodedBytes_, decodedLoudest_, (unsigned)speakers_.size(), decodedSmall_, decodedRefused_, rate_, room_);
    speakers_.clear();
    decodedLoudest_ = 0;
    decodedOk_ = decodedSmall_ = decodedRefused_ = decodedBytes_ = 0;
    return true;
}

}  // namespace gp_voice

#ifdef __ANDROID__
#include <aaudio/AAudio.h>
#include <android/log.h>
#include <dlfcn.h>
#include <pthread.h>
#include <chrono>
#include <condition_variable>
#include <thread>

namespace gp_voice {
namespace {

using Clock = std::chrono::steady_clock;
constexpr auto kTailTime = std::chrono::milliseconds(250);   // Steam goes on for a moment after the game stops: a key is often released before the end of the word.
constexpr auto kUnread = std::chrono::seconds(2);            // A game that stops reading (paused, its device put down) does not keep the microphone open.

/** The functions of the system's audio library, looked for when a game first records: nothing more is loaded for the others. */
struct Audio {
    aaudio_result_t (*createStreamBuilder)(AAudioStreamBuilder **);
    void (*setDirection)(AAudioStreamBuilder *, aaudio_direction_t);
    void (*setFormat)(AAudioStreamBuilder *, aaudio_format_t);
    void (*setChannelCount)(AAudioStreamBuilder *, int32_t);
    void (*setSampleRate)(AAudioStreamBuilder *, int32_t);
    void (*setInputPreset)(AAudioStreamBuilder *, aaudio_input_preset_t);
    aaudio_result_t (*openStream)(AAudioStreamBuilder *, AAudioStream **);
    aaudio_result_t (*deleteBuilder)(AAudioStreamBuilder *);
    aaudio_result_t (*requestStart)(AAudioStream *);
    aaudio_result_t (*read)(AAudioStream *, void *, int32_t, int64_t);
    aaudio_result_t (*close)(AAudioStream *);
    int32_t (*getSampleRate)(AAudioStream *);
    int32_t (*getChannelCount)(AAudioStream *);
    aaudio_format_t (*getFormat)(AAudioStream *);
    bool ok = false;

    Audio()
    {
        void *lib = dlopen("libaaudio.so", RTLD_NOW);
        if (!lib) return;
        auto find = [&](auto &f, const char *name) { f = (std::remove_reference_t<decltype(f)>)dlsym(lib, name); return f != nullptr; };
        ok = find(createStreamBuilder, "AAudio_createStreamBuilder") && find(setDirection, "AAudioStreamBuilder_setDirection") && find(setFormat, "AAudioStreamBuilder_setFormat") &&
             find(setChannelCount, "AAudioStreamBuilder_setChannelCount") && find(setSampleRate, "AAudioStreamBuilder_setSampleRate") && find(openStream, "AAudioStreamBuilder_openStream") &&
             find(deleteBuilder, "AAudioStreamBuilder_delete") && find(requestStart, "AAudioStream_requestStart") && find(read, "AAudioStream_read") && find(close, "AAudioStream_close") &&
             find(getSampleRate, "AAudioStream_getSampleRate") && find(getChannelCount, "AAudioStream_getChannelCount") && find(getFormat, "AAudioStream_getFormat");
        find(setInputPreset, "AAudioStreamBuilder_setInputPreset");
    }
};

/** Keeps this library in memory for good: a game that shuts Steam down unloads it, and the code of the microphone's thread would go from under it. False when it could not be done. */
bool stayLoaded()
{
    Dl_info self{};
    // The handle is never closed, on purpose.
    return dladdr((void *)&stayLoaded, &self) && self.dli_fname && dlopen(self.dli_fname, RTLD_NOW);
}

Trace &trace()
{
    static Trace *one = new Trace();
    return *one;
}

/** The microphone, on a thread of its own that sleeps while nothing is recorded. */
class Microphone {
public:
    Event start()
    {
        std::lock_guard<std::mutex> alone(life_);
        std::lock_guard<std::mutex> guard(lock_);
        asked_ = Clock::now();
        if (recording_) return Event::AlreadyRecording;
        // Pressed again before the end of the tail, the same recording goes on; else nothing of the one before is left for the game to send late.
        const bool fresh = Clock::now() >= tail_;
        if (fresh) outbox.begin();
        recording_ = true;
        if (!thread_.joinable() && !pinned_ && !(pinned_ = stayLoaded())) {
            __android_log_write(ANDROID_LOG_WARN, "GPSteam", "voice: the library cannot be kept in memory, the microphone is left closed");
        } else if (!thread_.joinable()) {
            try {
                quit_ = false;
                thread_ = std::thread([this] { run(); });
            } catch (const std::exception &) {
                __android_log_write(ANDROID_LOG_WARN, "GPSteam", "voice: no thread for the microphone");
            }
        }
        wake_.notify_all();
        return fresh ? Event::NewRecording : Event::SameRecording;
    }

    Event stop()
    {
        std::lock_guard<std::mutex> guard(lock_);
        if (!recording_) return Event::NotRecording;
        recording_ = false;
        tail_ = Clock::now() + kTailTime;
        return Event::Stopped;
    }

    /** Steam is shut down by the game: closes the microphone and waits for the thread to end, since the game may unload this library next. */
    void shutdown()
    {
        std::lock_guard<std::mutex> alone(life_);
        {
            std::lock_guard<std::mutex> guard(lock_);
            recording_ = false;
            tail_ = {};
            quit_ = true;
        }
        wake_.notify_all();
        if (thread_.joinable()) thread_.join();
        outbox.begin();
    }

    /** The game reads: says whether it is still being recorded. */
    bool read()
    {
        std::lock_guard<std::mutex> guard(lock_);
        asked_ = Clock::now();
        const bool on = wanted();
        if (on) wake_.notify_all();
        return on;
    }

    Outbox outbox;

private:
    bool wanted() const { return recording_ || Clock::now() < tail_; }
    bool wantedAndRead() const { return !quit_ && wanted() && Clock::now() - asked_ < kUnread; }

    /** Waits, less long when Steam is shut down. */
    void rest(std::chrono::milliseconds time)
    {
        std::unique_lock<std::mutex> guard(lock_);
        wake_.wait_for(guard, time, [this] { return quit_; });
    }

    AAudioStream *open(const Audio &audio, bool forVoice, aaudio_result_t &result)
    {
        AAudioStreamBuilder *builder = nullptr;
        result = audio.createStreamBuilder(&builder);
        if (result != AAUDIO_OK) return nullptr;
        audio.setDirection(builder, AAUDIO_DIRECTION_INPUT);
        audio.setFormat(builder, AAUDIO_FORMAT_PCM_I16);
        audio.setChannelCount(builder, 1);
        audio.setSampleRate(builder, 48000);
        // The sound of the game comes out next to the microphone: the preset of the calls takes it out.
        if (forVoice && audio.setInputPreset) audio.setInputPreset(builder, AAUDIO_INPUT_PRESET_VOICE_COMMUNICATION);
        AAudioStream *stream = nullptr;
        result = audio.openStream(builder, &stream);
        audio.deleteBuilder(builder);
        if (result != AAUDIO_OK) return nullptr;
        if (audio.getFormat(stream) != AAUDIO_FORMAT_PCM_I16 || audio.getChannelCount(stream) < 1) result = AAUDIO_ERROR_INVALID_FORMAT;
        if (result == AAUDIO_OK) result = audio.requestStart(stream);
        if (result == AAUDIO_OK) return stream;
        audio.close(stream);
        return nullptr;
    }

    void run()
    {
        pthread_setname_np(pthread_self(), "GPVoice");
        const Audio audio;
        if (!audio.ok) {
            __android_log_write(ANDROID_LOG_WARN, "GPSteam", "voice: this system has no AAudio, the microphone cannot be read");
            return;
        }
        int failures = 0;
        for (;;) {
            {
                std::unique_lock<std::mutex> guard(lock_);
                wake_.wait(guard, [this] { return quit_ || wantedAndRead(); });
                if (quit_) return;
            }
            aaudio_result_t result = AAUDIO_OK;
            const bool call = mode() == Mode::Call;
            AAudioStream *stream = open(audio, call, result);
            if (!stream && call) stream = open(audio, false, result);
            if (!stream) {
                // The player may not have answered the question of the permission yet, or another app holds the microphone: tried again, less often after a while.
                if (failures++ == 0) __android_log_print(ANDROID_LOG_WARN, "GPSteam", "voice: the microphone could not be opened (%d), tried again", (int)result);
                rest(std::chrono::seconds(failures < 30 ? 1 : 5));
                continue;
            }
            const bool heard = record(audio, stream);
            audio.close(stream);
            if (heard) {
                failures = 0;
            } else {
                // Opened, and yet nothing can be read: tried again like one that does not open.
                rest(std::chrono::seconds(failures++ < 30 ? 1 : 5));
            }
        }
    }

    /** False when nothing could be read from it. */
    bool record(const Audio &audio, AAudioStream *stream)
    {
        const int rate = audio.getSampleRate(stream), channels = audio.getChannelCount(stream);
        __android_log_print(ANDROID_LOG_INFO, "GPSteam", "voice: the microphone is open, %d Hz, %d channel(s), %s mode", rate, channels, mode() == Mode::Call ? "call" : "normal");
        Resampler resampler(rate, kRate);
        std::vector<int16_t> in((size_t)(rate / 50) * channels), mono, out;
        // What was heard before the microphone closed (a game paused, a device changed) is too old to be sent.
        outbox.begin();
        int loudest = 0;
        bool heard = false, any = false;
        for (;;) {
            {
                std::lock_guard<std::mutex> guard(lock_);
                if (!wantedAndRead()) {
                    // The game stopped reading: what it left must not go out when it comes back.
                    if (Clock::now() - asked_ >= kUnread) outbox.begin();
                    break;
                }
            }
            const aaudio_result_t got = audio.read(stream, in.data(), rate / 50, 200 * 1000000LL);
            if (got < 0) {
                // The device changed (a headset plugged in), or the system took the microphone away: opened again.
                __android_log_print(ANDROID_LOG_INFO, "GPSteam", "voice: the microphone stopped (%d)", (int)got);
                if (any) rest(std::chrono::milliseconds(200));
                return any;
            }
            if (got == 0) continue;
            any = true;
            mono.assign((size_t)got, 0);
            int now = 0;
            uint64_t sum = 0;
            for (int i = 0; i < got; ++i) {
                mono[(size_t)i] = in[(size_t)i * channels];
                const int level = abs((int)mono[(size_t)i]);
                now = std::max(now, level);
                sum += (uint64_t)level;
            }
            loudest = std::max(loudest, now);
            trace().heard(now, sum, (uint32_t)got);
            if (!heard && loudest > 0) {
                heard = true;
                __android_log_write(ANDROID_LOG_INFO, "GPSteam", "voice: the microphone gives sound");
            }
            out.clear();
            resampler.push(mono.data(), mono.size(), out);
            outbox.feed(out.data(), out.size());
        }
        __android_log_print(ANDROID_LOG_INFO, "GPSteam", "voice: the microphone is closed, loudest sample %d", loudest);
        return true;
    }

    /** Held for the whole of a start or a shutdown: the thread never takes it. */
    std::mutex life_;
    std::mutex lock_;
    std::condition_variable wake_;
    std::thread thread_;
    bool pinned_ = false, recording_ = false, quit_ = false;
    Clock::time_point tail_{}, asked_{};
};

// Never destroyed: the thread may still run while the process ends.
std::atomic<bool> used{false};
// The game recorded or decoded once: before that, nothing is counted nor written.
std::atomic<bool> traced{false};

Microphone &microphone()
{
    static Microphone *one = new Microphone();
    return *one;
}

Inbox &inbox()
{
    static Inbox *one = new Inbox();
    return *one;
}

int64_t milliseconds() { return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count(); }

void write(const std::string &line) { __android_log_write(ANDROID_LOG_INFO, "GPSteam", line.c_str()); }

void writeEvent(Event event)
{
    traced = true;
    std::string line;
    if (trace().event(event, milliseconds(), line)) write(line);
}

/** After a call of the game, on its own thread. */
void writeDue(int64_t now)
{
    std::string line;
    if (trace().due(microphone().outbox.counts, now, line)) write(line);
}

}  // namespace

void start()
{
    used = true;
    writeEvent(microphone().start());
}

void shutdown()
{
    if (used) microphone().shutdown();
}

void stop()
{
    const Event event = microphone().stop();
    // A game that stops what it never started does not use the microphone.
    if (used) writeEvent(event);
}

Result available(uint32_t *compressed, uint32_t *uncompressed, uint32_t rate)
{
    if (compressed) *compressed = 0;
    if (uncompressed) *uncompressed = 0;
    const bool on = microphone().read();
    const Result result = microphone().outbox.available(compressed, uncompressed, rate) ? Result::OK : on ? Result::NoData : Result::NotRecording;
    if (traced) {
        trace().asked(result);
        writeDue(milliseconds());
    }
    return result;
}

Result take(uint64_t steamId, bool wantCompressed, void *dest, uint32_t size, uint32_t *written, bool wantRaw, void *rawDest, uint32_t rawSize, uint32_t *rawWritten, uint32_t rawRate)
{
    const bool on = microphone().read();
    Result result = microphone().outbox.take(steamId, wantCompressed, dest, size, written, wantRaw, rawDest, rawSize, rawWritten, rawRate);
    if (result == Result::NoData && !on) result = Result::NotRecording;
    if (traced) {
        const int64_t now = milliseconds();
        trace().taken(result, written ? *written : 0, now);
        writeDue(now);
    }
    return result;
}

Result decompress(const void *packet, uint32_t size, void *dest, uint32_t destSize, uint32_t *written, uint32_t rate)
{
    uint32_t bytes = 0;
    const Result result = inbox().decompress(packet, size, dest, destSize, &bytes, rate);
    if (written) *written = bytes;
    traced = true;
    trace().decoded(result, packet, size, dest, bytes, destSize, rate);
    writeDue(milliseconds());
    return result;
}

}  // namespace gp_voice
#endif
#endif
