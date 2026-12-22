#pragma once

#include <boost/asio/io_context.hpp>

namespace lol::app {

// A context that can let go of its coroutines before it goes itself: a frame still suspended when
// the threads have ended holds the client, the caches and the tools, which its owner destroys
// first.
struct IoContext : boost::asio::io_context { // not final: asio derives from it

    void drop_pending() { shutdown(); }
};

} // namespace lol::app
