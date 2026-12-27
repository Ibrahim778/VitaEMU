// A driver for an SD card on a passive adapter in the PlayStation Vita's memory card slot. It takes the
// place of the functions that SceMsif has for a Memory Stick, and uses that module's lock, memory and
// controller. How a card can be reached at all through that controller: docs/hardware/sd-adapter.md.
//
// It is position independent and has no data of its own: whoever puts it into memory fills in `kernel`.
// guest/sd_adapter/build.py makes src/machine/adapter_driver_code.h of it.
//
// This file is part of VitaEMU, under the GNU General Public License, version 2 only.

#include <stdint.h>

// What it uses of SceMsif's own data (firmware 3.65).
struct Context {
    volatile uint8_t* registers;
    uint32_t memory_block;
    int started;  // cleared when the console wakes up: the card has lost its supply by then
    uint32_t event_flag;
    uint8_t mutex[0x68];
    void* work;  // 96 KB, for a DMA that is not used here
    uint8_t more[0x3B4];
    int tick_enabled;
};

struct Kernel {
    struct Context* msif;
    int (*lock)(void* mutex);
    int (*unlock)(void* mutex);
    int (*delay)(uint32_t microseconds);
    int (*disable_interrupt)(uint32_t number);
    int (*set_clock)(uint32_t select);
    int (*card_is_in)(void);
    int (*power_tick)(uint32_t kind);
};

// What it keeps between two calls, in the work memory.
struct State {
    volatile uint8_t* registers;
    uint32_t rca;  // the card's address
    uint32_t sectors;
    uint32_t after;   // clocks from a command to where its answer says "ready"
    uint32_t window;  // bytes to record for a sector
    uint32_t at;      // clocks in `line`
    uint32_t failures;
    uint32_t line[128];
    uint32_t packet[514];
};

int start_card(void);
int get_info(uint32_t* info);
int read_sectors(uint32_t sector, uint8_t* data, uint32_t count);
int write_sectors(uint32_t sector, const uint8_t* data, uint32_t count);
int zero_sectors(uint32_t sector, uint32_t count);
int format(uint32_t mode);
int get_media_id(uint32_t* id);
int still_there(void);

// First in the image: where its functions are, in the order of docs/hardware/sd-adapter.md, and the kernel's.
__attribute__((section(".head"), used, visibility("hidden"))) struct {
    int (*entry[8])();
    struct Kernel kernel;
} head = {{start_card, get_info, read_sectors, write_sectors, zero_sectors, format, get_media_id, still_there}, {0}};

static volatile uint16_t* reg16(const struct State* s, uint32_t offset) {
    return (volatile uint16_t*)(s->registers + offset);
}
static volatile uint32_t* reg32(const struct State* s, uint32_t offset) {
    return (volatile uint32_t*)(s->registers + offset);
}

enum { COMMAND = 0x30, FIFO = 0x34, STATUS = 0x38, CONTROL = 0x3C };
enum { TIMEOUT = 0x0100, READY = 0x1000, FIFO_READY = 0x4000, OVER = TIMEOUT | READY, DATA0 = 0x80 };
enum { READ_CLEARS = 0x4000, RESET = 0x8000, ONE_LINE = 0x80, HOST = 0x20 };
enum { WRITE_PACKET = 0xD000, READ_PACKET = 0x2000 };
enum { SECTOR = 512, FULL_WINDOW = 2040, ANSWER = 64 + 48 + 8, LONG_ANSWER = 64 + 136 + 8, PATIENT = 7 };
enum { INTERRUPT = 61, MHZ_12 = 0, MHZ_24 = 1 };

enum {
    BAD_ARGUMENT = 0x01,
    UNALIGNED = 0x02,
    NOT_MOUNTED = 0x07,
    CANCELLED = 0x09,
    NOT_READY = 0x20,
    NO_CARD = 0x21,
    READ_FAILED = 0x23,
    WRITE_FAILED = 0x24
};
static int error(uint32_t what) { return (int)(0x803D0000u | what); }

static struct State* state(void) { return head.kernel.msif->work; }

// Between two looks at a register; eight bytes take 2.7 us at 24 MHz.
static void pause(void) {
    for (uint32_t n = 60; n; n--)
        __asm__ volatile("");
}

// Packets.

static void lines(struct State* s, uint32_t one, uint32_t patience) {
    *reg16(s, CONTROL) = READ_CLEARS | HOST | (one ? ONE_LINE : 0) | patience;
}

// Waits until eight bytes can go through the FIFO, or until the packet is over. Reading clears what has happened.
static uint32_t wait_for(struct State* s, uint32_t what) {
    uint32_t seen = 0;
    for (uint32_t n = 200000; n; n--) {
        seen |= *reg16(s, STATUS);
        if (seen & what)
            break;
        pause();
    }
    return seen;
}

