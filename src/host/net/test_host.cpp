#include "host/net/test_host.h"

#include <algorithm>
#include <string>

namespace vitaemu::net {

namespace {

constexpr std::size_t kLongestRequest = 4096;

constexpr char kPage[] =
    "<!DOCTYPE html>\n"
    "<html lang=\"en\">\n"
    "<head><meta charset=\"utf-8\"><title>VitaEMU test host</title></head>\n"
    "<body>\n"
    "<h1>VitaEMU test host</h1>\n"
    "<p>The connection works.</p>\n"
    "<p>This page comes from the test host inside VitaEMU, test.vitaemu. Nothing left the program to fetch it.</p>\n"
    "</body>\n"
    "</html>\n";

std::string response(const std::string& status, const std::string& body, bool head, const std::string& more = {}) {
    return "HTTP/1.1 " + status +
           "\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: " + std::to_string(body.size()) + "\r\n" +
           more + "Connection: close\r\n\r\n" + (head ? std::string() : body);
}

std::string error(const std::string& status, bool head, const std::string& more = {}) {
    return response(status,
                    "<!DOCTYPE html>\n<html><head><title>" + status + "</title></head><body><h1>" + status +
                        "</h1></body></html>\n",
                    head, more);
}

// The answer to a request, of which only the first line matters.
std::string answer(const std::string& request) {
    const std::string line = request.substr(0, request.find_first_of("\r\n"));
    const std::size_t first = line.find(' ');
    const std::size_t second = first == std::string::npos ? first : line.find(' ', first + 1);
    if (first == 0 || second == std::string::npos)
        return error("400 Bad Request", false);
    const std::string method = line.substr(0, first);
    const std::string version = line.substr(second + 1);
    std::string target = line.substr(first + 1, second - first - 1);
    const bool head = method == "HEAD";
    // A whole address, as sent to a proxy, names the same page.
    if (target.starts_with("http://"))
        target.erase(0, std::min(target.find('/', 7), target.size()));
    if ((version != "HTTP/1.0" && version != "HTTP/1.1") || target.empty() || target[0] != '/')
        return error("400 Bad Request", head);
    if (method != "GET" && !head)
        return error("405 Method Not Allowed", false, "Allow: GET, HEAD\r\n");
    if (target.substr(0, target.find('?')) != "/")
        return error("404 Not Found", head);
    return response("200 OK", kPage, head);
}

class TestHost : public Outside::Stream {
public:
    State state() override { return State::Open; }

    std::size_t send(ByteSpan data) override {
        if (!done_) {
            const std::size_t room = kLongestRequest - request_.size();
            request_.append(data.begin(), data.begin() + static_cast<std::ptrdiff_t>(std::min(room, data.size())));
            // The headers end with an empty line.
            if (request_.find("\r\n\r\n") != std::string::npos || request_.find("\n\n") != std::string::npos) {
                reply(answer(request_));
            } else if (request_.size() == kLongestRequest) {
                reply(error("400 Bad Request", false));
            }
        }
        return data.size();  // what follows a request is not read
    }

    std::size_t receive(Bytes& in, std::size_t max) override {
        const std::size_t size = std::min(max, response_.size() - given_);
        const auto from = response_.begin() + static_cast<std::ptrdiff_t>(given_);
        in.insert(in.end(), from, from + static_cast<std::ptrdiff_t>(size));
        given_ += size;
        return size;
    }

    bool ended() override { return done_ && given_ == response_.size(); }

    void finish_sending() override {
        if (!done_)
            reply(request_.empty() ? std::string() : error("400 Bad Request", false));
    }

private:
    void reply(std::string response) {
        response_ = std::move(response);
        done_ = true;
    }

    std::string request_, response_;
    std::size_t given_ = 0;
    bool done_ = false;
};

}  // namespace

std::unique_ptr<Outside::Stream> open_test_host(std::uint16_t port) {
    if (port != 80)
        return {};
    return std::make_unique<TestHost>();
}

}  // namespace vitaemu::net
