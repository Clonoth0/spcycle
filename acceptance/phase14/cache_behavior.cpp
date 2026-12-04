#include <behaviortree_cpp/blackboard.h>
#include <iostream>
#include <string>

using Board = BT::Blackboard;
static int destroyed = 0;
struct Marker {
    int value = 17;
    ~Marker() { ++destroyed; }
};
using Payload = std::shared_ptr<Marker>;

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    std::string operation = argv[1];
    auto ancestor = operation == "root_release" ? Board::create() : nullptr;
    auto board = Board::create(ancestor);
    board->set("ticket", std::make_shared<Marker>());
    bool identity = false, read = false, write = false, live = false, released = false;
    if (operation == "navigation_release" || operation == "root_release") {
        auto child = Board::create(board);
        if (operation == "root_release") {
            identity = child->rootBlackboard() == ancestor.get();
        } else {
            identity = child->parent() == board;
        }
        std::weak_ptr<Board> observed = board;
        read = board->get<Payload>("ticket")->value == 17;
        board->get<Payload>("ticket")->value = 23;
        write = board->get<Payload>("ticket")->value == 23;
        live = !observed.expired() && destroyed == 0;
        board.reset();
        released = observed.expired();
    } else {
        std::weak_ptr<Board::Entry> observed = board->getEntry("ticket");
        if (operation == "locked_release") {
            auto view = board->getAnyLocked("ticket");
            auto owner = observed.lock();
            identity = owner && view && view.get() == &owner->value;
            if (view) {
                read = view->cast<Payload>()->value == 17;
                view->cast<Payload>()->value = 23;
            }
        } else {
            if (operation != "creation_release" && operation != "lookup_release") return 2;
            auto entry = board->getEntry("ticket");
            identity = entry && entry == observed.lock();
            read = entry && entry->value.cast<Payload>()->value == 17;
            if (entry) entry->value.cast<Payload>()->value = 23;
        }
        write = board->get<Payload>("ticket")->value == 23;
        live = !observed.expired() && destroyed == 0;
        if (operation == "lookup_release") board->unset("ticket");
        else board.reset();
        released = observed.expired();
    }
    std::cout << "{\"identity\":" << identity << ",\"read\":" << read
              << ",\"write\":" << write << ",\"live_before\":" << live
              << ",\"released_at_deadline\":" << released
              << ",\"destructors_at_deadline\":" << destroyed << "}\n";
}