static uint32_t send(struct State* s, const uint32_t* data, uint32_t size) {
    uint32_t seen = 0;
    *reg16(s, COMMAND) = WRITE_PACKET | size;
    for (uint32_t n = (size + 7) / 8; n; n--) {
        seen = wait_for(s, FIFO_READY | OVER);
        if (!(seen & FIFO_READY))
            return seen;
        *reg32(s, FIFO) = *data++;
        *reg32(s, FIFO) = *data++;
    }
    return wait_for(s, OVER);
}

static int receive(struct State* s, uint32_t* data, uint32_t size) {
    *reg16(s, COMMAND) = READ_PACKET | size;
    for (uint32_t n = size / 8; n; n--) {
        if (!(wait_for(s, FIFO_READY | TIMEOUT) & FIFO_READY))
            return 0;
        *data++ = *reg32(s, FIFO);
        *data++ = *reg32(s, FIFO);
    }
    wait_for(s, OVER);  // with a wrong checksum: an SD card knows nothing of a Memory Stick's
    return 1;
}

// Commands. They go in packets on four lines, one clock for half a byte, whose bit 1 is DATA1: the card's CMD.

static void put(struct State* s, uint32_t level) {
    uint8_t* const byte = (uint8_t*)s->line + s->at / 2;
    const uint32_t half = level ? 0xF : 0xD;
    *byte = s->at++ & 1 ? *byte | half : half << 4;
}

static void ones(struct State* s, uint32_t clocks) {
    while (clocks--)
        put(s, 1);
}

// So many clocks first that nothing on the line before can have been the start of a command.
static void line(struct State* s, uint32_t clocks) {
    s->at = 0;
    ones(s, clocks);
}

static void command(struct State* s, uint32_t index, uint32_t argument, uint32_t clocks) {
    uint32_t sum = 0;
    for (int n = 39; n >= 0; n--) {
        const uint32_t bit = n > 31 ? (0x40 | index) >> (n - 32) & 1 : argument >> n & 1;
        put(s, bit);
        sum = sum << 1 ^ ((sum >> 6 ^ bit) & 1 ? 0x09 : 0);
    }
    sum = sum << 1 | 1;
    for (int n = 7; n >= 0; n--)
        put(s, sum >> n & 1);
    ones(s, clocks);
}

static uint32_t tell(struct State* s, uint32_t patience) {
    lines(s, 0, patience);
    return send(s, s->line, s->at / 2) & READY;
}

static void rest(struct State* s) {  // of an answer that nobody needs
    line(s, 128);
    tell(s, 1);
}

static void stop(struct State* s) {
    line(s, 56);
    command(s, 12, 0, ANSWER);
    tell(s, 1);
}

// Command 17 right after one that no card knows: its answer then ends in 0 and 1 in turn, which is "ready".
static void ask_sector(struct State* s, uint32_t sector, uint32_t clocks) {
    command(s, 5, 0, 8);
    command(s, 17, sector, clocks);
}

static int sector_exists(struct State* s, uint32_t sector) {
    line(s, 56);
    ask_sector(s, sector, s->after);
    const uint32_t is = tell(s, PATIENT);
    stop(s);
    return is != 0;
}

// Is it in idle state still? Only there it knows command 8, and gives back the pattern: "ready" again, but
// eight clocks earlier in the answer than command 17's.
static int is_idle(struct State* s) {
    line(s, 56);
    command(s, 8, 0x1AA, s->after - 8);
    const uint32_t is = tell(s, PATIENT);
    rest(s);
    return is != 0;
}

static int select(struct State* s, uint32_t rca) {
    line(s, 56);
    command(s, 7, rca << 16, ANSWER);
    ask_sector(s, 0, s->after);
    if (!tell(s, PATIENT))
        return 0;
    stop(s);
    // Once more: it can have been the sector of a card that got its address some guesses ago, and was not heard.
    if (!sector_exists(s, 0))
        return 0;
    s->rca = rca;
    return 1;
}

static int guess_address(struct State* s) {
    if (s->rca && select(s, s->rca))  // often it is the one of the last time
        return 1;
    for (uint32_t n = 1; n < 0x10000; n++)
        if (select(s, n))
            return 1;
    return 0;
}

