#include "hw/gpu/pds.h"

#include <algorithm>

#include "common/numbers.h"

namespace vitaemu {

namespace {
// The instructions' groups
enum Group : std::uint8_t {
    kMove = 0x00,
    kMoveAdded = 0x05,
    kAdd = 0x08,
    kMultiply = 0x0C,
    kIsNothing = 0x10,
    kBranch = 0x12,
    kHalt = 0x15,
    kAnd = 0x19,
    kXor = 0x1A,
    kShiftLeft = 0x1E,
};
// Where a move sends its words
enum Unit : std::uint8_t { kIterate = 2, kLoad = 3, kTexture = 4, kShader = 5, kRegister = 6 };

constexpr unsigned kRows = 24;       // of data at most: behind them are places for what a program works out
constexpr unsigned kPlaces = 64;     // in each of the two banks, which have the first and the second half of each row
constexpr unsigned kLast = 3;        // instead of a predicate: if this is the last vertex of those that go on together
constexpr unsigned kAlways = 7;      // instead of a predicate
constexpr unsigned kLongest = 1000;  // instructions of one run

// Thrown where a word has to be known that is open.
class PdsOpen : public GpuUnknown {
public:
    PdsOpen() : GpuUnknown("a PDS program that goes by the number of a vertex") {}
};

// What a program is started with
struct PdsStart {
    std::optional<std::array<PdsWord, 2>> numbers;
    bool vertex = false;  // they are those of one
};

class PdsCore {
public:
    PdsCore(std::span<const std::uint32_t> data, const PdsStart& start) : start_(start) {
        for (unsigned n = 0; n < data.size(); n++)
            put(n / 2 % 2, n / 4 * 2 + n % 2, PdsWord(data[n]));
    }

    std::uint32_t next() { return next_++; }
    bool step(std::uint32_t code);  // false: the program has ended
    PdsProgram take() { return std::move(out_); }

private:
    [[noreturn]] void unknown() const { throw GpuUnknown("PDS instruction " + hex_number(code_)); }
    std::uint32_t field(unsigned top, unsigned bottom) const { return code_ >> bottom & ((2u << (top - bottom)) - 1); }
    bool bit(unsigned n) const { return code_ >> n & 1; }
    void none_of(std::uint32_t bits) const {  // which nothing is known of
        if (code_ & bits)
            unknown();
    }

    const PdsWord& number(std::uint32_t n) const {
        if (!start_.numbers || n >= start_.numbers->size())
            unknown();
        return (*start_.numbers)[n];
    }
    const PdsWord& get(unsigned bank, std::uint32_t n) const {
        if (!(written_[bank] >> n & 1))
            throw GpuUnknown("a PDS program that reads what it has not");
        return banks_[bank][n];
    }
    void put(unsigned bank, std::uint32_t n, const PdsWord& word) {
        banks_[bank][n] = word;
        written_[bank] |= std::uint64_t{1} << n;
    }

    // The operands of what computes
    const PdsWord& first() const { return bit(23) ? number(field(22, 17)) : get(0, field(22, 17)); }
    const PdsWord& second() const { return get(1, field(14, 9)); }
    void result(const PdsWord& word) { put(field(6, 6), field(5, 0), word); }

    // A move has two words of each bank at hand, or a number in the place of two, and four fields choose among them
    const PdsWord& at_hand(std::uint32_t which) const {
        const unsigned bank = which >> 1;
        const std::uint32_t pair = bank ? field(17, 12) : field(23, 18);
        if (pair < kPlaces / 2)
            return get(bank, 2 * pair + (which & 1));
        if (which & 1)
            unknown();
        return number(pair - kPlaces / 2);
    }
    const PdsWord& moved(unsigned n) const { return at_hand(field(11 - 2 * n, 10 - 2 * n)); }
    void move();
    void load(const PdsWord& at);
    void texture();

