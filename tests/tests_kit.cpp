// The PC's side of a development kit: its file service and its program loader (docs/kit.md).
#include <fstream>
#include <map>
#include <string>
#include <vector>

#include "common/io.h"
#include "host/kit/kit_files.h"
#include "host/kit/kit_loader.h"
#include "host/kit/kit_run.h"
#include "hw/devkit/deci4p.h"
#include "test_util.h"

using namespace vitaemu;

namespace {

constexpr std::uint32_t kE = 0x11000;  // the service's errors

// The kit's side, request by request.
struct Program {
    std::filesystem::path dir;
    KitFiles files;
    std::uint16_t number = 0x4321;
    Program(const std::string& name, bool may_write)
        : dir(scratch_dir(name)), files((fill(dir), dir / "game"), may_write) {}

    static void fill(const std::filesystem::path& dir) {
        std::filesystem::create_directories(dir / "game" / "data" / "deep");
        put(dir / "game" / "hello.txt", "hello");
        put(dir / "game" / "data" / "b.bin", "bb");
        put(dir / "game" / "data" / "a.bin", "a");
        put(dir / "secret.txt", "secret");
    }
    static void put(const std::filesystem::path& at, const std::string& text) {
        write_file(at, Bytes(text.begin(), text.end()));
    }
    std::string text(const std::string& name) {
        const Bytes b = read_file(dir / "game" / name);
        return std::string(b.begin(), b.end());
    }

