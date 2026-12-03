#include "swiftxx/hidden_rtti_thrower.hpp"

#include "Future_swift.hpp"

#include <unwind.h>

#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <stdexcept>
#include <string>

using namespace djinni::swift;

namespace {

int failures = 0;

std::string messageOf(const AnyValue& value) {
    if (const auto* error = std::get_if<ErrorValue>(&value)) {
        return error->msg;
    }
    return "<no error value>";
}

void expect(const char* name, const std::string& message, const std::string& expected) {
    bool ok = message == expected;
    std::printf("%s %-24s \"%s\"%s\n", ok ? "ok    " : "not ok", name, message.c_str(),
                ok ? "" : (" (expected \"" + expected + "\")").c_str());
    failures += ok ? 0 : 1;
}

void expectCall(const char* name, AnyValue (*function)(const ParameterList*), const std::string& expected) {
    ParameterList params;
    expect(name, messageOf(function(&params)), expected);
}

struct FutureResult {
    std::mutex mutex;
    std::condition_variable done;
    bool ready = false;
    std::string message;
};

void onFuture(void* ctx, AnyValue* result) {
    auto* futureResult = static_cast<FutureResult*>(ctx);
    std::lock_guard<std::mutex> lock(futureResult->mutex);
    futureResult->message = messageOf(*result);
    futureResult->ready = true;
    futureResult->done.notify_one();
}

void expectFuture(const char* name, AnyValue (*function)(const ParameterList*), const std::string& expected) {
    ParameterList params;
    AnyValue future = function(&params);
    FutureResult result;
    setFutureCb(&future, onFuture, &result);
    std::unique_lock<std::mutex> lock(result.mutex);
    result.done.wait(lock, [&] { return result.ready; });
    expect(name, result.message, expected);
}

// The catch of the image must miss an exception of the C++ runtime library, as in the Crux image.
void expectHiddenCopyMisses() {
    bool caught = false;
    try {
        (void)std::stoi(std::string("x"));
    } catch (const std::exception&) {
        caught = true;
    } catch (...) {
    }
    std::printf("%s %-24s catch (const std::exception&) %s std::invalid_argument of std::stoi\n",
                caught ? "not ok" : "ok    ", "hidden-copy-probe", caught ? "matched" : "missed");
    failures += caught ? 1 : 0;
}

void deleteForeign(_Unwind_Reason_Code, _Unwind_Exception* exception) {
    delete exception;
}

[[noreturn]] void raiseForeign() {
    auto* exception = new _Unwind_Exception{};
    exception->exception_class = 0x464F524549474E00; // "FOREIGN\0", not the class of a C++ exception
    exception->exception_cleanup = deleteForeign;
    _Unwind_RaiseException(exception);
    std::abort();
}

// If the rethrow finds no active exception, std::terminate stops the program, so the check fails.
void expectForeignStaysActive() {
    std::string message;
    try {
        try {
            raiseForeign();
        } catch (...) {
            message = djinni::describeCurrentException();
            throw;
        }
    } catch (...) {
    }
    expect("foreign_rethrow", message, "unknown C++ exception");
}

} // namespace

int main() {
    using namespace djinni_generated_swift;
    expectHiddenCopyMisses();
    expectCall("bad_alloc", HiddenRttiThrower_badAlloc, "std::bad_alloc");
    expectCall("invalid_argument", HiddenRttiThrower_invalidArgument, "stoi: no conversion");
    expectCall("out_of_range_stoul", HiddenRttiThrower_outOfRangeStoul, "stoul: out of range");
    expectCall("out_of_range_at", HiddenRttiThrower_outOfRangeAt, "basic_string");
    expectCall("runtime_error", HiddenRttiThrower_runtimeError, "image runtime error");
    expectCall("local_error", HiddenRttiThrower_localError, "local error");
    expectCall("int_error", HiddenRttiThrower_intError, "unknown C++ exception (int)");
    expectFuture("future_bad_alloc", HiddenRttiThrower_futureBadAlloc, "std::bad_alloc");
    expectFuture("future_invalid_argument", HiddenRttiThrower_futureInvalidArgument, "stoi: no conversion");
    expectForeignStaysActive();
    std::printf("%s\n", failures == 0 ? "PASS" : "FAIL");
    return failures == 0 ? 0 : 1;
}