    PdsStart start_;
    std::array<std::array<PdsWord, kPlaces>, 2> banks_{};
    std::array<std::uint64_t, 2> written_{};  // which of them have something, a bit each
    bool predicate_ = false;
    std::uint32_t code_ = 0, next_ = 0;
    PdsProgram out_;
};

void PdsCore::load(const PdsWord& at) {
    const std::uint32_t how = moved(1).known();
    if (how >> 16)
        throw GpuUnknown("a PDS load of " + hex_number(how));
    out_.loads.push_back({at, (how & 0xFF) + 1, how >> 8});
}

void PdsCore::texture() {
    PdsInput* const input = out_.inputs.empty() ? nullptr : &out_.inputs.back();
    if (!input || input->textured)
        throw GpuUnknown("a texture that is read without a place");
    none_of(0x780);
    input->textured = true;
    input->format = field(5, 4);
    input->partial = bit(6);
    for (std::uint32_t n = 0; n < input->texture.size(); n++)
        input->texture[n] = at_hand(bit(11) ? n ^ 2 : n).known();  // or the second pair first
}

void PdsCore::move() {
    switch (field(3, 0)) {
    case kIterate:
        // Only the first word counts; the fields that would choose the others say how it is wanted
        out_.inputs.push_back({moved(0).known(), field(5, 4) + 1, field(7, 6) + 1});
        break;
    case kLoad: load(moved(0)); break;
    case kTexture: texture(); break;
    case kShader:
        out_.shader = moved(0).known();
        out_.has_shader = true;
        break;
    case kRegister: {
        const std::uint32_t to = moved(1).known();
        if (to & ~0xFF00u)
            throw GpuUnknown("a PDS move to " + hex_number(to));
        out_.given.push_back({moved(0), to >> 8});
        break;
    }
    default: unknown();
    }
}

bool PdsCore::step(std::uint32_t code) {
    code_ = code;
    // Every vertex is the last one here: the renderer decides which go on together
    const std::uint32_t when = field(26, 24);
    if (when && when != kAlways && !(when == kLast && start_.vertex))
        unknown();
    if (!when && !predicate_)
        return true;
    switch (field(31, 27)) {
    case kMove: move(); break;
    case kMoveAdded:  // the third word to the first; the library names it as the fourth too
        if (field(3, 0) != kLoad || field(7, 6) != field(5, 4))
            unknown();
        load(moved(0) + moved(2));
        break;
    case kAdd:
        none_of(0x0001'8180);
        result(first() + second());
        break;
    case kMultiply:  // half of the first by the lower half of the second
        none_of(0x0000'8180);
        result(first().half(bit(16)) * second().half(false).known());
        break;
    case kIsNothing: predicate_ = !(bit(8) ? get(1, field(15, 10)) : first()).known(); break;
    case kBranch: next_ = field(15, 0); break;
    case kHalt: return false;
    case kAnd:
        none_of(0x0001'8180);
        result(PdsWord(first().known() & second().known()));
        break;
    case kXor:
        none_of(0x0001'8180);
        result(PdsWord(first().known() ^ second().known()));
        break;
    case kShiftLeft:
        none_of(0x00C0'E080);
        result(get(0, field(21, 16)) * (1u << field(12, 8)));
        break;
    default: unknown();
    }
    return true;
}

PdsProgram run(std::span<const std::uint32_t> data, const std::function<std::uint32_t(std::uint32_t n)>& code,
               const PdsStart& start) {
    PdsCore core(data, start);
    for (unsigned done = 0; done < kLongest; done++) {
        if (!core.step(code(core.next())))
            return core.take();
    }
    throw GpuUnknown("a PDS program that does not end");
}

using Data = std::array<std::uint32_t, std::size_t{4} * kRows>;
std::span<std::uint32_t> part(Data& data, unsigned rows) {
    if (rows > kRows)
        throw GpuUnknown("a PDS program with too much data");
    return std::span(data).first(std::size_t{4} * rows);
}

PdsProgram run(GpuView& memory, std::uint32_t at, unsigned rows, const PdsStart& start) {
    Data data{};
    const auto used = part(data, rows);
    asking(kAsksConstants, [&] { memory.read(at, used.data(), used.size_bytes()); });
    const auto code = at + static_cast<std::uint32_t>(used.size_bytes());
    return run(
        used, [&](std::uint32_t n) { return asking(kAsksPrograms, [&] { return memory.word(code + 4 * n); }); }, start);
}

std::array<PdsWord, 2> known_words(const PdsNumbers& numbers) { return {PdsWord(numbers[0]), PdsWord(numbers[1])}; }
}  // namespace

PdsWord PdsWord::number(unsigned which) {
    PdsWord out;
    out.times_[std::size_t{2} * which] = 1;
    out.times_[std::size_t{2} * which + 1] = 0x1'0000;
    return out;
}

std::uint32_t PdsWord::known() const {
    if (times_ != std::array<std::uint32_t, 4>{})
        throw PdsOpen();
    return constant_;
}

PdsWord PdsWord::half(bool upper) const {
    for (unsigned which = 0; which < times_.size() / 2; which++) {
        if (*this == number(which)) {
            PdsWord out;
            out.times_[std::size_t{2} * which + (upper ? 1 : 0)] = 1;
            return out;
        }
    }
    return PdsWord(known() >> (upper ? 16 : 0) & 0xFFFF);
}

PdsWord PdsWord::operator+(const PdsWord& other) const {
    PdsWord out(constant_ + other.constant_);
    std::ranges::transform(times_, other.times_, out.times_.begin(), std::plus{});
    return out;
}

PdsWord PdsWord::operator*(std::uint32_t by) const {
    PdsWord out(constant_ * by);
    std::ranges::transform(times_, out.times_.begin(), [by](std::uint32_t n) { return n * by; });
    return out;
}

PdsProgram run_pds(GpuView& memory, std::uint32_t at, unsigned rows) { return run(memory, at, rows, {}); }

PdsProgram run_pds_for_vertex(GpuView& memory, std::uint32_t at, unsigned rows, const PdsNumbers& numbers) {
    return run(memory, at, rows, {.numbers = known_words(numbers), .vertex = true});
}

std::optional<PdsProgram> run_pds_for_vertices(GpuView& memory, std::uint32_t at, unsigned rows) {
    try {
        return run(memory, at, rows, {.numbers = {{PdsWord::number(0), PdsWord::number(1)}}, .vertex = true});
    } catch (const PdsOpen&) {
        return std::nullopt;
    }
}

PdsProgram run_pds_for_event(const std::function<std::uint32_t(std::uint32_t at)>& word, std::uint32_t at,
                             unsigned rows, const PdsNumbers& events) {
    Data data{};
    const auto used = part(data, rows);
    for (std::uint32_t n = 0; n < used.size(); n++)
        used[n] = word(at + 4 * n);
    return run(used, [&](std::uint32_t n) { return word(at + 16 * rows + 4 * n); }, {.numbers = known_words(events)});
}

}  // namespace vitaemu
