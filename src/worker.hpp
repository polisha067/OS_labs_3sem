#pragma once

#include "transport.hpp"

#include <charconv>
#include <deque>
#include <future>
#include <string_view>

template <typename Integer>
bool parseInteger(std::string_view text, Integer& value) {
    if (text.empty()) return false;
    if (text.front() == '+') {
        text.remove_prefix(1);
        if (text.empty() || text.front() < '0' || text.front() > '9') return false;
    }
    const auto end = text.data() + text.size();
    const auto result = std::from_chars(text.data(), end, value);
    return result.ec == std::errc{} && result.ptr == end;
}

inline std::string searchSubstring(const std::string& body) {
    const auto newline = body.find('\n');
    if (newline == std::string::npos || newline > 100'000'000) {
        return "error";
    }

    const std::string_view text(body.data(), newline);
    const auto pattern = std::string_view(body).substr(newline + 1);
    if (text.find_first_not_of(
            "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789")
        != std::string_view::npos) {
        return "error";
    }

    std::string positions;
    auto index = text.find(pattern);
    while (index != std::string_view::npos) {
        if (!positions.empty()) {
            positions += ';';
        }
        positions += std::to_string(index);
        index = text.find(pattern, index + 1);
    }

    return positions.empty() ? "ok -1" : "ok" + positions;
}

inline void runWorker(const std::string& directory, std::size_t address) {
    Network network(directory, address);
    std::deque<Message> searches;
    std::future<std::string> result;

    while (true) {
        // The search runs separately so ping and forwarding keep working.
        if (result.valid() && result.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready) {
            auto finished = std::move(searches.front());
            searches.pop_front();
            finished.body = result.get();
            finished.reply = true;
            --finished.hop;
            network.send(finished);
        }
        if (!result.valid() && !searches.empty()) {
            result = std::async(std::launch::async, searchSubstring, std::move(searches.front().body));
        }

        network.poll(result.valid() ? 10 : -1);
        auto message = network.receive();
        if (!message || message->hop == 0 || message->route[message->hop] != address) continue;

        if (!message->reply && message->hop + 1 == message->route.size()) {
            if (message->body != "ping") {
                searches.push_back(std::move(*message));
                continue;
            }
            message->body = "pong";
            message->reply = true;
        }

        if (message->reply) --message->hop;
        else ++message->hop;
        network.send(*message);
    }
}
