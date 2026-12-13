#include "probe.hpp"
#include <boost/signals2.hpp>

void exercise() {
    auto ticket = std::make_shared<Ticket>();
    OBSERVE(ticket);
    int visits = 0;
    int writes = 0;
    boost::signals2::signal<void()> signal;
    std::function<void()> writer = [ticket, &writes] {
        ++writes;
        ticket->link = ticket;
    };
#if defined(REMOVE)
    std::function<void()> cancel = [&signal, &visits] {
        ++visits;
        signal.disconnect_all_slots();
    };
#ifdef WRITER_FIRST
    signal.connect(writer);
    signal.connect(cancel);
#else
    signal.connect(cancel);
    signal.connect(writer);
#endif
#else
    std::function<void()> install = [&signal, &writer, &visits] {
        ++visits;
        signal.connect(writer);
    };
    signal.connect(install);
#endif
    signal();
    SAMPLE(visits, writes);
#ifndef ONE_EMISSION
    signal();
#endif
    SAMPLE(visits, writes);
}

int main() {
    exercise();
    AFTER_RETURN();
}
