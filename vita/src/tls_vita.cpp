#include <drivers/network/tls.h>

namespace eka2l1::drivers {

struct tls_session::implementation {};

tls_session::tls_session()
    : impl_(std::make_unique<implementation>()) {}

tls_session::~tls_session() = default;

bool is_local_tls_address(const std::string &) {
    return false;
}

bool tls_session::configure(
    const std::string &, const std::string &) {
    return false;
}

int tls_session::handshake() {
    return static_cast<int>(tls_result::failed);
}

int tls_session::read(std::uint8_t *, std::size_t) {
    return static_cast<int>(tls_result::failed);
}

int tls_session::write(const std::uint8_t *, std::size_t) {
    return static_cast<int>(tls_result::failed);
}

int tls_session::close_notify() {
    return static_cast<int>(tls_result::invalid_state);
}

bool tls_session::feed(const std::uint8_t *, std::size_t) {
    return false;
}

void tls_session::transport_closed() {}

std::size_t tls_session::drain(std::uint8_t *, std::size_t) {
    return 0;
}

std::size_t tls_session::pending_output() const {
    return 0;
}

std::string tls_session::protocol() const {
    return {};
}

std::uint16_t tls_session::cipher_suite() const {
    return 0;
}

std::vector<std::uint8_t> tls_session::peer_certificate() const {
    return {};
}

std::string tls_session::error() const {
    return "TLS is not supported in Vita Core Preview";
}

}
