#include "speaker.h"

#include "hw/board/sound_track.h"

namespace {
constexpr std::size_t kPause = vitaemu::kSoundRate / 10 * 2;    // samples: a tenth of a second of silence ends a sound
constexpr std::size_t kLongest = vitaemu::kSoundRate * 5 * 2;   // and so do five seconds
}  // namespace

#ifdef _WIN32

#include <algorithm>
#include <list>

#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mmsystem.h>

struct Speaker::State {
    struct Piece {
        std::vector<std::int16_t> samples;
        WAVEHDR header{};
    };
    HWAVEOUT out = nullptr;
    std::vector<std::int16_t> sound;
    std::size_t quiet = 0;    // samples of silence at the end of it
    std::list<Piece> playing;  // the device reads them until it says that it is done

    void send() {
        sound.resize(sound.size() - quiet);
        quiet = 0;
        for (auto p = playing.begin(); p != playing.end();)
            if (p->header.dwFlags & WHDR_DONE) {
                waveOutUnprepareHeader(out, &p->header, sizeof p->header);
                p = playing.erase(p);
            } else {
                ++p;
            }
        Piece& piece = playing.emplace_back();
        piece.samples.swap(sound);
        piece.header.lpData = reinterpret_cast<char*>(piece.samples.data());
        piece.header.dwBufferLength = static_cast<DWORD>(piece.samples.size() * 2);
        if (waveOutPrepareHeader(out, &piece.header, sizeof piece.header))
            playing.pop_back();
        else if (waveOutWrite(out, &piece.header, sizeof piece.header))
            piece.header.dwFlags |= WHDR_DONE;  // it was not taken: gone with the next one
    }
};

Speaker::Speaker() : state_(std::make_unique<State>()) {
    WAVEFORMATEX format{};
    format.wFormatTag = WAVE_FORMAT_PCM;
    format.nChannels = 2;
    format.nSamplesPerSec = vitaemu::kSoundRate;
    format.nBlockAlign = 4;
    format.nAvgBytesPerSec = vitaemu::kSoundRate * 4;
    format.wBitsPerSample = 16;
    if (waveOutOpen(&state_->out, WAVE_MAPPER, &format, 0, 0, CALLBACK_NULL))
        state_->out = nullptr;
}

Speaker::~Speaker() {
    if (!state_->out)
        return;
    waveOutReset(state_->out);
    for (State::Piece& p : state_->playing)
        waveOutUnprepareHeader(state_->out, &p.header, sizeof p.header);
    waveOutClose(state_->out);
}

#elif defined(__APPLE__)

#include <AudioToolbox/AudioToolbox.h>

#include <cstring>

struct Speaker::State {
    AudioQueueRef out = nullptr;
    std::vector<std::int16_t> sound;
    std::size_t quiet = 0;  // samples of silence at the end of it

    void send() {
        sound.resize(sound.size() - quiet);
        quiet = 0;
        const UInt32 size = static_cast<UInt32>(sound.size() * 2);
        AudioQueueBufferRef piece = nullptr;
        if (AudioQueueAllocateBuffer(out, size, &piece) == noErr) {
            std::memcpy(piece->mAudioData, sound.data(), size);
            piece->mAudioDataByteSize = size;
            if (AudioQueueEnqueueBuffer(out, piece, 0, nullptr) != noErr)
                AudioQueueFreeBuffer(out, piece);
            else
                AudioQueueStart(out, nullptr);  // which changes nothing if it plays already
        }
        sound.clear();
    }
};

Speaker::Speaker() : state_(std::make_unique<State>()) {
    AudioStreamBasicDescription format{};
    format.mFormatID = kAudioFormatLinearPCM;
    format.mFormatFlags = kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked;
    format.mSampleRate = vitaemu::kSoundRate;
    format.mChannelsPerFrame = 2;
    format.mBitsPerChannel = 16;
    format.mBytesPerFrame = format.mBytesPerPacket = 4;
    format.mFramesPerPacket = 1;
    const auto played = [](void*, AudioQueueRef queue, AudioQueueBufferRef piece) { AudioQueueFreeBuffer(queue, piece); };
    if (AudioQueueNewOutput(&format, played, nullptr, nullptr, nullptr, 0, &state_->out) != noErr)
        state_->out = nullptr;
}

Speaker::~Speaker() {
    if (state_->out)
        AudioQueueDispose(state_->out, true);
}

#else

struct Speaker::State {};
Speaker::Speaker() = default;
Speaker::~Speaker() = default;
void Speaker::play(const std::vector<std::int16_t>&) {}

#endif

#if defined(_WIN32) || defined(__APPLE__)
void Speaker::play(const std::vector<std::int16_t>& samples) {
    State& s = *state_;
    if (!s.out)
        return;
    for (std::size_t i = 0; i + 1 < samples.size(); i += 2) {
        const bool silent = !samples[i] && !samples[i + 1];
        if (silent && s.sound.empty())
            continue;
        s.sound.insert(s.sound.end(), {samples[i], samples[i + 1]});
        s.quiet = silent ? s.quiet + 2 : 0;
        if (s.quiet >= kPause || s.sound.size() >= kLongest)
            s.send();
    }
}
#endif