    Bytes request(std::uint32_t code, const Bytes& body) {
        Bytes p = deci4p::packet(24 + body.size(), 0xA000, 0x4000, 0x11100);
        wr32(p, 16, code);
        wr16(p, 20, ++number);
        std::copy(body.begin(), body.end(), p.begin() + 24);
        return p;
    }
    // One answer, whole: its number, its length, and from whom to whom.
    Bytes one(std::uint32_t code, const Bytes& body, std::uint32_t answered = 0) {
        const std::vector<Bytes> all = files.answer(request(code, body));
        CHECK(all.size() == 1);
        const Bytes& p = all[0];
        CHECK(deci4p::size_of(p) == p.size() && deci4p::source(p) == 0x4000 && deci4p::destination(p) == 0xA000 &&
              deci4p::protocol(p) == 0x11100);
        CHECK(rd32(p, 16) == (answered ? answered : code) && rd16(p, 20) == number);
        return p;
    }
    std::uint32_t result(std::uint32_t code, const Bytes& body) { return rd32(one(code, body), 24); }
};

Bytes w(std::initializer_list<std::uint32_t> list) {
    Bytes out(4 * list.size());
    std::size_t at = 0;
    for (const std::uint32_t v : list) {
        wr32(out, at, v);
        at += 4;
    }
    return out;
}
Bytes operator+(Bytes a, const Bytes& b) {
    a.insert(a.end(), b.begin(), b.end());
    return a;
}
Bytes n(const std::string& name) {
    Bytes out = w({static_cast<std::uint32_t>(name.size() + 1)});
    out.insert(out.end(), name.begin(), name.end());
    out.resize((out.size() + 4) & ~std::size_t{3});
    return out;
}

void drfp_reads() {
    Program p("drfp_reads", false);
    const Bytes state = p.one(14, n("/hello.txt"));
    CHECK(state.size() == 28 + 48 && rd32(state, 24) == 0 && rd32(state, 28) == 0x8100 && rd64(state, 44) == 5);
    // The time in microseconds since year 1: today's is 2026 to 2100.
    CHECK(rd64(state, 60) > 63'900'000'000'000'000 && rd64(state, 60) < 66'300'000'000'000'000);
    CHECK(rd32(p.one(14, n("")), 28) == 0x4100 && p.result(14, n("nothing")) == kE + 2 &&
          p.result(14, n("hello.txt/x")) == kE + 2);
    const Bytes open = p.one(4, w({1, 0x180}) + n("hello.txt"));
    CHECK(open.size() == 32 + 48 && rd32(open, 24) == 0 && rd32(open, 28) != 0 && rd64(open, 48) == 5);
    const std::uint32_t fd = rd32(open, 28);
    const Bytes read = p.one(8, w({fd, 0, 1, 0, 100}));
    CHECK(rd32(read, 24) == 0 && rd16(read, 32) == 1 && rd16(read, 34) == 1 && rd32(read, 36) == 4);
    CHECK(Bytes(read.begin() + 40, read.end()) == Bytes({'e', 'l', 'l', 'o'}));
    CHECK(rd32(p.one(8, w({fd, 0, 5, 0, 100})), 36) == 0 &&
          rd32(p.one(8, w({fd, 0, 0, 0, 2})), 36) == 2);  // at its end; and again
    const Bytes by_number = p.one(12, w({fd}));
    CHECK(Bytes(by_number.begin() + 24, by_number.end()) == Bytes(state.begin() + 24, state.end()));
    CHECK(p.result(6, w({fd})) == 0 && p.result(6, w({fd})) == kE + 9 &&
          rd32(p.one(8, w({fd, 0, 0, 0, 2})), 24) == kE + 9);
    CHECK(p.result(4, w({1, 0}) + n("data")) == kE + 21 && p.result(4, w({1, 0}) + n("no")) == kE + 2);
}

void drfp_pieces() {
    Program p("drfp_pieces", false);
    Bytes big(0x2'8000);
    for (std::size_t i = 0; i < big.size(); i++)
        big[i] = static_cast<std::uint8_t>(i * 31 >> 8 ^ i);
    write_file(p.dir / "game" / "big", big);
    const std::uint32_t fd = rd32(p.one(4, w({1, 0}) + n("big")), 28);
    const auto read = [&](std::uint32_t at, std::uint32_t size) {
        const std::vector<Bytes> all = p.files.answer(p.request(8, w({fd, 0, at, 0, size})));
        Bytes out;
        for (std::size_t i = 0; i < all.size(); i++) {
            CHECK(rd32(all[i], 24) == 0 && rd16(all[i], 32) == all.size() && rd16(all[i], 34) == i + 1 &&
                  all[i].size() <= deci4p::kLargest);
            CHECK(rd32(all[i], 36) == all[i].size() - 40 && (i + 1 == all.size() || all[i].size() == 40 + 0x10000));
            out.insert(out.end(), all[i].begin() + 40, all[i].end());
        }
        return std::pair{all.size(), out};
    };
    CHECK(read(0, 0x40'0000) == std::pair(std::size_t{3}, big));
    CHECK(read(0, 0x2'0000) == std::pair(std::size_t{2}, Bytes(big.begin(), big.begin() + 0x2'0000)));
    CHECK(read(0x2'0001, 0x1'0000) == std::pair(std::size_t{1}, Bytes(big.begin() + 0x2'0001, big.end())));
    CHECK(rd32(p.one(8, w({fd, 0, 0, 0, 0x40'0001})), 24) == kE + 22 &&
          rd32(p.one(8, w({fd, 0, 0, 0x8000'0000, 4})), 24) == kE + 22);
}

void drfp_stays_inside() {
    Program p("drfp_stays_inside", true);
    for (const char* name :
         {"../secret.txt", "data/../../secret.txt", "data/../hello.txt", "/..", "C:/Windows", "C:", "..\\secret.txt",
          "hello.txt:stream", "hello.txt.", "hello.txt ", "nul", "NUL.txt", "data/con", "com1", "a\nb", "*"}) {
        CHECK(p.result(14, n(name)) == kE + 13);
        CHECK(p.result(4, w({3 | 0x200, 0}) + n(name)) == kE + 13 && p.result(38, w({0, 0}) + n(name)) == kE + 13);
        CHECK(p.result(32, n(name)) == kE + 13 && p.result(30, n("hello.txt") + n(name)) == kE + 13);
    }
    CHECK(p.result(14, n("./data//a.bin")) == 0 && p.result(14, n("console")) == kE + 2);
    CHECK(p.result(14, n("\xFF\xFE")) == kE + 22);
    // Links, where this PC lets a test make them: one that stays inside is a file like others.
    std::error_code ec;
    std::filesystem::create_directory_symlink(p.dir, p.dir / "game" / "out", ec);
    if (!ec) {
        CHECK(p.result(14, n("out")) == kE + 13 && p.result(14, n("out/secret.txt")) == kE + 13 &&
              p.result(16, w({0}) + n("out/new")) == kE + 13);
        const std::uint32_t fd = rd32(p.one(20, n("")), 28);
        for (int i = 0; i < 2; i++)
            CHECK(rd32(p.one(24, w({fd, 1, 0x435})), 80) == 1);  // data and hello.txt
        CHECK(rd32(p.one(24, w({fd, 1, 0x435})), 80) == 0);
    }
    CHECK(p.text("hello.txt") == "hello" && std::filesystem::exists(p.dir / "secret.txt"));
    CHECK(p.result(18, n("")) == kE + 13 && p.result(18, n("/")) == kE + 13);  // the folder itself
    // Requests that are not whole.
    CHECK(p.result(14, w({50}) + n("x")) == kE + 22 && p.result(14, w({0})) == kE + 22 && p.result(14, {}) == kE + 22);
    CHECK(p.result(30, n("hello.txt")) == kE + 22 && p.result(6, {}) == kE + 22 && p.result(24, w({1})) == kE + 22);
    CHECK(p.result(26, w({1, 0})) == kE + 22 && p.result(42, w({0, 0})) == kE + 22 &&
          p.result(10, w({1, 0})) == kE + 22);
    CHECK(p.files.answer(Bytes(10)).empty() && p.files.answer(deci4p::packet(20, 0xA000, 0x4000, 0x11100)).empty());
    CHECK(!KitFiles::is_request(deci4p::packet(24, 0xA000, 0x4000, 0x24000)) &&
          KitFiles::is_request(deci4p::packet(24, 0xA000, 0x4000, 0x11000)));
}

void drfp_writes() {
    Program p("drfp_writes", true);
    CHECK(p.result(38, w({0, 0x180}) + n("new.txt")) == 0 && p.text("new.txt").empty());
    const Bytes open = p.one(4, w({3, 0}) + n("new.txt"));
    const std::uint32_t fd = rd32(open, 28);
    CHECK(rd32(open, 24) == 0 && rd32(open, 32) == 0x8180);
    // All but the last piece of a long write have no answer.
    CHECK(p.files.answer(p.request(10, w({fd, 2, 0, 0, 3}) + Bytes({'a', 'b', 'c'}))).empty());
    CHECK(p.result(10, w({fd, 0, 3, 0, 2}) + Bytes({'d', 'e'})) == 0 && p.text("new.txt") == "abcde");
    CHECK(rd64(p.one(12, w({fd})), 44) == 5);
    CHECK(p.result(26, w({fd, 0, 2, 0})) == 0 && p.result(6, w({fd})) == 0 && p.text("new.txt") == "ab");
    CHECK(p.result(28, w({4, 0}) + n("new.txt")) == 0 && p.text("new.txt").size() == 4);
    // An error in such a piece is told with the last one.
    const std::uint32_t only_read = rd32(p.one(4, w({1, 0}) + n("hello.txt")), 28);
    CHECK(p.files.answer(p.request(10, w({only_read, 2, 0, 0, 1}) + Bytes({'x'}))).empty());
    CHECK(p.result(10, w({only_read, 0, 1, 0, 1}) + Bytes({'x'})) == kE + 13 && p.text("hello.txt") == "hello");
    CHECK(p.result(10, w({only_read, 0, 0, 0, 9}) + Bytes({'x'})) == kE + 22 &&
          p.result(10, w({99, 0, 0, 0, 1}) + Bytes({'x'})) == kE + 9);
    CHECK(p.files.answer(p.request(10, w({only_read, 2, 0, 0, 1}) + Bytes({'x'}))).empty() &&
          p.result(6, w({only_read})) == kE + 13);  // or with its closing
    const std::uint32_t append = rd32(p.one(4, w({3 | 0x100, 0}) + n("hello.txt")), 28);
    CHECK(p.result(10, w({append, 0, 0, 0, 1}) + Bytes({'!'})) == 0 && p.text("hello.txt") == "hello!");
    CHECK(p.result(4, w({3 | 0x400, 0}) + n("hello.txt")) == 0 && p.text("hello.txt").empty());
    CHECK(p.result(38, w({0, 0}) + n("nowhere/x")) == kE + 2 &&
          p.result(4, w({3 | 0xA00, 0}) + n("hello.txt")) == kE + 17);
    // Its time.
    Bytes state(48);
    const std::uint64_t time = 62'135'596'800'000'000 + 1'000'000'000'000'000;
    wr32(state, 32, static_cast<std::uint32_t>(time));
    wr32(state, 36, static_cast<std::uint32_t>(time >> 32));
    CHECK(p.result(42, w({0x20, 0}) + state + n("new.txt")) == 0 && rd64(p.one(14, n("new.txt")), 60) == time);
}

void drfp_read_only() {
    Program p("drfp_read_only", false);
    CHECK(p.result(38, w({0, 0}) + n("x")) == kE + 30 && p.result(16, w({0}) + n("x")) == kE + 30 &&
          p.result(18, n("data/deep")) == kE + 30);
    CHECK(p.result(32, n("hello.txt")) == kE + 30 && p.result(30, n("hello.txt") + n("y")) == kE + 30 &&
          p.result(28, w({0, 0}) + n("hello.txt")) == kE + 30);
    for (const std::uint32_t flags : {3u, 1u | 0x400, 1u | 0x200, 1u | 0x100})
        CHECK(p.result(4, w({flags, 0}) + n("hello.txt")) == kE + 30);
    CHECK(p.result(42, w({0x20, 0}) + Bytes(48) + n("hello.txt")) == kE + 30);
    CHECK(p.text("hello.txt") == "hello" && std::filesystem::exists(p.dir / "game" / "data" / "deep") &&
          !std::filesystem::exists(p.dir / "game" / "x"));
}

void drfp_directories() {
    Program p("drfp_directories", true);
    std::vector<std::string> seen;
    const std::uint32_t fd = rd32(p.one(20, n("data")), 28);
    for (;;) {
        const Bytes e = p.one(24, w({fd, 1, 0x435}));
        CHECK(rd32(e, 24) == 0 && rd32(e, 84) == e.size() - 88);
        if (!rd32(e, 80))
            break;
        CHECK(rd32(e, 80) == 1 && rd32(e, 84) <= 0x438);
        const std::size_t size = rd32(e, 88 + 48);
        CHECK(e[92 + 48 + size - 1] == 0);
        seen.push_back(std::string(e.begin() + 92 + 48, e.begin() + static_cast<std::ptrdiff_t>(92 + 48 + size - 1)) +
                       (rd32(e, 88) & 0x4000 ? "/" : ""));
    }
    CHECK((seen == std::vector<std::string>{"a.bin", "b.bin", "deep/"}));
    CHECK(p.result(22, w({fd})) == 0 && p.result(22, w({fd})) == kE + 9 && p.result(24, w({fd, 1, 0x435})) == kE + 9);
    CHECK(p.result(20, n("hello.txt")) == kE + 20 && p.result(20, n("no")) == kE + 2);
    const Bytes made = p.one(16, w({0}) + n("new"));
    CHECK(made.size() == 32 + 48 && rd32(made, 24) == 0 && rd32(made, 32) == 0x4180 &&
          p.result(16, w({0}) + n("new")) == kE + 17);
    const Bytes moved = p.one(30, n("hello.txt") + n("new/moved.txt"));
    CHECK(moved.size() == 32 + 48 && rd32(moved, 24) == 0 && rd64(moved, 48) == 5 &&
          p.text("new/moved.txt") == "hello");
    CHECK(p.result(18, n("new")) == kE + 39 && p.result(32, n("new")) == kE + 21 &&
          p.result(18, n("new/moved.txt")) == kE + 20);
    CHECK(p.result(30, n("data/a.bin") + n("data/b.bin")) == kE + 17 && p.result(30, n("no") + n("x")) == kE + 2);
    CHECK(p.result(32, n("new/moved.txt")) == 0 && p.result(18, n("new")) == 0 &&
          !std::filesystem::exists(p.dir / "game" / "new"));
    // No more than so many open at a time.
    std::uint32_t last = 0;
    for (int i = 0; i < 65 && !last; i++)
        last = p.result(20, n(""));
    CHECK(last == kE + 24 && p.result(4, w({1, 0}) + n("data/a.bin")) == kE + 24);
}

void drfp_unknown_code() {
    Program p("drfp_unknown_code", true);
    CHECK(rd32(p.one(99, w({1, 2}), 0xFFFFFFFF), 24) == kE + 0xC0 && rd32(p.one(5, {}, 0xFFFFFFFF), 24) == kE + 0xC0);
    CHECK(p.result(44, n("host0:") + n("x")) == kE + 0xC0);  // the kit then takes the path as it is
    CHECK(throws<std::filesystem::filesystem_error>([&] { KitFiles(p.dir / "nothing", false); }));
    CHECK(throws<std::filesystem::filesystem_error>([&] { KitFiles(p.dir / "secret.txt", false); }));
}

void loadp_spawn_packet() {
    const Bytes p = start_program("host0:/eboot.bin", {"one", "four"}, "host0:/");
    CHECK(deci4p::size_of(p) == p.size() && deci4p::source(p) == 0x4000 && deci4p::destination(p) == 0x8000 &&
          deci4p::protocol(p) == 0x24000);
    CHECK(rd32(p, 16) == 0);
    CHECK(Bytes(p.begin() + 20, p.begin() + 40) == w({0, 0, 0, 0, 2}));
    const Bytes strings = n("host0:/eboot.bin") + n("one") + n("four");
    CHECK(Bytes(p.begin() + 40, p.begin() + 40 + static_cast<std::ptrdiff_t>(strings.size())) == strings);
    const std::size_t launch = 40 + strings.size();
    CHECK(p.size() == launch + 0x814 && rd32(p, launch) == 0x814 && rd32(p, launch + 4) == 0);
    CHECK(std::string(reinterpret_cast<const char*>(&p[launch + 0x404])) == "host0:/");
    CHECK(throws<std::invalid_argument>([] { start_program(std::string(0x400, 'a'), {}, ""); }));
    CHECK(throws<std::invalid_argument>([] { start_program("host0:/a", std::vector<std::string>(64, "a"), ""); }));
    CHECK(throws<std::invalid_argument>(
        [] { start_program("host0:/a", std::vector<std::string>(8, std::string(0x3000, 'a')), ""); }));
    const Bytes kill = end_program(0x10005);
    CHECK(kill.size() == 24 && kill[16] == 0 && kill[17] == 4 && rd32(kill, 20) == 0x10005);

    using Kind = LoaderNews::Kind;
    const auto news = [](std::uint8_t order, const Bytes& body) {
        Bytes q = deci4p::packet(20 + body.size(), 0xA000, 0x4000, 0x24000);
        q[17] = order;
        std::copy(body.begin(), body.end(), q.begin() + 20);
        return loader_news(q);
    };
    const auto is = [](const std::optional<LoaderNews>& got, Kind kind, std::uint32_t process, std::uint32_t value) {
        return got && got->kind == kind && got->process == process && got->value == value;
    };
    CHECK(is(news(1, w({0, 0x10005, 7})), Kind::Started, 0x10005, 0) &&
          is(news(1, w({0x3000B})), Kind::NotStarted, 0, 0x3000B));
    CHECK(is(news(5, w({0x30012})), Kind::NotKilled, 0, 0x30012) && !news(5, w({0, 0x10005})));
    CHECK(is(news(0x81, w({0x10005, 42, 0, 0})), Kind::Ended, 0x10005, 42) &&
          is(news(0x82, w({0x10005, 0, 0})), Kind::Killed, 0x10005, 0));
    CHECK(!news(0x90, w({1, 2, 3})) && !news(1, {}) &&
          !loader_news(p.size() > 40 ? deci4p::packet(40, 0xA000, 0x4000, 0x20000) : p));
    CHECK(loader_error(0x30019).find("not activated") != std::string::npos);
    CHECK(loader_error(0x3000B).find("0x3000b") != std::string::npos &&
          loader_error(0x12345).find("0x12345") != std::string::npos);
}

Bytes from_kit(std::uint32_t protocol, const Bytes& body) {
    Bytes p = deci4p::packet(16 + body.size(), 0xA000, 0x4000, protocol);
    std::copy(body.begin(), body.end(), p.begin() + 16);
    return p;
}

// A program from its start to its end, as the tool sees it.
void kit_tool_runs() {
    const std::filesystem::path dir = scratch_dir("kit_tool_runs");
    Program::fill(dir);
    std::vector<std::string> lines, notes;
    const auto make = [&] {
        lines.clear();
        notes.clear();
        return KitRun(
            KitFiles(dir / "game", false), "host0:/sub/eboot.bin", {"a"},
            [&](const std::string& l) { lines.push_back(l); }, [&](const std::string& l) { notes.push_back(l); });
    };
    const auto notice = [](std::uint32_t protocol, std::uint32_t state) {
        return from_kit(0x100, w({2 | 1 << 8, protocol, 0x01010000, 0x20000, 0xA000, state}));
    };
    const Bytes loader = notice(0x24000, 3);
    const auto news = [](std::uint32_t order, const Bytes& body) { return from_kit(0x24000, w({order << 8}) + body); };
    KitRun run = make();
    CHECK(run.packet(from_kit(0x100, w({2 | 1 << 8, 0x24000, 0, 0, 0, 0}))).empty() && !run.kill());
    // What the program needs is there and waits to be started: text, files, loader.
    for (const auto& [protocol, state] :
         {std::pair{0x80030000u, 1u}, std::pair{0x11100u, 5u}, std::pair{0x24000u, 1u}}) {
        const std::vector<Bytes> start = run.packet(notice(protocol, state));
        CHECK(start.size() == 1 && deci4p::protocol(start[0]) == 0x100 && start[0][16] == 0 && start[0][17] == 4 &&
              rd32(start[0], 20) == protocol);
    }
    CHECK(run.packet(notice(0x28000, 1)).empty() && run.packet(notice(0x11100, 7)).empty());
    const std::vector<Bytes> asked = run.packet(loader);
    CHECK(asked.size() == 1 && asked[0] == start_program("host0:/sub/eboot.bin", {"a"}, "host0:/sub/"));
    CHECK(run.packet(loader).empty());  // once
    // The kit is not up yet.
    CHECK(!run.wants_again() && run.packet(news(1, w({0x30083}))).empty() && run.wants_again() && !run.wants_again() &&
          !run.result());
    CHECK(run.packet(news(1, w({0, 0x10005, 0}))).empty() && run.kill() == end_program(0x10005));
    // It asks for its files, and prints.
    Bytes ask = from_kit(0x11100, w({14, 1}) + n("hello.txt"));
    const std::vector<Bytes> state = run.packet(ask);
    CHECK(state.size() == 1 && rd32(state[0], 24) == 0 && rd64(state[0], 44) == 5);
    run.packet(from_kit(0x80030000, w({0x1000, 0x10005, 0, 0, 0, 0, 2}) + Bytes({'h', 'i'})));
    CHECK(lines.empty());
    run.packet(news(0x81, w({0x20007, 0, 0, 0})));  // another one's end
    CHECK(!run.result());
    run.packet(news(0x81, w({0x10005, 42, 0, 0})));
    CHECK(run.result() == 42 && lines == std::vector<std::string>{"[process 10005] hi"} && notes.size() == 2 &&
          !run.kill());
    // A kit that was up before the PC came: it repeats what it speaks, and no order has an answer.
    KitRun late = make();
    CHECK(late.packet(notice(0x11100, 5)).size() == 1 && late.packet(notice(0x24000, 1)).size() == 1);
    CHECK(late.packet(notice(0x11100, 5)).size() == 1);
    const std::vector<Bytes> last = late.packet(notice(0x24000, 1));
    CHECK(last.size() == 2 && last[0] == deci4p::start_order(0x24000) && last[1] == asked[0]);
    // Refused; killed.
    KitRun refused = make();
    refused.packet(notice(0x11100, 7));
    refused.packet(loader);
    refused.packet(news(1, w({0x3000B})));
    CHECK(refused.result() == 1 && notes.size() == 1 && notes[0].find("0x3000b") != std::string::npos);
    KitRun killed = make();
    CHECK(killed.packet(loader).empty());  // not without its files
    CHECK(killed.packet(notice(0x11100, 7)).size() == 1);
    killed.packet(loader);
    killed.packet(news(1, w({0, 0x10005, 0})));
    killed.packet(news(0x82, w({0x10005, 0, 0})));
    CHECK(killed.result() == 1);
}

}  // namespace

void register_kit_tests(std::map<std::string, std::function<void()>>& tests) {
    tests["drfp_reads"] = drfp_reads;
    tests["drfp_pieces"] = drfp_pieces;
    tests["drfp_stays_inside"] = drfp_stays_inside;
    tests["drfp_writes"] = drfp_writes;
    tests["drfp_read_only"] = drfp_read_only;
    tests["drfp_directories"] = drfp_directories;
    tests["drfp_unknown_code"] = drfp_unknown_code;
    tests["loadp_spawn_packet"] = loadp_spawn_packet;
    tests["kit_tool_runs"] = kit_tool_runs;
}
