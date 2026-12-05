#ifndef CONNECTION_H
#define CONNECTION_H

#include <atomic>
#include <functional>
#include <memory>


namespace utils {

struct connection_state {
    std::atomic<bool> _alive{true};
    std::uint64_t _id = 0;
    std::function<void()> _disconnect_fn;
};


class connection {
public:
    connection() = default;
    explicit connection(std::shared_ptr<connection_state> state) 
        : _state(std::move(state)) {}

    bool connected() const {
        return _state && _state->_alive.load(std::memory_order_acquire);
    }

    void disconnect() {
        if(!_state) return;
        auto s = std::move(_state);
        if(!s->_alive.exchange(false, std::memory_order_acq_rel))
            return;
        if(s->_disconnect_fn)
            s->_disconnect_fn();
    }

    std::uint64_t id() const {return _state ? _state->_id: 0;}
private:
    std::shared_ptr<connection_state> _state;
};

class scoped_connection {
public:
    scoped_connection() = default;
    explicit scoped_connection(connection c) : _conn(std::move(c)) {}
    scoped_connection(const scoped_connection&) = delete;
    scoped_connection& operator=(const scoped_connection&) = delete;
    scoped_connection(scoped_connection&& o) noexcept : _conn(std::move(o._conn)) {}
    scoped_connection& operator=(scoped_connection&& o) noexcept {
        if(this != &o) {
            disconnect();
            _conn = std::move(o._conn);
        }
        return *this;
    }
    ~scoped_connection() {disconnect();}

    void disconnect() {_conn.disconnect();}
    bool connected() const {return _conn.connected();}
    connection release() {return std::move(_conn);}
private:
    connection _conn;
};

namespace detail {

struct signal_connecter {
    template<class Sig, class...A> 
    static connection connect(Sig& s, A&&... a) {
        return s.connect(std::forward<A>(a)...);
    }
};


}

}

#endif