static int find_card(struct State* s) {
    // How fast it answers is not known: three places to look for "ready" cover what the standard allows.
    static const uint8_t places[3] = {28, 50, 72};
    uint32_t n;

    head.kernel.set_clock(MHZ_12);
    *reg16(s, CONTROL) = RESET;
    for (n = 1000; n && *reg16(s, CONTROL) & RESET; n--)
        pause();
    head.kernel.delay(1000);
    rest(s);
    line(s, 56);
    command(s, 0, 0, 8);
    tell(s, 1);
    for (n = 0; n < 3; n++) {
        s->after = places[n];
        if (is_idle(s))
            break;
    }
    if (n == 3)
        return error(NO_CARD);
    for (n = 0;; n++) {
        line(s, 56);
        command(s, 55, 0, ANSWER);
        command(s, 41, 0x40FF8000, ANSWER);
        tell(s, 1);
        if (!is_idle(s))
            break;
        if (n == 150)
            return error(NOT_READY);
        head.kernel.delay(10000);
    }
    line(s, 56);
    command(s, 2, 0, LONG_ANSWER);
    command(s, 3, 0, ANSWER);
    tell(s, 1);

    // Its address cannot be read, only guessed. A card may take another time for command 17 than for 8.
    head.kernel.set_clock(MHZ_24);
    if (!guess_address(s)) {
        for (n = 0; n < 3; n++) {
            s->after = places[n];
            if (guess_address(s))
                break;
        }
        if (n == 3)
            return error(NOT_READY);
    }
    uint32_t is = 0;
    uint32_t is_not = 0x80000000;
    while (is_not - is > 1) {
        const uint32_t middle = is + (is_not - is) / 2;
        if (sector_exists(s, middle))
            is = middle;
        else
            is_not = middle;
    }
    s->sectors = is + 1;
    s->window = FULL_WINDOW;
    return 0;
}

// Sectors. They go in packets on one line, over DATA0.

static uint32_t checksum(uint32_t sum, uint32_t word) {  // of four bytes, the highest first
    for (int n = 24; n >= 0; n -= 8) {
        sum = (sum >> 8 | sum << 8) & 0xFFFF;
        sum ^= word >> n & 0xFF;
        sum ^= (sum & 0xFF) >> 4;
        sum = (sum ^ sum << 12) & 0xFFFF;
        sum ^= (sum & 0xFF) << 5;
    }
    return sum;
}

// Bits from a place in the middle of a word on, a word of them at a time.
struct Bits {
    const uint32_t* from;
    uint32_t shift;
    uint32_t now;
};

static inline uint32_t next_word(struct Bits* b) {
    const uint32_t next = __builtin_bswap32(*b->from++);
    const uint32_t word = b->shift ? b->now << b->shift | next >> (32 - b->shift) : b->now;
    b->now = next;
    return word;
}

static int read_sector(struct State* s, uint32_t sector, uint32_t* data) {
    // The end of this packet and the beginning of the next one take 19 clocks on their own.
    line(s, 57);
    ask_sector(s, sector, s->after - 19);
    tell(s, 1);
    lines(s, 1, PATIENT);
    const uint32_t size = s->window;
    if (!receive(s, s->packet, size))
        return 0;
    const uint8_t* const bytes = (const uint8_t*)s->packet;
    uint32_t n = 1;  // the first bits can be of the answer's end
    while (n < size && bytes[n] == 0xFF)
        n++;
    if (n == size)
        return 0;
    const uint32_t from = 8 * n + __builtin_clz((uint32_t)(uint8_t)~bytes[n] << 24) + 1;
    const uint32_t end = from + 8 * SECTOR + 16;
    if (end > 8 * size)
        return 0;
    const uint32_t* const first = s->packet + from / 32;
    struct Bits bits = {first + 1, from % 32, __builtin_bswap32(*first)};
    uint32_t sum = 0;
    for (n = SECTOR / 4; n; n--) {
        const uint32_t word = next_word(&bits);
        sum = checksum(sum, word);
        *data++ = __builtin_bswap32(word);
    }
    const uint32_t last = next_word(&bits);
    if (last >> 16 != sum)
        return 0;
    // The next one will take about as long to come: with 512 clocks more.
    const uint32_t window = (end + 512 + 63) / 64 * 8;
    s->window = window < FULL_WINDOW ? window : FULL_WINDOW;
    return 1;
}

// Between packets DATA0 is the card's: low while it is busy.
static int is_busy(struct State* s) {
    lines(s, 0, 1);
    return !(*reg16(s, STATUS) & DATA0);
}

static int wait_while_busy(struct State* s) {
    static const uint32_t clocks[2] = {0xFFFFFFFF, 0xFFFFFFFF};
    for (uint32_t n = 0; n < 5000; n++) {
        if (!is_busy(s))
            return 1;
        if (n > 40)
            head.kernel.delay(100);
        lines(s, 1, 1);
        send(s, clocks, 1);
    }
    return 0;
}

