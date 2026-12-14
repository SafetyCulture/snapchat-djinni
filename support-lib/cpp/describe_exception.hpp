#pragma once

#include <cxxabi.h>

#include <array>
#include <cstdlib>
#include <exception>
#include <memory>
#include <string>
#include <string_view>
#include <typeinfo>

namespace djinni {

namespace detail {

// Each type gets std::exception only through single non-virtual bases, so the base is at the start of the object.
inline bool isStdExceptionAtOffsetZero(std::string_view name) noexcept {
    static constexpr std::array<std::string_view, 25> names = {{
        "St9bad_alloc",
        "St20bad_array_new_length",
        "St8bad_cast",
        "St10bad_typeid",
        "St13bad_exception",
        "NSt3__117bad_function_callE",
        "NSt3__112bad_weak_ptrE",
        "St19bad_optional_access",
        "St18bad_variant_access",
        "St12bad_any_cast",
        "St11logic_error",
        "St16invalid_argument",
        "St12domain_error",
        "St12length_error",
        "St12out_of_range",
        "NSt3__112future_errorE",
        "St13runtime_error",
        "St11range_error",
        "St14overflow_error",
        "St15underflow_error",
        "NSt3__112system_errorE",
        "NSt3__18ios_base7failureE",
        "NSt3__111regex_errorE",
        "NSt3__112format_errorE",
        "NSt3__14__fs10filesystem16filesystem_errorE",
    }};
    for (std::string_view candidate : names) {
        if (candidate == name) {
            return true;
        }
    }
    return false;
}

inline std::string demangledTypeName(const char* name) {
    if (name == nullptr) {
        return "unknown";
    }
    int status = 0;
    std::unique_ptr<char, void (*)(void*)> demangled(abi::__cxa_demangle(name, nullptr, nullptr, &status), std::free);
    std::string result = demangled ? demangled.get() : name;
    static constexpr std::string_view inlineNamespace = "std::__1::";
    for (auto pos = result.find(inlineNamespace); pos != std::string::npos; pos = result.find(inlineNamespace, pos)) {
        result.erase(pos + 5, inlineNamespace.size() - 5);
    }
    return result;
}

// The caller holds the current exception, so the primary exception outlives this reference.
struct PrimaryException {
    void* object = abi::__cxa_current_primary_exception();
    PrimaryException() noexcept = default;
    PrimaryException(const PrimaryException&) = delete;
    PrimaryException& operator=(const PrimaryException&) = delete;
    ~PrimaryException() { abi::__cxa_decrement_exception_refcount(object); }
};

inline std::string describeUnmatchedException(const std::type_info& type) {
    const char* name = type.name();
    if (name == nullptr) {
        return "unknown C++ exception";
    }
    if (isStdExceptionAtOffsetZero(name)) {
        PrimaryException primary;
        if (primary.object != nullptr) {
            const char* what = static_cast<const std::exception*>(primary.object)->what();
            return what != nullptr ? what : demangledTypeName(name);
        }
    }
    return "unknown C++ exception (" + demangledTypeName(name) + ")";
}

} // namespace detail

/**
 * Gives the message of the exception that the calling catch handler holds. Call it only in a catch handler.
 *
 * A std::exception gives its what(). A static library built with -fno-rtti can bind std::exception to a hidden copy
 * of its type info. Then the catch of std::exception misses a standard library exception, so the function reads its
 * what() directly. Another C++ type gives "unknown C++ exception (<type>)". A foreign exception gives
 * "unknown C++ exception". The function does not throw. If the memory is full, it returns a short literal.
 */
inline std::string describeCurrentException() noexcept {
    const std::type_info* type = abi::__cxa_current_exception_type();
    if (!type) {
        // A rethrow would end a foreign exception, so the caller could not rethrow it after this call.
        return "unknown C++ exception";
    }
    try {
        try {
            throw;
        } catch (const std::exception& e) {
            const char* what = e.what();
            if (what) {
                return what;
            }
            return detail::demangledTypeName(type->name());
        } catch (...) {
        }
        return detail::describeUnmatchedException(*type);
    } catch (...) {
        // Both literals fit the inline buffer of std::string, so they do not allocate.
        if (type != nullptr) {
            const char* name = type->name();
            if (name != nullptr && std::string_view(name) == "St9bad_alloc") {
                return "std::bad_alloc";
            }
        }
        return "unknown C++ exception";
    }
}

} // namespace djinni
