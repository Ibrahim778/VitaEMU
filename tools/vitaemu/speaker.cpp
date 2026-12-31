#include "speaker.h"

#ifdef _WIN32

#include <algorithm>
#include <list>

#include <windows.h>

#include <mmsystem.h>

#include "hw/board/sound_track.h"

namespace {
constexpr std::size_t kPause = vitaemu::kSoundRate / 10 * 2;   // samples: a tenth of a second of silence ends a sound
constexpr std::size_t kLongest = vitaemu::kSoundRate * 5 * 2;  // and so do five seconds
}  // namespace

struct Speaker::State {
    struct Piece {
        std::vector<std::int16_t> samples;
        WAVEHDR header{};
    };
    HWAVEOUT out = nullptr;
    std::vector<std::int16_t> sound;
    std::size_t quiet = 0;     // samples of silence at the end of it
    std::list<Piece> playing;  // the device reads them until it says that it is done

    void send() {
        sound.resize(sound.size() - quiet);
        quiet = 0;
        for (auto p = playing.begin(); p != playing.end();) {
            if (p->header.dwFlags & WHDR_DONE && !waveOutUnprepareHeader(out, &p->header, sizeof p->header)) {
                p = playing.erase(p);
            } else {
                ++p;  // also while the device still has it, whatever the flag says
            }
        }
        Piece& piece = playing.emplace_back();
        piece.samples.swap(sound);
        piece.header.lpData = reinterpret_cast<char*>(piece.samples.data());
        piece.header.dwBufferLength = static_cast<DWORD>(piece.samples.size() * 2);
        if (waveOutPrepareHeader(out, &piece.header, sizeof piece.header)) {
            playing.pop_back();
        } else if (waveOutWrite(out, &piece.header, sizeof piece.header)) {
            piece.header.dwFlags |= WHDR_DONE;  // it was not taken: gone with the next one
        }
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

#elif defined(__APPLE__)

#include <AudioToolbox/AudioToolbox.h>
#include <CoreAudio/CoreAudio.h>

#include "sound_buffer.h"

// The unit for the default output goes along when that changes: to headphones that connect, and back when they leave.
struct Speaker::State {
    AudioUnit out = nullptr;
    SoundBuffer sound;
    std::size_t passed = 0;  // samples since the last attempt to open it

    static OSStatus fill(void* state, AudioUnitRenderActionFlags* /*flags*/, const AudioTimeStamp* /*at*/, UInt32 /*bus*/,
                         UInt32 frames, AudioBufferList* to) {
        static_cast<State*>(state)->sound.take(static_cast<std::int16_t*>(to->mBuffers[0].mData), frames);
        return noErr;
    }

    void open() {
        AudioComponentDescription wanted{};
        wanted.componentType = kAudioUnitType_Output;
        wanted.componentSubType = kAudioUnitSubType_DefaultOutput;
        wanted.componentManufacturer = kAudioUnitManufacturer_Apple;
        const AudioComponent component = AudioComponentFindNext(nullptr, &wanted);
        if (!component || AudioComponentInstanceNew(component, &out)) {
            out = nullptr;
            return;
        }
        AudioStreamBasicDescription format{};
        format.mSampleRate = vitaemu::kSoundRate;
        format.mFormatID = kAudioFormatLinearPCM;
        format.mFormatFlags = kLinearPCMFormatFlagIsSignedInteger | kLinearPCMFormatFlagIsPacked;
        format.mBytesPerPacket = format.mBytesPerFrame = 4;
        format.mFramesPerPacket = 1;
        format.mChannelsPerFrame = 2;
        format.mBitsPerChannel = 16;
        const AURenderCallbackStruct source{fill, this};
        if (AudioUnitSetProperty(out, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &format,
                                 sizeof format) ||
            AudioUnitSetProperty(out, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, &source,
                                 sizeof source) ||
            AudioUnitInitialize(out) || AudioOutputUnitStart(out)) {
            close();
            return;
        }
        // Half of what is usual is asked for at once, as all of it is heard later. If the device will not, so be it.
        const UInt32 frames = 256;
        AudioUnitSetProperty(out, kAudioDevicePropertyBufferFrameSize, kAudioUnitScope_Global, 0, &frames,
                             sizeof frames);
    }

    void close() {
        if (!out)
            return;
        AudioOutputUnitStop(out);
        AudioUnitUninitialize(out);
        AudioComponentInstanceDispose(out);
        out = nullptr;
    }
};

Speaker::Speaker() : state_(std::make_unique<State>()) { state_->open(); }

Speaker::~Speaker() { state_->close(); }

void Speaker::play(const std::vector<std::int16_t>& samples) {
    State& s = *state_;
    if (!s.out) {  // there was no output: perhaps there is one now
        s.passed += samples.size();
        if (s.passed < vitaemu::kSoundRate * 2)
            return;
        s.passed = 0;
        s.open();
    }
    s.sound.put(samples);
}

#else

struct Speaker::State {};
Speaker::Speaker() = default;
Speaker::~Speaker() = default;
void Speaker::play(const std::vector<std::int16_t>& /*samples*/) {}

#endif
