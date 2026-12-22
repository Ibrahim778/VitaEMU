// vitaemu: runs the emulated console. So far: the security processor, from the first
// loader's hand-over into second_loader.
#ifdef _MSC_VER
#ifdef _MSC_VER
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif
#include <crtdbg.h>
#include <cstdlib>
#endif
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "boot/install.h"
#include "console/console.h"
#include "firmware/installer.h"
#include "firmware/keys.h"
#include "firmware/keys_page.h"
#include "machine/run_command.h"

using namespace vitaemu;

namespace {

void usage() {
    std::fprintf(
        stderr,
        "usage:\n"
        "  vitaemu run --console <dir> (--image <file> | --pup <PUP> --overlay <file>)\n"
        "              [--keys <dir>] [--trace <channels>] [--max-instructions <n>] [--arm-script]\n"
        "\n"
        "run    starts the security processor where its boot ROM would hand over to\n"
        "       second_loader, and runs until the program stops, sleeps for good, or reaches\n"
        "       hardware the emulator does not have yet. Exit status 0 means second_loader\n"
        "       reported success (the ARM released to run the kernel boot loader).\n"
        "--arm-script goes on from there with a stand-in for the ARM: it resets the security\n"
        "       processor, has secure_kernel loaded, and sends it one request. Exit status 0\n"
        "       then means secure_kernel started, answered with success and waits for more.\n"
        "--image is an eMMC image made by `vitaemu-fw install --image`; --pup with --overlay\n"
        "       rebuilds the storage from the update and applies the overlay file.\n"
        "--trace prints device activity as it happens: any of mmio, uart, mailbox, emmc,\n"
        "       syscon, event, separated by commas. Key material is never printed.\n"
        "--keys names the directory with the sceutils key files and keys_page.txt.\n"
        "       Without it, VITAEMU_KEYS is used.\n");
}

using Options = std::map<std::string, std::string>;

const std::string& need(const Options& options, const char* name) {
    const auto it = options.find(name);
    if (it == options.end())
        throw std::runtime_error(std::string("missing --") + name);
    return it->second;
}

std::string key_dir(const Options& options) {
    std::string dir = options.count("keys") ? options.at("keys") : "";
    if (dir.empty())
        if (const char* env = std::getenv("VITAEMU_KEYS"))
            dir = env;
    if (dir.empty())
        throw std::runtime_error("no key directory: pass --keys <dir> or set VITAEMU_KEYS");
    return dir;
}

int run(const Options& options) {
    const Console console = Console::load(need(options, "console"));
    const std::filesystem::path keys_at = key_dir(options);
    const MachineKeys keys = machine_keys_from(KeysPage::load(keys_at / "keys_page.txt"));

    RunRequest request;
    if (const auto it = options.find("trace"); it != options.end())
        request.trace = parse_trace_channels(it->second);
    if (const auto it = options.find("max-instructions"); it != options.end()) {
        char* end = nullptr;
        request.max_instructions = std::strtoull(it->second.c_str(), &end, 0);
        if (it->second.empty() || *end != 0 || request.max_instructions == 0)
            throw std::runtime_error("--max-instructions takes a number greater than 0");
    }
    request.arm_script = options.count("arm-script") != 0;
    request.out = [](const std::string& line) {
        std::printf("%s\n", line.c_str());
        std::fflush(stdout);
    };

    std::shared_ptr<BlockDevice> storage;
    if (options.count("image") && !options.count("pup") && !options.count("overlay")) {
        storage = FileBlockDevice::open(options.at("image"), false);
    } else if (options.count("pup") && options.count("overlay") && !options.count("image")) {
        std::vector<std::string> warnings;
        const PupImages pup = unpack_pup_to_memory(options.at("pup"), KeyStore::load_sceutils_dir(keys_at.string(), &warnings));
        for (const auto& w : warnings)
            std::fprintf(stderr, "warning: %s\n", w.c_str());
        if (!pup.report.failures.empty()) {
            for (const auto& f : pup.report.failures)
                std::fprintf(stderr, "  - %s\n", f.c_str());
            throw std::runtime_error("the update could not be unpacked completely");
        }
        if (console.installed_version() != pup.version)
            throw std::runtime_error("this console does not have that firmware installed; run vitaemu-fw install first");
        std::error_code ec;
        if (!std::filesystem::exists(options.at("overlay"), ec))
            throw std::runtime_error("no overlay file " + options.at("overlay") +
                                     "; vitaemu-fw install with --overlay creates it");
        auto base = std::make_shared<MemoryBlockDevice>(required_sectors(pup));
        const InstallResult installed = write_firmware(pup, console, keys.loader, *base);
        storage = std::make_shared<OverlayBlockDevice>(base, options.at("overlay"), base_fingerprint(installed, console));
    } else {
        throw std::runtime_error("give --image <file>, or --pup <PUP> with --overlay <file>");
    }
    return run_second_loader(*storage, console, keys, request);
}

}  // namespace

int main(int argc, char** argv) {
#ifdef _MSC_VER
    // A failure ends with a message and an exit status, never a dialog box.
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);  // nor the system's own fault box
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    _set_error_mode(_OUT_TO_STDERR);
    for (int kind : {_CRT_WARN, _CRT_ERROR, _CRT_ASSERT}) {
        _CrtSetReportMode(kind, _CRTDBG_MODE_FILE);
        _CrtSetReportFile(kind, _CRTDBG_FILE_STDERR);
    }
#endif
    std::vector<std::string> positional;
    Options options;
    for (int i = 1; i < argc; i++) {
        if (std::strcmp(argv[i], "--arm-script") == 0) {
            options["arm-script"] = "";  // takes no value
        } else if (std::strncmp(argv[i], "--", 2) == 0 && argv[i][2] != 0) {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "error: %s needs a value\n", argv[i]);
                return 2;
            }
            options[argv[i] + 2] = argv[i + 1];
            i++;
        } else {
            positional.push_back(argv[i]);
        }
    }
    if (positional.size() != 1 || positional[0] != "run") {
        usage();
        return 2;
    }
    try {
        return run(options);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
}
