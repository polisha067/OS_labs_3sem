#pragma once

#include <zmq.h>

#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using Clock = std::chrono::steady_clock;
using Route = std::vector<std::size_t>;

struct Message {
    std::uint64_t number;
    Route route;
    std::size_t hop = 1;
    bool reply = false;
    std::string body;
};

class Network {
public:
    Network(const std::string& directory, std::size_t address)
        : directory(directory) {
        if (!context) throw error("zmq_ctx_new");
        inbox = makeSocket(ZMQ_PULL);
        if (zmq_bind(inbox.get(), endpoint(address).c_str()) == -1) {
            throw error("zmq_bind");
        }
    }

    // When an input descriptor is passed, watch both the message queue and stdin.
    bool poll(int timeout, int input = -1) {
        zmq_pollitem_t items[] = {{inbox.get(), 0, ZMQ_POLLIN, 0},
                                  {nullptr, input, ZMQ_POLLIN, 0}};
        if (zmq_poll(items, input == -1 ? 1 : 2, timeout) == -1 && zmq_errno() != EINTR) {
            throw error("zmq_poll");
        }
        return items[1].revents != 0;
    }

    bool send(const Message& message) {
        std::size_t address = message.route[message.hop];
        auto now = Clock::now();
        for (auto it = links.begin(); it != links.end();) {
            if (now - it->second.used > std::chrono::seconds(5)) it = links.erase(it);
            else ++it;
        }

        auto it = links.find(address);
        if (it == links.end()) {
            Handle socket = makeSocket(ZMQ_PUSH);
            if (zmq_connect(socket.get(), endpoint(address).c_str()) == -1) return false;
            it = links.emplace(address, Link{std::move(socket), now}).first;
        }
        it->second.used = now;

        std::ostringstream output;
        output << message.number << ' ' << message.hop << ' ' << message.reply
               << ' ' << message.route.size();
        for (auto node : message.route) output << ' ' << node;
        output << '\n';
        auto bytes = output.str();
        bytes += message.body;
        return zmq_send(it->second.socket.get(), bytes.data(), bytes.size(), ZMQ_DONTWAIT) >= 0;
    }

    std::optional<Message> receive() {
        Frame frame;
        if (zmq_msg_recv(&frame.data, inbox.get(), ZMQ_DONTWAIT) == -1) {
            if (zmq_errno() == EAGAIN || zmq_errno() == EINTR) return std::nullopt;
            throw error("zmq_msg_recv");
        }

        const auto* bytes = static_cast<const char*>(zmq_msg_data(&frame.data));
        const std::string_view data(bytes, zmq_msg_size(&frame.data));
        const auto newline = data.find('\n');
        if (newline == std::string_view::npos) return std::nullopt;

        std::istringstream input(std::string(data.substr(0, newline)));
        Message message{};
        std::size_t length;
        if (!(input >> message.number >> message.hop >> message.reply >> length)
            || length < 2 || length > newline / 2 || message.hop >= length) {
            return std::nullopt;
        }

        message.route.resize(length);
        for (auto& node : message.route) {
            if (!(input >> node)) return std::nullopt;
        }
        message.body = data.substr(newline + 1);
        return message;
    }

private:
    using Handle = std::unique_ptr<void, int (*)(void*)>;

    struct Link {
        Handle socket;
        Clock::time_point used;
    };

    struct Frame {
        zmq_msg_t data;
        Frame() {
            if (zmq_msg_init(&data) == -1) throw error("zmq_msg_init");
        }
        ~Frame() { zmq_msg_close(&data); }
    };

    static std::runtime_error error(const char* action) {
        return std::runtime_error(std::string(action) + ": " + zmq_strerror(zmq_errno()));
    }

    std::string endpoint(std::size_t address) const {
        return "ipc://" + directory + '/' + std::to_string(address);
    }

    Handle makeSocket(int type) {
        Handle socket(zmq_socket(context.get(), type), zmq_close);
        if (!socket) throw error("zmq_socket");
        const int linger = 0;
        if (zmq_setsockopt(socket.get(), ZMQ_LINGER, &linger, sizeof linger) == -1) {
            throw error("ZMQ_LINGER");
        }
        return socket;
    }

    std::string directory;
    Handle context{zmq_ctx_new(), zmq_ctx_term};
    Handle inbox{nullptr, zmq_close};
    std::map<std::size_t, Link> links;
};
