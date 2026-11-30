#ifndef CONNECTION_H
#define CONNECTION_H

#include <atomic>
#include <functional>


namespace utils {

struct connecion_state {
    std::atomic<bool> _alive{true};
    std::uint64_t _id = 0;
    std::function<void()> _disconnect_fn;
};


class connection {

};

}

#endif