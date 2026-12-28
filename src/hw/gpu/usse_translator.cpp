#include "hw/gpu/usse_translator.h"

#include <algorithm>
#include <cstddef>
#include <mutex>
#include <new>
#include <set>

#include "hw/gpu/eight_code.h"
#include "hw/gpu/lanes.h"
#include "hw/gpu/usse_recorder.h"

namespace vitaemu {

const UsseTranslation* UsseRuns::again(const UsseProgram& program) {
    if (const UsseTranslation* const made = made_.load(std::memory_order_acquire))
        return made;
    if (runs_.load(std::memory_order_relaxed) > patience_ || runs_.fetch_add(1, std::memory_order_relaxed) != patience_)
        return nullptr;
    kept_ = UsseTranslator::translate(program);
    made_.store(kept_.get(), std::memory_order_release);
    return kept_.get();
}

#if VITAEMU_EIGHTS && !defined(__aarch64__)  // it writes x86-64's instructions
namespace {
// Where all of them put their code: a piece of memory goes when the last program in it does.
class Shelf {
public:
    // write(emitter, memory) may throw OutOfRoom, and is called again then.
    template <class Write>
    std::shared_ptr<const CodeMemory> add(const Write& write) {
        const std::lock_guard lock(mutex_);
        for (const bool fresh : {false, true}) {
            if (fresh || !memory_) {
                memory_ = std::make_shared<const CodeMemory>(kSize);
                next_ = memory_->begin();
            }
            x64::Emitter to(next_, memory_->end());
            try {
                write(to, *memory_);
            } catch (const x64::Emitter::OutOfRoom&) {
                continue;
            }
            made_.programs++;
            made_.bytes += static_cast<std::uint64_t>(to.here() - next_);
            next_ = to.here();
            return memory_;
        }
        return nullptr;
    }
    UsseTranslator::Made made() {
        const std::lock_guard lock(mutex_);
        return made_;
    }

private:
    static constexpr std::size_t kSize = 1 << 20;
    std::mutex mutex_;
    std::shared_ptr<const CodeMemory> memory_;
    std::uint8_t* next_ = nullptr;
    UsseTranslator::Made made_{};
};
Shelf& shelf() {
    static Shelf all;
    return all;
}
}  // namespace

// Notes down the pieces of one program.
class UsseWriter {
public:
    // No piece is longer than `most`, so that what it writes can be kept until its end.
    UsseWriter(const UsseProgram& program, std::uint32_t most)
        : program_(program),
          size_(static_cast<std::uint32_t>(program.direct ? program.steps.size() : program.instructions.size())),
          most_(most) {}
    std::unique_ptr<const UsseTranslation> write();

private:
    using Value = EightCode::Value;
    using Operation = UsseInstruction::Operation;
    static const UsseMachine& measure() {
        static const UsseMachine machine{};
        return machine;
    }
    template <class Member>
    static std::uint32_t place(const Member& member) {
        return static_cast<std::uint32_t>(reinterpret_cast<const std::byte*>(&member) -
                                          reinterpret_cast<const std::byte*>(&measure()));
    }
    bool starts_pair(std::size_t n) const;
    bool has_code(std::size_t n) const;
    void divide(UsseTranslation& out) const;
    std::unique_ptr<EightCode> note(const UsseTranslation::Piece& piece, bool all, bool whole) const;

