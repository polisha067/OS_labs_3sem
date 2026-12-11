#include "worker.hpp"

#include <csignal>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

namespace {
volatile std::sig_atomic_t interrupted = 0;
constexpr auto timeout = std::chrono::seconds(1);
constexpr auto searchTimeout = std::chrono::seconds(30);

void interrupt(int) { interrupted = 1; }

struct SessionDirectory {
    char path[sizeof "/tmp/os-lab6-XXXXXX"] = "/tmp/os-lab6-XXXXXX";

    SessionDirectory() {
        if (!mkdtemp(path))
            throw std::runtime_error(std::strerror(errno));
    }

    ~SessionDirectory() {
        std::error_code error;
        std::filesystem::remove_all(path, error);
    }
};

struct Node {
    int id;
    std::size_t address;
    pid_t pid = 0;
    Node *left = nullptr;
    Node *right = nullptr;
};

struct Position {
    Node **link; // The root pointer or a parent's left/right pointer.
    Node *parent = nullptr;
    Route route{0};
    bool available = true;
};

struct Request {
    int id;
    bool ping;
    Clock::time_point deadline;
};

struct SearchInput {
    int id;
    std::optional<std::string> text;
};

void stop(Node &node) {
    if (node.pid == 0)
        return;
    kill(node.pid, SIGKILL);
    while (waitpid(node.pid, nullptr, 0) == -1 && errno == EINTR) {
    }
    node.pid = 0;
}

// All IDs in left are smaller than all IDs in right. Keep a live root when
// possible.
Node *join(Node *left, Node *right) {
    if (!left)
        return right;
    if (!right)
        return left;
    if (left->pid == 0 && right->pid != 0) {
        right->left = join(left, right->left);
        return right;
    }
    left->right = join(left->right, right);
    return left;
}

class Manager {
  public:
    explicit Manager(const char *executable) : executable(executable) {}

    ~Manager() {
        for (auto &entry : nodes)
            stop(entry.second);
    }

    void run() {
        std::string buffer;
        bool reading = true;
        while (!interrupted && (reading || !requests.empty())) {
            bool ready = network.poll(50, reading ? STDIN_FILENO : -1);
            receiveReplies();
            if (!ready || interrupted)
                continue;

            char chunk[16384];
            auto count = read(STDIN_FILENO, chunk, sizeof chunk);
            if (count == -1 && errno == EINTR)
                continue;
            if (count == -1)
                throw std::runtime_error(std::strerror(errno));
            if (count == 0) {
                reading = false;
                if (!buffer.empty())
                    readLine(std::move(buffer));
                if (search) {
                    std::cout << "Error:" << search->id
                              << ": Invalid parameters\n";
                    search.reset();
                }
                continue;
            }

            const auto previousSize = buffer.size();
            buffer.append(chunk, static_cast<std::size_t>(count));
            std::size_t start = 0;
            auto end = buffer.find('\n', previousSize);
            while (end != std::string::npos && !interrupted) {
                readLine(buffer.substr(start, end - start));
                receiveReplies();
                start = end + 1;
                end = buffer.find('\n', start);
            }
            buffer.erase(0, start);
        }
    }

  private:
    Position find(int id) {
        Position position{&root};
        while (auto *node = *position.link) {
            position.route.push_back(node->address);
            if (node->pid == 0) {
                position.available = false;
            }
            if (node->id == id)
                break;
            position.parent = node;
            position.link = id < node->id ? &node->left : &node->right;
        }
        return position;
    }

    void reap() {
        pid_t pid;
        while ((pid = waitpid(-1, nullptr, WNOHANG)) > 0) {
            for (auto &entry : nodes) {
                auto &node = entry.second;
                if (node.pid == pid) {
                    node.pid = 0;
                    break;
                }
            }
        }
    }

    static void printReply(const Request &request, const std::string &body) {
        if (request.ping) {
            std::cout << (body == "pong" ? "Ok: 1\n" : "Ok: 0\n");
        } else if (body.empty()) {
            std::cout << "Error:" << request.id << ": Node is unavailable\n";
        } else if (body.compare(0, 2, "ok") == 0) {
            std::cout << "Ok:" << request.id << ':'
                      << std::string_view(body).substr(2) << '\n';
        } else {
            std::cout << "Error:" << request.id << ": Invalid parameters\n";
        }
    }

    bool receiveReplies(std::uint64_t probe = 0) {
        bool answered = false;
        while (auto message = network.receive()) {
            if (!message->reply || message->hop != 0 ||
                message->route.front() != 0)
                continue;
            if (message->number == probe && message->body == "pong")
                answered = true;
            auto it = requests.find(message->number);
            if (it != requests.end()) {
                printReply(it->second, message->body);
                requests.erase(it);
            }
        }

        reap();
        const auto now = Clock::now();
        for (auto it = requests.begin(); it != requests.end();) {
            if (it->second.deadline <= now || !find(it->second.id).available) {
                printReply(it->second, "");
                it = requests.erase(it);
            } else {
                ++it;
            }
        }
        return answered;
    }

    bool probe(int id, const Route &route) {
        const auto number = nextRequest++;
        if (!find(id).available ||
            !network.send({number, route, 1, false, "ping"}))
            return false;
        const auto deadline = Clock::now() + timeout;
        while (!interrupted && find(id).available && Clock::now() < deadline) {
            network.poll(50);
            if (receiveReplies(number))
                return true;
        }
        return false;
    }

