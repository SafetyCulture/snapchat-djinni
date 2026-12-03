#include "djinni_support.hpp"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <new>
#include <stdexcept>
#include <string>

namespace {

// An allocation of this size or larger fails, so the check can make the copy of one message fail. 0 turns it off.
std::atomic<std::size_t> failFrom{0};

bool expect(const char* name, bool ok, const std::string& detail) {
    std::printf("%s %-24s %s\n", ok ? "ok    " : "not ok", name, detail.c_str());
    return ok;
}

} // namespace

void* operator new(std::size_t size) {
    const std::size_t limit = failFrom.load();
    if (limit != 0 && size >= limit) {
        throw std::bad_alloc();
    }
    if (void* p = std::malloc(size == 0 ? 1 : size)) {
        return p;
    }
    throw std::bad_alloc();
}

void operator delete(void* p) noexcept {
    std::free(p);
}

void operator delete(void* p, std::size_t) noexcept {
    std::free(p);
}

// If getError lets the failed copy leave it, std::terminate stops the program, so the check fails.
int main() {
    using namespace djinni::swift;
    const std::string longMessage(200, 'x');
    AnyValue value = ErrorValue{longMessage, std::make_exception_ptr(std::runtime_error("cause"))};

    failFrom = 64;
    ErrorValue full = getError(&value);
    failFrom = 0;
    bool ok = expect("error_copy_no_memory", full.msg == "std::bad_alloc" && full.cause != nullptr,
                     "\"" + full.msg + "\"");

    ErrorValue copy = getError(&value);
    ok = expect("error_copy", copy.msg == longMessage, std::to_string(copy.msg.size()) + " chars") && ok;

    std::printf("%s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
