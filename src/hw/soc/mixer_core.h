// The processor in an audio mixer: a small signal processor with words of 24 bits, two memories
// for data, and one instruction that multiplies, adds and loads two words at once. Nobody has
// described it. What it does was read from the one program there is for it, the audio driver's,
// and that program does its work here as it should: docs/hardware/audio.md. An instruction that
// this program does not run puts the processor in trouble.
#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <vector>

#include "hw/soc/sound_line.h"

namespace vitaemu {

class MixerTranslator;

class MixerCore {
public:
    static constexpr unsigned kMemory = 0x1000;  // words in each of the two memories, and halfwords of a program

    MixerCore();
    ~MixerCore();
    MixerCore(const MixerCore&) = delete;
    MixerCore& operator=(const MixerCore&) = delete;
    MixerCore(MixerCore&&) noexcept;
    MixerCore& operator=(MixerCore&&) noexcept;
    void reset();

    // Whether its programs are translated for the PC, where that is possible, or interpreted.
    static inline bool translated_by_default = true;
    void translated(bool on);                                                // before start()
    const MixerTranslator* translator() const { return translator_.get(); }  // once a program has been started

    // Words of the program, and of y memory, from this one on. False: they do not fit.
    bool load(unsigned at, const std::vector<std::uint32_t>& words);
    bool load_y(unsigned at, const std::vector<std::uint32_t>& words);

    // Each of these runs it until it has done what there is to do: until it asks whether there is
    // a command, and there is none.
    void start();
    void command(std::vector<std::uint32_t> words);
    std::array<SoundFrame, 2> frame();  // the next one of each output
    // A frame for an input waits there until the program reads it. The input's clock tells the
    // program when it may; where nothing waits it reads silence.
    void give(unsigned input, SoundFrame frame);
    void tick(unsigned input);
    std::size_t waiting(unsigned input) const { return in_[input].size() / 2; }

    // Why it does not go on; empty: it does.
    const std::string& trouble() const { return trouble_; }
    std::int32_t value(unsigned n) const;
    std::int32_t x(unsigned at) const { return x_.at(at); }
    std::int32_t y(unsigned at) const { return y_.at(at); }

    // An accumulator: 24 bits, 24 more behind the point, and what goes over at the top.
    using Wide = std::int64_t;
    // The state that every step changes; go_on() has it in variables of its own.
    struct Quick {
        std::array<Wide, 2> wide{};  // the two accumulators
        Wide sum = 0;                // the multiplier's own one
        // What the multiplier gives is in its accumulator after the next instruction.
        Wide late = 0;
        unsigned late_to = 0;       // 1 or 2, 0: nowhere
        std::int32_t x = 0, y = 0;  // r02 and r03
        std::int32_t flags = 0;     // r66
        unsigned pc = 0;
    };
    const Quick& quick() const { return quick_; }
    // What a program that begins with these two halfwords does first is known.
    static bool knows(std::uint16_t first, std::uint16_t second);

private:
    friend class MixerTranslator;
    friend class MixerWriter;
    enum class Kind : std::uint8_t {
        Unknown,
        Nothing,
        Multiply,
        SumOn,
        Arithmetic,
        Move,
        MoveWide,
        SetPair,
        LoadBoth,
        Change,
        Jump,
        Only,
        Return,
        Branch,
        BranchLate,
        Repeat,
        Filter
    };
    // What an operand is: where a word comes from, or where it goes.
    enum class Place : std::uint8_t {
        Constant,
        X,
        Y,
        Register,
        Pointers,
        AtXPointer,
        AtYPointer,
        AtX,
        AtY,
        Accumulator,
        Low,
        Middle,
        Top,
        Flags,
        Port,
        Command,
        Nowhere,
        Unknown
    };
    struct Step {  // an instruction, taken apart
        Kind kind = Kind::Unknown;
        bool ends = false;      // some block that is repeated
        std::uint8_t what = 0;  // the multiplier or the ALU does
        Place from = Place::Constant, into = Place::Nowhere;
        std::uint8_t
            a = 0,
            b = 0;  // registers: into, from; or what the ALU works with; or a condition and what is done besides
        std::uint8_t side = 0;      // what goes on between x memory and r02
        std::uint8_t x = 0, y = 0;  // accesses beside the work: pointer << 3 | how it goes on
        std::uint16_t to = 0;
        std::int32_t value = 0;
    };
    struct Walk;

    static Place place_of(unsigned r);
    static Step taken_apart(const std::vector<std::uint16_t>& code, unsigned at);
    void take_apart();
    void go(bool interrupt);
    bool go_on(bool interrupt, unsigned most);
    void interrupt(unsigned number);
    void pointer_changed(unsigned a_register);
    unsigned access(unsigned pointer_and_how);
    std::int32_t sample(unsigned input);
    std::int32_t command_word(bool first);
    void filter(const Step& s, unsigned times);
    void stop(const std::string& why);

    std::vector<std::uint16_t> code_;
    std::vector<Step> steps_;
    std::vector<std::int32_t> x_, y_;
    std::array<std::int32_t, 0x80> r_{};                 // but for those in quick_
    std::array<std::array<std::int32_t, 8>, 4> goes_{};  // how far each pointer goes, each way it can
    std::array<std::int32_t, 4> ring_{};                 // and in what part of an address it goes round
    Quick quick_;
    unsigned block_ = 0, block_end_ = 0, block_left_ = 0;
    std::vector<std::uint32_t> command_;
    std::size_t command_at_ = 0;
    std::array<std::deque<std::int16_t>, 2> in_;
    std::vector<std::int32_t> out_;
    std::string trouble_;

    unsigned left_ = 0;  // instructions until it has to wait
    bool translated_ = translated_by_default;
    std::unique_ptr<MixerTranslator> translator_;
    struct Host {  // for translated code
        const std::uint8_t* go = nullptr;
        std::uint8_t* link = nullptr;
        std::int32_t *x = nullptr, *y = nullptr;
        std::uint32_t interrupt = 0;
    } host_;
};

}  // namespace vitaemu
