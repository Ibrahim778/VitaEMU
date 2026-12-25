#include "hw/cmep/bigmac.h"

#include <algorithm>

#include <cstdio>

namespace vitaemu {

namespace {

constexpr std::uint32_t kStatusRefused = 2;  // any non-zero value fails the guest's check

// Function word fields (docs/hardware/bigmac.md).
constexpr std::uint32_t kFn = 0x7, kMode = 0x38, kDes = 0x40, kExternalKey = 0x80, kKeySize = 0x300, kChunk = 0xC00;
constexpr std::uint32_t kChunkFirst = 0x400, kChunkMiddle = 0xC00, kChunkLast = 0x800;
constexpr std::uint32_t kDmaBits = 0x03000000, kToSlot = 0x10000000;
constexpr std::uint32_t kNotModelled = 0xE0FFC000;  // bits 14-23 and 29-31

std::string hex32(std::uint32_t v) {
    char text[16];
    std::snprintf(text, sizeof text, "0x%08x", v);
    return text;
}

Bytes hmac_pad(ByteSpan key, std::uint8_t pad) {
    Bytes block(64, pad);
    const Bytes hashed = key.size() > 64 ? sha256(key) : Bytes(key.begin(), key.end());
    for (std::size_t i = 0; i < hashed.size(); i++)
        block[i] ^= hashed[i];
    return block;
}

}  // namespace

Bigmac::Bigmac(Bus& bus, Keyring& keyring, Diagnostics& diag, Random& random, EventSink events)
    : bus_(bus), keyring_(keyring), diag_(diag), random_(random), events_(std::move(events)) {}

void Bigmac::reset() {
    for (Chan& ch : channels_)
        ch = Chan{};
}

std::uint32_t Bigmac::read(Addr offset, unsigned size) {
    if (size != 4 || (offset & 3))
        throw UnmappedOffset(name(), offset);
    if (offset < 0x100) {
        Chan& ch = channels_[offset / 0x80];
        switch (offset & 0x7F) {
        case 0x00: return ch.src;
        case 0x04: return ch.dst;
        case 0x08: return ch.length;
        case 0x0C: return ch.func;
        case 0x10: return ch.keyslot;
        case 0x14: return ch.iv;
        case 0x18: return ch.next;
        case 0x1C: return 0;
        case 0x20: return 0;  // error status: nothing here ever fails that way
        case 0x24: return ch.status;
        case 0x28: return ch.bus_config;
        case 0x2C: return 0;
        case 0x34: return ch.fill;
        case 0x3C: return rd32(random_.bytes(4), 0);
        default: throw UnmappedOffset(name(), offset);
        }
    }
    if (offset == 0x104 || offset == 0x108 || offset == 0x118 || offset == 0x11C)
        return 0;  // busy and fault words: operations finish at once and never fault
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
        case 0x00: ch.src = value; return;
        case 0x04: ch.dst = value; return;
        case 0x08: ch.length = value; return;
        case 0x0C: ch.func = value; return;
        case 0x10: ch.keyslot = value; return;
        case 0x14: ch.iv = value; return;
        case 0x18: ch.next = value; return;
        case 0x1C:
            if (value & 1)
                run(ch);
            return;
        case 0x28: ch.bus_config = value; return;
        case 0x34: ch.fill = value; return;
        default: throw UnmappedOffset(name(), offset);
        }
    }
    if (offset == 0x104) {
        // A bit for each channel, before and after secure_kernel uses them: what a write
        // does is not known, and it does nothing here (docs/STANDINS.md, 75).
        if (value > 3)
            diag_.stop("unknown bigmac setting", "+0x104 written with " + hex32(value) + ": it has a bit for each of two channels");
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

bool Bigmac::refuse(Chan& ch, const std::string& why) {
    ch.status = kStatusRefused;
    // Shown to the user: the rules that refuse are this project's reading, so a wrong
    // one must not send the guest down its failure path unseen.
    const std::string text = why + " (function " + hex32(ch.func) + ", key slot " + hex32(ch.keyslot) + ")";
    if (events_)
        events_("bigmac refused", text);
    else
        diag_.event(Channel::Event, "bigmac refused: " + text);
    return false;
}

bool Bigmac::unknown(Chan& ch, const char* what) {
    ch.status = kStatusRefused;
    diag_.stop("unknown bigmac function",
               "function " + hex32(ch.func) + " on channel " + std::to_string(&ch - channels_.data()) +
                   (what ? std::string(": ") + what : std::string()));
    return false;
}

// Checks a guest-supplied range before anything is allocated or computed for it.
bool Bigmac::in_ram(Chan& ch, Addr addr, std::uint32_t size, const char* what) {
    std::uint8_t probe[1];
    if (size == 0)
        return true;
    const std::uint64_t last = std::uint64_t{addr} + size - 1;
    if (last <= 0xFFFFFFFFu && bus_.read_block(addr, probe) && bus_.read_block(static_cast<Addr>(last), probe))
        return true;
    ch.status = kStatusRefused;
    diag_.stop("bigmac bus error", std::string(what) + " of " + std::to_string(size) + " bytes at " + hex32(addr) +
                                       " is not all memory, function " + hex32(ch.func));
    return false;
}

bool Bigmac::writable(Chan& ch, Addr addr, std::uint32_t size, const char* what) {
    if (size == 0 || bus_.maps(addr, size))
        return true;
    ch.status = kStatusRefused;
    diag_.stop("bigmac bus error", std::string(what) + " of " + std::to_string(size) + " bytes at " + hex32(addr) +
                                       " is not all memory, function " + hex32(ch.func));
    return false;
}

bool Bigmac::fetch(Chan& ch, Addr addr, std::size_t size, Bytes& out) {
    out.assign(size, 0);
    if (bus_.read_block(addr, out))
        return true;
    ch.status = kStatusRefused;
    diag_.stop("bigmac bus error", "read of " + std::to_string(size) + " bytes at " + hex32(addr) + ", function " +
                                       hex32(ch.func));
    return false;
}

bool Bigmac::store(Chan& ch, Addr addr, ByteSpan data) {
    if (bus_.write_block(addr, data))
        return true;
    // Not plain memory: write through the bus a word at a time, so a device destination -- the
    // DMAC5 keyring that set_ind_key copies the derived card key into -- receives it.
    if (addr % 4 == 0 && data.size() % 4 == 0) {
        bool ok = true;
        for (std::size_t i = 0; ok && i < data.size(); i += 4)
            ok = bus_.write(addr + static_cast<Addr>(i), 4, rd32(data, i));
        if (ok)
            return true;
    }
    ch.status = kStatusRefused;
    diag_.stop("bigmac bus error", "write of " + std::to_string(data.size()) + " bytes at " + hex32(addr) +
                                       ", function " + hex32(ch.func));
    return false;
}

bool Bigmac::key_for(Chan& ch, std::uint32_t needed_flag, std::size_t bytes, Bytes& key, std::uint32_t& key_flags) {
    if (ch.func & kExternalKey) {
        key.assign(ch.external_key.begin(), ch.external_key.begin() + bytes);
        key_flags = 0;
        return true;
    }
    if (ch.keyslot >= Keyring::kSlots)
        return refuse(ch, "no such key slot");
    key_flags = keyring_.flags(ch.keyslot);
    if (!(key_flags & keyflag::exists))
        return refuse(ch, "no such key slot");
    if (!(key_flags & keyflag::has_value))
        return refuse(ch, "the key slot is empty");
    if (!(key_flags & needed_flag))
        return refuse(ch, "the key slot does not allow this operation");
    const ByteSpan value = keyring_.value(ch.keyslot);
    key.assign(value.begin(), value.begin() + bytes);
    return true;
}

bool Bigmac::deliver(Chan& ch, std::uint32_t key_flags, ByteSpan result) {
    const bool from_master = key_flags & keyflag::master;
    if (!(ch.func & kToSlot)) {
        if (from_master && !(key_flags & keyflag::master_to_memory))
            return refuse(ch, "a master key's output cannot go to memory");
        return store(ch, ch.dst, result);
    }
    const std::uint32_t slot = ch.dst;
    const std::uint32_t dst_flags = slot < Keyring::kSlots ? keyring_.flags(slot) : 0;
    if (!(dst_flags & keyflag::exists))
        return refuse(ch, "no such destination slot");
    if (dst_flags & keyflag::master)
        return refuse(ch, "the destination slot is a master slot");
    if (!(dst_flags & keyflag::bigmac_write))
        return refuse(ch, "the destination slot cannot be written by Bigmac");
    if (from_master && !(key_flags & dst_flags & keyflag::groups))
        return refuse(ch, "the destination slot is not in the master key's group");
    // A slot that belongs to a group (a slave) takes values only from that group's master.
    if (!from_master && (dst_flags & keyflag::groups))
        return refuse(ch, "only its group's master key may write the destination slot");
    if (result.size() > Keyring::kSlotSize)
        return refuse(ch, "the result does not fit a slot");
    if (!keyring_.store(slot, result, keyflag::bigmac_write))
        return refuse(ch, "the destination slot cannot be written by Bigmac");
    return true;
}

void Bigmac::run(Chan& ch) {
    const std::uint32_t f = ch.func;
    const std::uint32_t fn = f & kFn, mode = f & kMode, chunk = f & kChunk;
    ch.status = 0;

    if (ch.next != 0) {
        unknown(ch, "descriptor chains are not modelled");
        return;
    }
    if ((f & kNotModelled) || (f & kDes) || fn > 4) {
        unknown(ch);
        return;
    }
    Bytes data, key;
    std::uint32_t key_flags = 0;

    if (fn == 0 || fn == 4) {  // copy, fill, random fill: no key, memory only
        if ((fn == 0 && mode != 0) || (fn == 4 && mode != 0 && mode != 0x08) || chunk || (f & kToSlot)) {
            unknown(ch);
            return;
        }
        // The destination may be a device (the DMAC5 keyring that set_ind_key fills), not only
        // RAM; writable() accepts either, and the whole range, before store() writes any of it.
        if ((fn == 0 && !in_ram(ch, ch.src, ch.length, "source")) || !writable(ch, ch.dst, ch.length, "destination"))
            return;
        if (fn == 0) {
            if (!fetch(ch, ch.src, ch.length, data))
                return;
        } else if (mode == 0x08) {
            data.assign(ch.length, static_cast<std::uint8_t>(ch.fill));
        } else {
            data = random_.bytes(ch.length);
        }
        store(ch, ch.dst, data);
        return;
    }

    if (fn == 1 || fn == 2) {  // AES
        static constexpr std::size_t sizes[] = {16, 16, 24, 32};
        const unsigned size_index = (f & kKeySize) >> 8;
        // Size field 0 is only seen in the slot derivation, 0x10000001 (STANDINS 16).
        const bool derive = size_index == 0;
        const bool ctr = mode == 0x20;
        if ((mode != 0 && mode != 0x08 && !ctr) || chunk || (f & kDmaBits) || (derive && (f != 0x10000001))) {
            unknown(ch);
            return;
        }
        if (ctr && ((f & kToSlot) || size_index != 1)) {
            unknown(ch, "AES-CTR is modelled with a 128-bit key and a memory destination only");
            return;
        }
        if (ch.length == 0 || ch.length % 16) {
            refuse(ch, "length is not whole blocks");
            return;
        }
        if (!key_for(ch, fn == 1 ? keyflag::encrypt : keyflag::decrypt, sizes[size_index], key, key_flags))
            return;
        if (!in_ram(ch, ch.src, ch.length, "source") || (!(f & kToSlot) && !in_ram(ch, ch.dst, ch.length, "destination")))
            return;
        if (!fetch(ch, ch.src, ch.length, data))
            return;
        Bytes out, next_iv;
        if (derive) {
            if (ch.length != 16) {
                refuse(ch, "a derivation seed is 16 bytes");
                return;
            }
            out = bigmac_derive_slot(keyring_.value(ch.keyslot), data);
        } else if (mode == 0) {
            out = fn == 1 ? aes_ecb_encrypt(key, data) : aes_ecb_decrypt(key, data);
        } else if (ctr) {
            // The counter is kept least significant byte first (the loader reverses its
            // big-endian counter before the call and again after it), and the device
            // leaves it advanced by the blocks done.
            Bytes counter;
            if (!fetch(ch, ch.iv, 16, counter))
                return;
            std::reverse(counter.begin(), counter.end());
            out = aes128_ctr(key, counter, data);
            std::uint64_t carry = ch.length / 16;
            for (std::size_t i = 16; i-- > 0 && carry;) {
                carry += counter[i];
                counter[i] = static_cast<std::uint8_t>(carry);
                carry >>= 8;
            }
            std::reverse(counter.begin(), counter.end());
            next_iv = counter;
        } else {
            Bytes iv;
            if (!fetch(ch, ch.iv, 16, iv))
                return;
            out = fn == 1 ? aes_cbc_encrypt(key, iv, data) : aes_cbc_decrypt(key, iv, data);
            const Bytes& ciphertext = fn == 1 ? out : data;
            next_iv.assign(ciphertext.end() - 16, ciphertext.end());
        }
        if (!deliver(ch, key_flags, out))
            return;
        // The device leaves the chaining value in the IV buffer (the loader copies every
        // constant IV to a scratch buffer before a call). Not when the result went into
        // a slot: the chaining value would be part of what the slot now holds.
        if (!next_iv.empty() && !(f & kToSlot))
            store(ch, ch.iv, next_iv);
        return;
    }

    // fn == 3: hashes and MACs
    if (f & kDmaBits) {
        unknown(ch);
        return;
    }
    if (mode == 0x38) {  // AES-CMAC
        const unsigned size_index = (f & kKeySize) >> 8;
        if (size_index == 0 || chunk) {
            unknown(ch);
            return;
        }
        if (size_index == 2) {
            unknown(ch, "AES-CMAC with a 192-bit key is not modelled");
            return;
        }
        static constexpr std::size_t sizes[] = {0, 16, 24, 32};
        if (!key_for(ch, keyflag::cmac, sizes[size_index], key, key_flags) || !in_ram(ch, ch.src, ch.length, "source") ||
            !fetch(ch, ch.src, ch.length, data))
            return;
        deliver(ch, key_flags, aes_cmac(key, data));
        return;
    }
    if (mode != 0x10 && mode != 0x30) {
        unknown(ch);  // SHA-1, SHA-224 and anything else
        return;
    }
    const bool is_hmac = mode == 0x30;
    if (is_hmac && !key_for(ch, keyflag::hmac, (f & kExternalKey) ? 64 : 32, key, key_flags))
        return;
    const bool begins = chunk == 0 || chunk == kChunkFirst, ends = chunk == 0 || chunk == kChunkLast;
    if (!begins && (!ch.hash || ch.hash_is_hmac != is_hmac)) {
        refuse(ch, "a hash continues that was never begun");
        return;
    }
    // A hash in pieces keeps the key it began with, and is judged by that key's rules.
    const std::uint32_t key_select = is_hmac ? ((f & kExternalKey) ? kExternalKey : (ch.keyslot << 8)) : 0;
    if (!begins && key_select != ch.hash_key_select) {
        ch.hash.reset();
        ch.hmac_key.clear();
        refuse(ch, "a hash continues with another key than it began with");
        return;
    }
    if (!in_ram(ch, ch.src, ch.length, "source") || !fetch(ch, ch.src, ch.length, data))
        return;
    if (mode == 0x10 && chunk == 0 && ch.length == 0) {
        deliver(ch, 0, Bytes(32, 0));  // the hardware's answer for a hash of nothing
        return;
    }
    if (begins) {
        ch.hash_key_flags = key_flags;
        ch.hash_key_select = key_select;
        // The running hash is kept in the device between chunks; how the hardware
        // carries it is not known (STANDINS).
        ch.hash = std::make_unique<Sha256Stream>();
        ch.hash_is_hmac = is_hmac;
        ch.hmac_key = key;
        if (is_hmac)
            ch.hash->update(hmac_pad(key, 0x36));
    }
    ch.hash->update(data);
    if (!ends)
        return;
    Bytes digest = ch.hash->finish();
    if (is_hmac) {
        Sha256Stream outer;
        outer.update(hmac_pad(ch.hmac_key, 0x5C));
        outer.update(digest);
        digest = outer.finish();
    }
    ch.hash.reset();
    ch.hmac_key.clear();
    deliver(ch, ch.hash_key_flags, digest);
}

}  // namespace vitaemu
