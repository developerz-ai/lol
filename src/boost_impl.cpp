// The only TU that compiles the Asio and Beast implementations (BOOST_*_SEPARATE_COMPILATION):
// every other file includes the headers only, so a change elsewhere never recompiles them.
#include <boost/asio/impl/src.hpp>
#include <boost/asio/ssl/impl/src.hpp>
#include <boost/beast/src.hpp>
