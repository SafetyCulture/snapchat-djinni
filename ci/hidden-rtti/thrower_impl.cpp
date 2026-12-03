#include "hidden_rtti_thrower.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <new>
#include <stdexcept>
#include <string>

namespace hr {

namespace {

struct LocalError : std::exception {
    const char* what() const noexcept override { return "local error"; }
};

// The size is volatile, so the optimizer cannot remove the call to operator new.
volatile std::size_t impossibleSize = std::numeric_limits<std::size_t>::max() / 2;
volatile const char* notANumber = "x";
volatile const char* tooLarge = "99999999999999999999999999";

int32_t allocateImpossible() {
    void* memory = ::operator new(impossibleSize);
    ::operator delete(memory);
    return 0;
}

int32_t parseNotANumber() {
    return std::stoi(std::string(const_cast<const char*>(notANumber)));
}

template <typename T, typename F>
djinni::Future<T> rejected(F f) {
    djinni::Promise<T> promise;
    try {
        promise.setValue(f());
    } catch (...) {
        promise.setException(std::current_exception());
    }
    return promise.getFuture();
}

} // namespace

int32_t HiddenRttiThrower::bad_alloc() { return allocateImpossible(); }

int32_t HiddenRttiThrower::invalid_argument() { return parseNotANumber(); }

int64_t HiddenRttiThrower::out_of_range_stoul() {
    return static_cast<int64_t>(std::stoul(std::string(const_cast<const char*>(tooLarge))));
}

int32_t HiddenRttiThrower::out_of_range_at() { return std::string{}.at(1); }

int32_t HiddenRttiThrower::runtime_error() { throw std::runtime_error("image runtime error"); }

int32_t HiddenRttiThrower::local_error() { throw LocalError(); }

int32_t HiddenRttiThrower::int_error() { throw 42; }

djinni::Future<int32_t> HiddenRttiThrower::future_bad_alloc() { return rejected<int32_t>(allocateImpossible); }

djinni::Future<int32_t> HiddenRttiThrower::future_invalid_argument() { return rejected<int32_t>(parseNotANumber); }

} // namespace hr