    const UsseProgram& program_;
    const std::uint32_t size_, most_;  // of its steps, or its instructions
};

bool UsseWriter::starts_pair(std::size_t n) const {
    const auto& i = program_.instructions;
    const auto& e = program_.eights;
    return n + 1 < i.size() && i[n].with_next && !i[n + 1].with_next && (!n || !i[n - 1].with_next) && e[n].kernel &&
           e[n + 1].kernel && e[n].apart && e[n + 1].apart && i[n].when == i[n + 1].when &&
           i[n].unless == i[n + 1].unless && std::ranges::none_of(i, [&](const UsseInstruction& other) {
               return other.operation == Operation::Branch && other.offset == n + 1;
           });
}
bool UsseWriter::has_code(std::size_t n) const {
    if (program_.direct)
        return true;
    if (program_.eights.empty() || !program_.eights[n].kernel)
        return false;
    return !program_.eights[n].apart || starts_pair(n) || (n && starts_pair(n - 1));
}

void UsseWriter::divide(UsseTranslation& out) const {
    std::set<std::uint32_t> starts;  // where others come from elsewhere
    for (const UsseInstruction& op : program_.instructions) {
        if (op.operation == Operation::Branch)
            starts.insert(op.offset);
    }
    std::uint32_t n = 0;
    do {
        std::uint32_t end = std::min(n + 1, size_);
        if (end && has_code(n)) {
            while (end < size_ && has_code(end) && !starts.contains(end) &&
                   (end - n < most_ || (!program_.direct && starts_pair(end - 1))))
                end++;
        }
        out.pieces.push_back({n, end});
        n = end;
    } while (n < size_);
}

// all: for all lanes, or for those that active_ says. whole: nothing comes before it, and nothing after.
std::unique_ptr<EightCode> UsseWriter::note(const UsseTranslation::Piece& piece, bool all, bool whole) const {
    const UsseMachine& machine = measure();
    auto code = std::make_unique<EightCode>(place(machine.spare_), static_cast<unsigned>(machine.spare_.size()));
    const UsseRecorder recorder(*code, program_.sames, place(machine.same_));
    std::vector<std::uint32_t> kept_in_vain;  // registers that are 0 at first and that nobody asks for at the end
    kept_in_vain.reserve(std::min(program_.temporaries, kUsseRegisters) + machine.predicate_.size());
    for (unsigned n = 0; n < std::min(program_.temporaries, kUsseRegisters); n++)
        kept_in_vain.push_back(place(machine.temporary[n]));
    for (const auto& predicate : machine.predicate_)
        kept_in_vain.push_back(place(predicate));
    if (program_.internals) {
        for (const auto& reg : machine.internal_) {
            for (const auto& channel : reg)
                kept_in_vain.push_back(place(channel));
        }
    }
    if (!program_.branches && !piece.first) {
        for (const std::uint32_t at : kept_in_vain)
            code->starts_as(at, code->same(0));
    }

    if (program_.direct) {
        for (std::uint32_t n = piece.first; n < piece.end; n++)
            recorder.add(program_.steps[n], EightCode::kNone);
    } else {
        for (std::uint32_t n = piece.first; n < piece.end; n++) {
            const UsseInstruction& op = program_.instructions[n];
            Value active = all ? EightCode::kNone : code->load(place(machine.active_), true);
            if (op.when >= 0) {
                const Value no = code->make(EightOp::Equal32,
                                            code->there(place(machine.predicate_[static_cast<std::uint8_t>(op.when)])),
                                            code->same(0));
                const Value where = op.unless ? no : code->make(EightOp::Xor, no, code->same(~0u));
                active = all ? where : code->make(EightOp::And, active, where);
            }
            if (starts_pair(n)) {
                recorder.add(program_.eights[n], program_.eights[n + 1], active);
                n++;
            } else {
                recorder.add(program_.eights[n], active);
            }
        }
    }
    if (!program_.branches && piece.end == size_) {
        for (const std::uint32_t at : kept_in_vain) {
            const bool asked = std::ranges::any_of(
                program_.results, [&](const UsseProgram::Result& r) { return !r.same && !r.untouched && r.at == at; });
            if (!asked) {
                code->forget(at);
            } else if (whole && !code->is_put(at)) {
                code->put(at, code->same(0));
            }
        }
    }
    return code;
}

std::unique_ptr<const UsseTranslation> UsseWriter::write() {
    auto out = std::make_unique<UsseTranslation>();
    divide(*out);
    out->whole = out->pieces.size() == 1 && !program_.branches && has_code(0);
    struct Noted {
        std::unique_ptr<EightCode> code;
        const std::uint8_t** at;
    };
    std::vector<Noted> noted;
    for (UsseTranslation::Piece& piece : out->pieces) {
        out->piece_of.resize(piece.first + 1);
        out->piece_of[piece.first] = static_cast<std::uint32_t>(&piece - out->pieces.data());
        if (!has_code(piece.first))
            continue;
        for (const bool some : {false, true}) {
            if (!some || program_.branches)
                noted.push_back({note(piece, !some, out->whole), &piece.code[some]});
        }
    }
    if (noted.empty())
        return program_.branches ? std::move(out) : nullptr;
    out->memory = shelf().add([&](x64::Emitter& to, const CodeMemory& memory) {
        for (const Noted& each : noted)
            *each.at = each.code->write(to, memory.leave());
    });
    return out->memory ? std::move(out) : nullptr;
}

bool UsseTranslator::possible() { return CodeMemory::possible() && eights(); }
std::unique_ptr<const UsseTranslation> UsseTranslator::translate(const UsseProgram& program) {
    if (!possible() || program.eights.empty())
        return nullptr;
    const FlushDenormals flush;  // as when it runs
    for (const std::uint32_t most : {~0u, 48u, 12u}) {
        try {
            return UsseWriter(program, most).write();
        } catch (const EightCode::TooMuch&) {
            continue;  // once more, in shorter pieces
        } catch (const std::bad_alloc&) {
            break;
        }
    }
    return nullptr;
}
UsseTranslator::Made UsseTranslator::made() { return shelf().made(); }
#else
bool UsseTranslator::possible() { return false; }
std::unique_ptr<const UsseTranslation> UsseTranslator::translate(const UsseProgram& /*program*/) { return nullptr; }
UsseTranslator::Made UsseTranslator::made() { return {}; }
#endif

}  // namespace vitaemu
