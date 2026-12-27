#include "hw/cmep/bigmac.h"

#include <algorithm>

#include <cstdio>

namespace vitaemu {

namespace {

constexpr std::uint32_t kStatusRefused = 2;  // any non-zero value fails the guest's check
constexpr std::uint32_t kReadError = 0x10000, kWriteError = 0x20000, kTagError = 0x80000;  // with the one above
constexpr std::uint32_t kDone = 1, kFailed = 2;                                            // of the interrupt word

// Function word fields (docs/hardware/bigmac.md).
constexpr std::uint32_t kFn = 0x7, kMode = 0x38, kDes = 0x40, kExternalKey = 0x80, kKeySize = 0x300, kChunk = 0xC00;
constexpr std::uint32_t kChunkFirst = 0x400, kChunkMiddle = 0xC00;
constexpr std::uint32_t kInterrupts = 0x1000, kDmaBits = 0x03000000, kToSlot = 0x10000000;
constexpr std::uint32_t kNotModelled = 0xE0FFC000;  // bits 14-23 and 29-31
constexpr std::uint32_t kDerive = 0x10000001;       // the only one with a key size of 0 that is seen (STANDINS 16)

constexpr std::uint32_t kLength = 0x00FFFFFF;  // above it, how addresses go on
constexpr Addr kEnd = 0xFFFFFFFF, kTagSize = 0x20;
constexpr unsigned kLongestChain = 65536;

// Of the word about a bus error: who asked (the Cmep's group), a write or a read, and that nothing is there.
constexpr std::uint32_t kMaster = 22u << 16, kWrite = 1u << 8, kRead = 2u << 8, kNothing = 1;

std::string hex32(std::uint32_t v) {
    char text[16];
    std::snprintf(text, sizeof text, "0x%08x", v);
    return text;
}

// The hash that the mode bits of a function word name.
HashKind hash_kind(std::uint32_t mode) {
    if (mode & 0x10)
        return HashKind::Sha256;
    return mode & 0x08 ? HashKind::Sha224 : HashKind::Sha1;
}

}  // namespace

Bigmac::Bigmac(Bus& bus, Keyring& keyring, Diagnostics& diag, Random& random, EventSink events)
    : bus_(bus), keyring_(keyring), diag_(diag), random_(random), events_(std::move(events)) {}

void Bigmac::reset() {
    for (Chan& ch : channels_)
        ch = Chan{};
    last_.fill(0);
    error_at_ = 0;
    error_ = 0;
}

std::uint32_t Bigmac::read(Addr offset, unsigned size) {
    if (size != 4 || (offset & 3))
        throw UnmappedOffset(name(), offset);
    if (offset < 0x100) {
        const Chan& ch = channels_[offset / 0x80];
        switch (offset & 0x7F) {
        case 0x00: return ch.tag.src;
        case 0x04: return ch.tag.dst;
        case 0x08: return ch.tag.length;
        case 0x0C: return ch.tag.func;
        case 0x10: return ch.tag.keyslot;
        case 0x14: return ch.tag.iv;
        case 0x18: return ch.tag.block;
        case 0x1C:
        case 0x20: return 0;
        case 0x24: return ch.status;
        case 0x28: return ch.interrupt;
        case 0x2C: return ch.coherency;
        case 0x34: return ch.fill;
        case 0x3C: return rd32(random_.bytes(4), 0);
        case 0x40: return ch.failed.src;
        case 0x44: return ch.failed.dst;
        case 0x48: return ch.failed.length;
        case 0x4C: return ch.current;
        default: throw UnmappedOffset(name(), offset);
        }
    }
    if (offset == 0x104 || offset == 0x108)
        return 0;  // busy and disabled channels: operations finish at once
    if (offset == 0x118)
        return error_at_;
    if (offset == 0x11C)
        return error_;
    if ((offset >= 0x200 && offset < 0x240) || (offset >= 0x280 && offset < 0x2C0))
        return 0;  // key registers are write-only
    throw UnmappedOffset(name(), offset);
}

void Bigmac::write(Addr offset, unsigned size, std::uint32_t value) {
    if (size != 4 || (offset & 3))
        throw UnmappedOffset(name(), offset);
    if (offset < 0x100) {
        Chan& ch = channels_[offset / 0x80];
        switch (offset & 0x7F) {
        case 0x00: ch.tag.src = value; return;
        case 0x04: ch.tag.dst = value; return;
        case 0x08: ch.tag.length = value; return;
        case 0x0C: ch.tag.func = value; return;
        case 0x10: ch.tag.keyslot = value; return;
        case 0x14: ch.tag.iv = value; return;
        case 0x18: ch.tag.block = value; return;
        case 0x1C:
            ch.status = 0;
            if (value & 1)
                run(ch, ch.tag);
            return;
        case 0x20:
            ch.status = 0;
            if (value)
                chain(ch, value);
            return;
        case 0x28: ch.interrupt &= ~value; return;
        case 0x2C: ch.coherency = value; return;
        case 0x34: ch.fill = value; return;
        default: throw UnmappedOffset(name(), offset);
        }
    }
    if (offset == 0x104) {
        // A bit for each channel, before and after secure_kernel uses them: what a write
        // does is not known, and it does nothing here (docs/STANDINS.md, 75).
        if (value > 3) {
            diag_.stop("unknown bigmac setting",
                       "+0x104 written with " + hex32(value) + ": it has a bit for each of two channels");
        }
        return;
    }
    if (offset == 0x11C) {
        error_ &= value;
        return;
    }
    for (unsigned c = 0; c < 2; c++) {
        const Addr base = 0x200 + 0x80 * c;
        if (offset >= base && offset < base + 0x40) {
            for (unsigned i = 0; i < 4; i++)
                channels_[c].external_key[offset - base + i] = static_cast<std::uint8_t>(value >> (8 * i));
            return;
        }
    }
    throw UnmappedOffset(name(), offset);
}

bool Bigmac::refuse(Chan& ch, const Tag& tag, const std::string& why) {
    ch.status = kStatusRefused;
    // Shown to the user: the rules that refuse are this project's reading, so a wrong
    // one must not send the guest down its failure path unseen.
    const std::string text = why + " (function " + hex32(tag.func) + ", key slot " + hex32(tag.keyslot) + ")";
    if (events_) {
        events_("bigmac refused", text);
    } else {
        diag_.event(Channel::Event, "bigmac refused: " + text);
    }
    return false;
}

bool Bigmac::unknown(Chan& ch, const Tag& tag, const char* what) {
    ch.status = kStatusRefused;
    diag_.stop("unknown bigmac function", "function " + hex32(tag.func) + " on channel " +
                                              std::to_string(&ch - channels_.data()) +
                                              (what ? std::string(": ") + what : std::string()));
    return false;
}

// What the bus did not take. Where nothing at all is that is an error the guest can see; anything else is what this
// model lacks.
bool Bigmac::lost(Chan& ch, const Tag& tag, Addr addr, std::size_t size, bool write, std::uint32_t how) {
    const std::string text = std::string(write ? "write of " : "read of ") + std::to_string(size) + " bytes at " +
                             hex32(addr) + ", function " + hex32(tag.func);
    const std::optional<Addr> hole = reports_ ? bus_.hole(addr, size) : std::nullopt;
    if (!hole) {
        ch.status = kStatusRefused;
        diag_.stop("bigmac bus error", text);
        return false;
    }
    if (!error_) {
        error_at_ = *hole;
        error_ = kMaster | (write ? kWrite : kRead) | kNothing;
    }
    ch.status = kStatusRefused | how;
    ch.failed = tag;
    ch.interrupt |= kFailed;
    diag_.event(Channel::Event, "bus error: bigmac, " + text);
    return false;
}

bool Bigmac::fetch(Chan& ch, const Tag& tag, Addr addr, std::size_t size, Bytes& out) {
    out.assign(size, 0);
    return bus_.read_block(addr, out) || lost(ch, tag, addr, size, false, kReadError);
}

bool Bigmac::store(Chan& ch, const Tag& tag, Addr addr, ByteSpan data) {
    if (bus_.write_block(addr, data))
        return true;
    // Not plain memory: write through the bus a word at a time, so a device destination -- the
    // DMAC5 keyring that set_ind_key copies the derived card key into -- receives it.
    if (addr % 4 == 0 && data.size() % 4 == 0 && bus_.maps(addr, data.size())) {
        bool ok = true;
        for (std::size_t i = 0; ok && i < data.size(); i += 4)
            ok = bus_.write(addr + static_cast<Addr>(i), 4, rd32(data, i));
        if (ok)
            return true;
    }
    return lost(ch, tag, addr, data.size(), true, kWriteError);
}

bool Bigmac::key_for(Chan& ch, const Tag& tag, std::uint32_t needed_flag, std::size_t bytes, Bytes& key,
                     std::uint32_t& key_flags) {
    if (tag.func & kExternalKey) {
        const ByteSpan external = ByteSpan(ch.external_key).first(bytes);
        key.assign(external.begin(), external.end());
        key_flags = 0;
        return true;
    }
    if (tag.keyslot >= Keyring::kSlots)
        return refuse(ch, tag, "no such key slot");
    key_flags = keyring_.flags(tag.keyslot);
    if (!(key_flags & keyflag::exists))
        return refuse(ch, tag, "no such key slot");
    if (!(key_flags & keyflag::has_value))
        return refuse(ch, tag, "the key slot is empty");
    if (!(key_flags & needed_flag))
        return refuse(ch, tag, "the key slot does not allow this operation");
    const ByteSpan value = keyring_.value(tag.keyslot).first(bytes);
    key.assign(value.begin(), value.end());
    return true;
}

bool Bigmac::deliver(Chan& ch, const Tag& tag, std::uint32_t key_flags, ByteSpan result) {
    const bool from_master = key_flags & keyflag::master;
    if (!(tag.func & kToSlot)) {
        if (from_master && !(key_flags & keyflag::master_to_memory))
            return refuse(ch, tag, "a master key's output cannot go to memory");
        return store(ch, tag, tag.dst, result);
    }
    const std::uint32_t slot = tag.dst;
    const std::uint32_t dst_flags = slot < Keyring::kSlots ? keyring_.flags(slot) : 0;
    if (!(dst_flags & keyflag::exists))
        return refuse(ch, tag, "no such destination slot");
    if (dst_flags & keyflag::master)
        return refuse(ch, tag, "the destination slot is a master slot");
    if (!(dst_flags & keyflag::bigmac_write))
        return refuse(ch, tag, "the destination slot cannot be written by Bigmac");
    if (from_master && !(key_flags & dst_flags & keyflag::groups))
        return refuse(ch, tag, "the destination slot is not in the master key's group");
    // A slot that belongs to a group (a slave) takes values only from that group's master.
    if (!from_master && (dst_flags & keyflag::groups))
        return refuse(ch, tag, "only its group's master key may write the destination slot");
    if (result.size() > Keyring::kSlotSize)
        return refuse(ch, tag, "the result does not fit a slot");
    if (!keyring_.store(slot, result, keyflag::bigmac_write))
        return refuse(ch, tag, "the destination slot cannot be written by Bigmac");
    return true;
}

// Tags in memory, one behind another, until one fails.
void Bigmac::chain(Chan& ch, Addr first) {
    unsigned tags = 0;
    for (Addr at = first; at != kEnd; tags++) {
        ch.current = at;
        Tag tag;
        if (tags == kLongestChain) {
            unknown(ch, tag, "a chain that does not end");
            return;
        }
        Bytes raw(kTagSize);
        const Addr place = at & ~(kTagSize - 1);
        if (!bus_.read_block(place, raw)) {
            lost(ch, tag, place, kTagSize, false, kTagError);
            return;
        }
        tag = Tag{rd32(raw, 0),  rd32(raw, 4),  rd32(raw, 8),  rd32(raw, 12),
                  rd32(raw, 16), rd32(raw, 20), rd32(raw, 24), rd32(raw, 28)};
        if (!run(ch, tag))
            return;
        at = tag.next;
    }
}

bool Bigmac::run(Chan& ch, const Tag& tag) {
    const std::uint32_t fn = tag.func & kFn;
    if (tag.length & ~kLength)
        return unknown(ch, tag, "addresses that wrap are not modelled");
    if ((tag.func & kNotModelled) || fn > 4 ||
        (fn != 3 && (tag.func & kDes)))  // a hash does not look at the bit for DES
        return unknown(ch, tag);
    const bool good = [&] {
        switch (fn) {
        case 0:
        case 4: return plain(ch, tag);
        case 3: return hash(ch, tag);
        default: return cipher(ch, tag);
        }
    }();
    if (good && (tag.func & kInterrupts))
        ch.interrupt |= kDone;
    return good;
}

// Copy, fill and random numbers: no key. Of these only random numbers are known to go into a slot.
bool Bigmac::plain(Chan& ch, const Tag& tag) {
    const std::uint32_t fn = tag.func & kFn;
    const std::uint32_t mode = tag.func & kMode;
    const bool fills = fn == 4 && mode == 0x08;
    if ((mode && !fills) || (tag.func & kChunk) || ((tag.func & kToSlot) && (fn == 0 || fills)))
        return unknown(ch, tag);
    Bytes data;
    if (fn == 0) {
        if (!fetch(ch, tag, tag.src, tag.length, data))
            return false;
    } else if (fills) {
        data.assign(tag.length, static_cast<std::uint8_t>(ch.fill));
    } else {
        data = random_.bytes(tag.length);
    }
    return deliver(ch, tag, 0, data);
}

bool Bigmac::cipher(Chan& ch, const Tag& tag) {
    static constexpr std::size_t kSizes[] = {16, 16, 24, 32};
    const std::uint32_t f = tag.func;
    const std::uint32_t mode = f & kMode;
    const unsigned size_index = (f & kKeySize) >> 8;
    const bool encrypt = (f & kFn) == 1;
    const bool to_slot = f & kToSlot;
    const bool chained = mode == 0x08;
    const bool counts = mode == 0x20;
    if ((mode && !chained && !counts) || (f & (kChunk | kDmaBits)) || (!size_index && f != kDerive))
        return unknown(ch, tag);
    // Into a slot whole words go, to memory whole blocks.
    const std::uint32_t length = to_slot ? (tag.length + 3) & ~3u : tag.length;
    const std::uint32_t part = length % 16;
    if (!length || (part && !to_slot))
        return refuse(ch, tag, "length is not whole blocks");
    if (part && chained)
        return unknown(ch, tag, "a chained block that is not whole");
    if (!size_index && length != 16)
        return refuse(ch, tag, "a derivation seed is 16 bytes");
    Bytes key;
    Bytes data;
    Bytes chain;
    Bytes out;
    std::uint32_t key_flags = 0;
    if (!key_for(ch, tag, encrypt ? keyflag::encrypt : keyflag::decrypt, kSizes[size_index], key, key_flags) ||
        !fetch(ch, tag, tag.src, length, data) || (mode && !fetch(ch, tag, tag.iv, 16, chain)))
        return false;
    if (counts) {
        // The counter is kept least significant byte first (the loader reverses its
        // big-endian counter before the call and again after it), and the device
        // leaves it advanced by the blocks done.
        std::ranges::reverse(chain);
        out = aes_ctr_crypt(key, chain, data);
        std::uint64_t carry = (length + 15) / 16;
        for (std::size_t i = 16; i-- > 0; carry >>= 8)
            chain[i] = static_cast<std::uint8_t>(carry += chain[i]);
        std::ranges::reverse(chain);
    } else if (chained) {
        out = encrypt ? aes_cbc_encrypt(key, chain, data) : aes_cbc_decrypt(key, chain, data);
        const Bytes& ciphertext = encrypt ? out : data;
        chain.assign(ciphertext.end() - 16, ciphertext.end());
    } else {
        const auto blocks = [&](ByteSpan in) { return encrypt ? aes_ecb_encrypt(key, in) : aes_ecb_decrypt(key, in); };
        out = blocks(ByteSpan(data).first(length - part));
        if (part) {
            // What is missing of a block is still there from the one before.
            Bytes block = out.empty() ? Bytes(last_.begin(), last_.end()) : Bytes(out.end() - 16, out.end());
            std::copy(data.end() - part, data.end(), block.begin());
            const Bytes made = blocks(block);
            out.insert(out.end(), made.begin(), made.end());
        }
    }
    const std::size_t end = out.size() % 16 ? out.size() % 16 : 16;
    std::copy(out.end() - static_cast<std::ptrdiff_t>(end), out.end(), last_.begin());
    if (!deliver(ch, tag, key_flags, out))
        return false;
    // The device leaves the chaining value in the IV buffer (the loader copies every
    // constant IV to a scratch buffer before a call). Not when the result went into
    // a slot: the chaining value would be part of what the slot now holds.
    return !mode || to_slot || store(ch, tag, tag.iv, chain);
}

// Between two pieces the last block of the chain is in memory.
bool Bigmac::cmac(Chan& ch, const Tag& tag) {
    static constexpr std::size_t kSizes[] = {0, 16, 24, 32};
    const std::uint32_t chunk = tag.func & kChunk;
    const unsigned size_index = (tag.func & kKeySize) >> 8;
    const bool begins = !chunk || chunk == kChunkFirst;
    const bool goes_on = chunk == kChunkFirst || chunk == kChunkMiddle;
    if (!size_index)
        return unknown(ch, tag, "a key of 64 bits");
    if (goes_on && (!tag.length || tag.length % 16))
        return unknown(ch, tag, "a piece that is not whole blocks");
    Bytes key;
    Bytes data;
    Bytes chain(16);
    std::uint32_t key_flags = 0;
    if (!key_for(ch, tag, keyflag::cmac, kSizes[size_index], key, key_flags) ||
        !fetch(ch, tag, tag.src, tag.length, data) || (!begins && !fetch(ch, tag, tag.iv, 16, chain)))
        return false;
    const Bytes made = goes_on ? aes_cbc_encrypt(key, chain, data) : aes_cmac_end(key, chain, data);
    std::copy(made.end() - 16, made.end(), last_.begin());
    return goes_on ? store(ch, tag, tag.iv, last_) : deliver(ch, tag, key_flags, made);
}

// Between two pieces the state of the hash is in memory: eight words and the length.
bool Bigmac::hash(Chan& ch, const Tag& tag) {
    const std::uint32_t mode = tag.func & kMode;
    const std::uint32_t chunk = tag.func & kChunk;
    if (tag.func & kDmaBits)
        return unknown(ch, tag);
    if (mode == 0x38)
        return cmac(ch, tag);
    if (mode == 0x18)
        return unknown(ch, tag);
    const HashKind kind = hash_kind(mode);
    const bool keyed = mode & 0x20;
    const bool begins = !chunk || chunk == kChunkFirst;
    const bool goes_on = chunk == kChunkFirst || chunk == kChunkMiddle;
    if (goes_on && (!tag.length || tag.length % 64))
        return unknown(ch, tag, "a piece that is not whole blocks");
    Bytes key;
    Bytes data;
    Bytes kept;
    std::uint32_t key_flags = 0;
    if ((keyed && !key_for(ch, tag, keyflag::hmac, (tag.func & kExternalKey) ? 64 : 32, key, key_flags)) ||
        !fetch(ch, tag, tag.src, tag.length, data) || (!begins && !fetch(ch, tag, tag.iv, 40, kept)))
        return false;
    HashState state = [&] {
        if (!begins)
            return hash_from(kept);
        return keyed ? hmac_begin(kind, key) : hash_begin(kind);
    }();
    if (state.bytes % 64)
        return unknown(ch, tag, "a hash goes on from the middle of a block");
    if (goes_on) {
        hash_blocks(kind, state, data);
        return store(ch, tag, tag.iv, hash_kept(state));
    }
    Bytes digest = keyed ? hmac_end(kind, state, key, data) : hash_end(kind, state, data);
    if (!keyed && !chunk && !tag.length)
        digest.assign(digest.size(), 0);  // the hardware's answer for a hash of nothing
    return deliver(ch, tag, key_flags, digest);
}

}  // namespace vitaemu