// One sector with a command of its own. Several with one command do not work: a packet begins with clocks in
// which DATA0 is low, and a card that waits for the next block takes them for its start.
static int write_sector(struct State* s, uint32_t sector, const uint32_t* data) {
    line(s, 56);
    command(s, 24, sector, 0);
    tell(s, 1);
    uint32_t* to = s->packet;
    uint32_t sum = 0;
    *to++ = 0xFFFFFFFF;  // the answer to the command goes on in these clocks
    *to++ = 0xFFFFFFFF;
    *to++ = 0xFFFFFFFF;
    *to++ = 0xFEFFFFFF;  // the last bit is the block's start
    for (uint32_t n = SECTOR / 4; n; n--) {
        const uint32_t word = data ? *data++ : 0;
        *to++ = word;
        sum = checksum(sum, __builtin_bswap32(word));
    }
    *to = __builtin_bswap32(sum << 16 | 0xFFFF);
    lines(s, 1, 1);
    send(s, s->packet, 16 + SECTOR + 3);
    return is_busy(s) && wait_while_busy(s);  // a card that is not busy now did not take it
}

// What the rest of the firmware calls.

static int enter(struct State** s) {
    const int result = head.kernel.lock(head.kernel.msif->mutex);
    if (result < 0)
        return result;
    head.kernel.disable_interrupt(INTERRUPT);  // the driver looks for itself, and the module's handler knows no SD card
    *s = state();
    (*s)->registers = head.kernel.msif->registers;
    return 0;
}

static int leave(int result) {
    if (head.kernel.msif->tick_enabled)
        head.kernel.power_tick(16);
    head.kernel.unlock(head.kernel.msif->mutex);
    return result;
}

static int begin(struct State* s) {
    head.kernel.msif->started = 0;
    const int result = find_card(s);
    head.kernel.msif->started = !result;
    return result;
}

static int is_wrong(struct State* s, uint32_t sector, uint32_t count) {
    return sector >= s->sectors || count > s->sectors - sector;
}

static int transfer(uint32_t sector, const void* data, uint32_t count, int write) {
    struct State* s;
    if (!count)
        return error(BAD_ARGUMENT);
    if ((uint32_t)data & 3)
        return error(UNALIGNED);
    int result = enter(&s);
    if (result < 0)
        return result;
    if (!head.kernel.msif->started)
        result = begin(s);
    if (!result && is_wrong(s, sector, count))
        result = error(BAD_ARGUMENT);
    uint32_t* to = (uint32_t*)data;
    for (; !result && count; count--, sector++) {
        int tries = 5;
        while (--tries && !(write ? write_sector(s, sector, to) : read_sector(s, sector, to))) {
            s->failures++;
            stop(s);
            s->window = FULL_WINDOW;
        }
        if (!tries)
            result = error(write ? WRITE_FAILED : READ_FAILED);
        if (to)
            to += SECTOR / 4;
    }
    return leave(result);
}

int start_card(void) {
    struct State* s;
    const int result = enter(&s);
    return result < 0 ? result : leave(begin(s));
}

int read_sectors(uint32_t sector, uint8_t* data, uint32_t count) {
    return data ? transfer(sector, data, count, 0) : error(BAD_ARGUMENT);
}

int write_sectors(uint32_t sector, const uint8_t* data, uint32_t count) {
    return data ? transfer(sector, data, count, 1) : error(BAD_ARGUMENT);
}

int zero_sectors(uint32_t sector, uint32_t count) { return transfer(sector, 0, count, 1); }

int get_info(uint32_t* info) {
    struct State* s;
    if (!info)
        return error(BAD_ARGUMENT);
    const int result = enter(&s);
    if (result < 0)
        return result;
    if (!head.kernel.msif->started)
        return leave(error(NOT_MOUNTED));
    for (uint32_t n = 0; n < 16; n++)
        info[n] = 0;
    info[0] = 2;  // the kind that the firmware mounts: a Memory Stick PRO
    info[2] = info[4] = s->sectors << 9;
    info[3] = info[5] = s->sectors >> 23;
    info[6] = SECTOR;
    info[8] = 0x8000;  // of one cluster
    return leave(0);
}

int format(uint32_t mode) {
    struct State* s;
    if (mode > 1)
        return error(BAD_ARGUMENT);
    const int result = enter(&s);
    return result < 0 ? result
                      : leave(head.kernel.msif->started ? 0 : error(NOT_MOUNTED));  // nothing below the sectors to do
}

int get_media_id(uint32_t* id) {
    struct State* s;
    const int result = enter(&s);
    if (result < 0)
        return result;
    if (!head.kernel.msif->started)
        return leave(error(NOT_MOUNTED));
    if (id) {                // the card has a number of its own, but no way to tell it here
        id[0] = 0x61204453;  // "SD adapter"
        id[1] = 0x74706164;
        id[2] = 0x00007265;
        id[3] = s->sectors;
    }
    return leave(0);
}

int still_there(void) {
    head.kernel.delay(25000);
    if (!head.kernel.card_is_in())
        return error(CANCELLED);
    struct State* const s = state();
    // Not on the stack: it is small.
    return read_sectors(0, (uint8_t*)(s + 1), 1) ? error(CANCELLED) : 0;
}
