#include "host/kit/kit_run.h"

#include <cstdio>
#include <utility>

#include "host/kit/kit_loader.h"
#include "hw/devkit/deci4p.h"

namespace vitaemu {

namespace {
constexpr std::uint32_t kLoader = 0x24000, kFiles = 0x11100;
constexpr std::uint32_t kNotYet = 0x30083;  // the application manager is not there
std::string number(std::uint32_t process) {
    char text[16];
    std::snprintf(text, sizeof text, "%x", static_cast<unsigned>(process));
    return text;
}
}  // namespace

KitRun::KitRun(KitFiles files, std::string program, std::vector<std::string> arguments, Line line, Line note)
    : files_(std::move(files)), program_(std::move(program)), arguments_(std::move(arguments)), note_(std::move(note)), text_(std::move(line)) {}

Bytes KitRun::start() const { return start_program(program_, arguments_, program_.substr(0, program_.rfind('/') + 1)); }

std::optional<Bytes> KitRun::kill() const {
    if (!process_ || result_)
        return std::nullopt;
    return end_program(*process_);
}

std::vector<Bytes> KitRun::packet(ByteSpan p) {
    if (KitFiles::is_request(p))
        return files_.answer(p);
    std::vector<Bytes> out;
    if (std::optional<Bytes> text = start_text(p))
        out.push_back(std::move(*text));
    if (const std::optional<deci4p::Notice> notice = deci4p::notice(p); notice && (notice->protocol == kLoader || notice->protocol == kFiles)) {
        (notice->protocol == kLoader ? loader_started_ : files_started_) = notice->started;
        if (notice->there && !notice->started)
            out.push_back(deci4p::start_order(notice->protocol));
        if (!asked_ && files_started_ && loader_started_) {
            asked_ = true;
            out.push_back(start());
        }
    }
    text_.packet(p);
    const std::optional<LoaderNews> news = loader_news(p);
    if (!news || !asked_ || result_)
        return out;
    using Kind = LoaderNews::Kind;
    switch (news->kind) {
    case Kind::Started:
        process_ = news->process;
        note_("started as process " + number(*process_));
        break;
    case Kind::NotStarted:
        if (news->value == kNotYet) {
            again_ = true;
            break;
        }
        note_("not started: " + loader_error(news->value));
        result_ = 1;
        break;
    case Kind::NotKilled: note_("not ended: " + loader_error(news->value)); break;
    case Kind::Ended:
    case Kind::Killed:
        if (!process_ || news->process != *process_)
            break;
        text_.flush();
        note_(news->kind == Kind::Killed ? std::string("killed") : "ended with " + std::to_string(static_cast<std::int32_t>(news->value)));
        result_ = news->kind == Kind::Killed ? 1 : static_cast<int>(news->value);
        break;
    }
    return out;
}

}  // namespace vitaemu
