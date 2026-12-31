// An emulated console's identity: a directory of plain files, kept outside the
// repository. Everything in it is generated; console.json says which parts stand in
// for things only a real console has.
#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <vector>

#include "common/bytes.h"
#include "console/backup.h"
#include "console/idstorage.h"
#include "crypto/crypto.h"

namespace vitaemu {

inline constexpr std::size_t kNvsSize = 0xB60;
inline constexpr std::size_t kScratchpadSize = 0x100;
// Files, programs and a controller's buttons come from the PC through the communication processor,
// not over USB.
inline constexpr unsigned kKitPortSwitch = 195;
inline constexpr std::size_t kDipSwitchOffset = 0xE0;  // 32 bytes: eight words of switches
// Where second_loader reads the console's identity (docs/boot/idstorage.md).
inline constexpr std::uint16_t kPsCodeLeaf = 0x44, kOpenPsIdLeaf = 0x46;
inline constexpr std::size_t kPsCodeOffset = 0xA0, kOpenPsIdOffset = 0x128;

class Console {  // NOLINT(bugprone-exception-escape): MSVC's std::map allocates when moved
public:
    // The keyring slots a console owns, in the order keyring.bin stores them.
    static const std::vector<std::uint32_t>& owned_slots();

    static Console create(Random& random);
    // The same, but with the identity of the backup's console and, if it has them, what its QA
    // flags rest on, all as it was read. The keys are made here as for any other: a backup has none.
    static Console create_from(Random& random, const ConsoleBackup& backup);
    bool imported() const { return imported_; }
    // Makes a new console one from a shop, a European PCH-1004: product code 0x0105, its product type, and no word of a
    // communication processor, which it has not got. Its board is 0x00406000, with the same sub code as a kit's.
    void make_handheld();
    // A PTEL-1000, a kit for tests: a handheld's board and memory, and no communication processor either, but product code
    // 0x0102.
    void make_test_kit();
    // The same for a European VTE-1016, a PS TV, whose board is 0x00703030.
    void make_television();
    bool from_shop() const;   // built like one from a shop, as a test kit is too: no development kit, by its product code
    bool test_kit() const;
    bool television() const;  // a PS TV from a shop, by its product type
    // Sector 21 of the syscon's sealed storage, not encrypted; empty for a console without a QA
    // token. seal_console_data writes it.
    const Bytes& qa_record() const { return qa_record_; }
    // Throws FormatError naming the file that is missing, the wrong size or unreadable.
    static Console load(const std::filesystem::path& dir);
    void save(const std::filesystem::path& dir) const;
    // Writes only what an installation changes (idstorage, syscon storage, the chips'
    // firmware, console.json) into an existing console directory. The keys are written
    // once, by save, and never again: losing them would make the console's storage
    // unreadable for good.
    void save_state(const std::filesystem::path& dir) const;
    // Only what the syscon holds: its storage, its scratchpad and its clock.
    void save_syscon(const std::filesystem::path& dir) const;

    // 32 bytes. Throws std::out_of_range for a slot the console does not own.
    ByteSpan slot(std::uint32_t id) const;
    IdStorage& idstorage() { return idstorage_; }
    const IdStorage& idstorage() const { return idstorage_; }
    Bytes& nvs() { return nvs_; }
    const Bytes& nvs() const { return nvs_; }
    // The syscon firmware of the update that was installed, as the update has it: its
    // blocks are encrypted. Empty for a console installed before VitaEMU ran it, or from an
    // update without one for this board.
    Bytes& syscon_update() { return syscon_update_; }
    const Bytes& syscon_update() const { return syscon_update_; }
    // The motion sensor chip's whole flash, its program and calibration (firmware/
    // motion_update.h). Empty for a console that has no chip: one installed before VitaEMU
    // had it. save_motion writes it, for when the chip has changed it.
    Bytes& motion_flash() { return motion_flash_; }
    const Bytes& motion_flash() const { return motion_flash_; }
    void save_motion(const std::filesystem::path& dir) const;
    // The version of the program that an update gave the development kit's communication
    // processor. None: the one the emulator's says it has.
    std::optional<std::uint32_t>& cp_firmware() { return cp_firmware_; }
    const std::optional<std::uint32_t>& cp_firmware() const { return cp_firmware_; }
    void save_cp(const std::filesystem::path& dir) const;
    // The syscon's scratchpad, a store of its own beside NVS.
    Bytes& scratchpad() { return scratchpad_; }
    const Bytes& scratchpad() const { return scratchpad_; }
    // The syscon's clock as the last run left it, and when that was. None for a console that
    // has kept no run yet: its battery is new.
    struct Clock {
        std::uint32_t half_seconds = 0;
        std::uint64_t stopped = 0;                  // on the PC's clock, in seconds since 1970
        std::uint32_t at(std::uint64_t now) const;  // it went on in between
    };
    std::optional<Clock>& clock() { return clock_; }
    const std::optional<Clock>& clock() const { return clock_; }
    // DIP switch n (0-255), as second_loader reads the eight words of them from the
    // scratchpad: bit n & 31 of the little-endian word at kDipSwitchOffset + 4 * (n >> 5)
    // (docs/boot/kbl-param.md). std::invalid_argument for n above 255, and from
    // set_dip_switch for 96-127: that word is the ASLR seed, which second_loader
    // replaces with a random number on every boot, so nothing set there would be seen.
    void set_dip_switch(unsigned n, bool on);
    static void set_switch(Bytes& scratchpad, unsigned n, bool on);  // the same, of a copy
    static void check_dip_switch_can_be_set(unsigned n);             // throws what set_dip_switch would
    bool dip_switch(unsigned n) const;
    // What the communication processor puts there before the kit starts: the time with and
    // without the difference its user has set, and its version and board. A console that
    // has never heard of one also gets the switches a CP is shipped with: development mode
    // and the memory size.
    static void give_cp_words(Bytes& scratchpad, std::uint32_t time, std::uint32_t seconds);
    // Development mode or release mode, as if its CP had been told so.
    void set_development_mode(bool on);
    bool development_mode() const;  // as it starts the next time
    // The kit does as a PS TV does, in development mode only (switch 152): it hears wireless controllers
    // and not its own buttons.
    bool plays_ps_tv() const;
    // The memory card that is a partition of the eMMC (bit 0 of the syscon's setting 0x486,
    // clear when it is used). Without it ux0 is a card in the slot, and there is none.
    void set_memory_card(bool on);
    bool memory_card() const;
    const RsaPrivateKey& smi_key() const { return smi_key_; }
    // 16 bytes each, fixed when the console is created.
    Bytes ps_code() const;
    Bytes open_psid() const;

    std::uint32_t installed_version() const { return installed_version_; }  // 0: nothing installed
    // Rewrites the SMI leaf. The version sector of the syscon's storage is sealed by
    // seal_console_data (console/console_data.h).
    void set_installed_version(std::uint32_t fw, const SmiKeys& keys);

    // SHA-256 of the keyring: identifies the console without revealing anything in it.
    Bytes fingerprint() const;

private:
    Console() = default;
    Bytes keyring_bytes() const;
    std::map<std::uint32_t, Bytes> slots_;
    IdStorage idstorage_;
    Bytes nvs_;
    Bytes scratchpad_;
    std::optional<Clock> clock_;
    Bytes syscon_update_;
    Bytes motion_flash_;
    std::optional<std::uint32_t> cp_firmware_;
    RsaPrivateKey smi_key_;
    std::uint32_t installed_version_ = 0;
    bool imported_ = false;
    Bytes qa_record_;
};

}  // namespace vitaemu