    void create(int id, std::optional<int> parent) {
        auto position = find(id);
        if (*position.link) {
            std::cout << "Error: Already exists\n";
            return;
        }

        const int expectedParent = position.parent ? position.parent->id : -1;
        if (parent && *parent != expectedParent) {
            if (nodes.count(*parent) == 0)
                std::cout << "Error: Parent not found\n";
            else
                std::cout << "Error: Invalid parent for this position\n";
            return;
        }
        if (position.parent && !probe(expectedParent, position.route)) {
            std::cout << "Error: Parent is unavailable\n";
            return;
        }

        auto &node = nodes.emplace(id, Node{id, nextAddress++}).first->second;
        char option[] = "--worker";
        auto address = std::to_string(node.address);
        char *args[] = {executable.data(), option, session.path, address.data(),
                        nullptr};
        const int error = posix_spawnp(&node.pid, executable.c_str(), nullptr,
                                       nullptr, args, environ);
        if (error != 0) {
            nodes.erase(id);
            std::cout << "Error: Cannot start node (" << std::strerror(error)
                      << ")\n";
            return;
        }

        *position.link = &node;
        position.route.push_back(node.address);
        if (!probe(id, position.route) || node.pid == 0) {
            stop(node);
            removeSocket(node.address);
            *position.link = nullptr;
            nodes.erase(id);
            std::cout << "Error: Node did not start\n";
        } else {
            std::cout << "Ok: " << node.pid << '\n';
        }
    }

    void removeSocket(std::size_t address) {
        std::error_code error;
        std::filesystem::remove(
            std::string(session.path) + '/' + std::to_string(address), error);
    }

    void remove(const Position &position) {
        // Let commands finish on their old routes before changing the tree.
        while (!requests.empty() && !interrupted) {
            network.poll(50);
            receiveReplies();
        }
        if (interrupted)
            return;
        auto *node = *position.link;
        const int id = node->id;
        if (!probe(id, position.route)) {
            std::cout << "Error: Node is unavailable\n";
            return;
        }

        stop(*node);
        removeSocket(node->address);
        *position.link = join(node->left, node->right);
        nodes.erase(id);
        std::cout << "Ok\n";
    }

    void sendRequest(int id, bool ping, std::string body) {
        auto position = find(id);
        if (!*position.link) {
            if (ping) {
                std::cout << "Error: Not found\n";
            } else {
                std::cout << "Error:" << id << ": Not found\n";
            }
            return;
        }

        const Request request{id, ping,
                              Clock::now() + (ping ? timeout : searchTimeout)};
        const auto number = nextRequest++;
        if (position.available &&
            network.send({number, std::move(position.route), 1, false,
                          std::move(body)})) {
            requests.emplace(number, request);
        } else {
            printReply(request, "");
        }
    }

    void readLine(std::string line) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (!search) {
            command(line);
        } else if (!search->text) {
            search->text = std::move(line);
        } else {
            auto body = std::move(*search->text);
            body += '\n';
            body += line;
            sendRequest(search->id, false, std::move(body));
            search.reset();
        }
    }

    void command(const std::string &line) {
        std::istringstream input(line);
        std::string name, idText, extra;
        if (!(input >> name))
            return;
        if (name != "create" && name != "remove" && name != "exec" &&
            name != "ping") {
            std::cout << "Error: Unknown command\n";
            return;
        }

        int id;
        if (!(input >> idText) || !parseInteger(idText, id)) {
            std::cout << "Error: Invalid node ID\n";
            return;
        }

        if (name == "create") {
            std::optional<int> parent;
            if (input >> extra) {
                int value;
                if (!parseInteger(extra, value) || input >> extra) {
                    std::cout << "Error: Invalid parameters\n";
                    return;
                }
                parent = value;
            }
            create(id, parent);
            return;
        }

        if (input >> extra) {
            if (name == "exec")
                std::cout << "Error:" << id << ": Invalid parameters\n";
            else
                std::cout << "Error: Invalid parameters\n";
            return;
        }
        if (name == "exec") {
            search = SearchInput{id, std::nullopt};
            return;
        }

        if (name == "ping") {
            sendRequest(id, true, "ping");
            return;
        }

        auto position = find(id);
        if (*position.link) {
            remove(position);
        } else {
            std::cout << "Error: Not found\n";
        }
    }

    SessionDirectory session;
    Network network{session.path, 0};
    std::string executable;
    std::map<int, Node> nodes;
    Node *root = nullptr;
    std::map<std::uint64_t, Request> requests;
    std::optional<SearchInput> search;
    std::size_t nextAddress = 1;
    std::uint64_t nextRequest = 1;
};
} // namespace

int main(int argc, char *argv[]) {
    try {
        if (argc == 4 && std::string(argv[1]) == "--worker") {
            std::size_t address;
            if (!parseInteger(argv[3], address) || address == 0)
                return 1;
            runWorker(argv[2], address);
        } else if (argc == 1) {
            std::cout << std::unitbuf;
            std::signal(SIGINT, interrupt);
            std::signal(SIGTERM, interrupt);
            Manager(argv[0]).run();
        } else {
            std::cerr << "Usage: " << argv[0] << '\n';
            return 1;
        }
    } catch (const std::exception &error) {
        std::cerr << "Error: " << error.what() << '\n';
        return 1;
    }
}
