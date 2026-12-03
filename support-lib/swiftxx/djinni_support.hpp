#pragma once

#include "../cpp/describe_exception.hpp"

#include <variant>
#include <string>
#include <vector>
#include <memory>
#include <chrono>
#include <locale>
#include <codecvt>
#include <unordered_map>
#include <unordered_set>

namespace djinni::swift {
// -------- Intermediate data structure and functions to manipulate them from Swift
struct VoidValue{};
// I32 covers bool, i8, i16, i32, enum
using I32Value = int32_t;
using I64Value = int64_t;
// double covers float too
using DoubleValue = double;
using StringValue = std::string;
using BinaryValue = std::vector<uint8_t>;
struct RangeValue {
    const void* bytes;
    size_t size;
};
using DateValue = std::chrono::system_clock::time_point;
struct ErrorValue: public std::exception {
    std::string msg;
    std::exception_ptr cause;

    // The message moves in, so a catch handler makes no copy that can fail when the memory is full.
    ErrorValue(std::string msg)
        :msg(std::move(msg)), cause(nullptr) {}
    ErrorValue(std::string msg, std::exception_ptr cause)
        :msg(std::move(msg)), cause(std::move(cause)) {}
    ErrorValue(const ErrorValue& other) = default;
    ErrorValue(ErrorValue&& other) = default;

    ErrorValue& operator=(const ErrorValue& other) = default;
    ErrorValue& operator=(ErrorValue&& other) = default;
    
    const char* what() const noexcept override {
        return msg.c_str();
    }
};

class ProtocolWrapper;
struct InterfaceValue {
    std::shared_ptr<void> ptr;
    std::shared_ptr<ProtocolWrapper> sptr;
    template<typename T>
    InterfaceValue(const std::shared_ptr<T>& p) : ptr(p), sptr(std::dynamic_pointer_cast<ProtocolWrapper>(p)) {}
    InterfaceValue(std::shared_ptr<void> p, std::shared_ptr<ProtocolWrapper> s) : ptr(std::move(p)), sptr(std::move(s)) {}
};

struct CompositeValue;
using CompositeValuePtr = std::shared_ptr<CompositeValue>;

struct OpaqueValue {
    virtual ~OpaqueValue() = default;
};
using OpaqueValuePtr = std::shared_ptr<OpaqueValue>;

using AnyValue = std::variant<VoidValue, I32Value, I64Value, DoubleValue,
    StringValue, BinaryValue, DateValue, ErrorValue, OpaqueValuePtr, RangeValue,
    InterfaceValue, CompositeValuePtr>;

struct CompositeValue {
    virtual ~CompositeValue() = default;
    std::vector<AnyValue> _elems;

    void addValue(const AnyValue& v) {
        _elems.push_back(v);
    }
    void addValue(AnyValue&& v) {
        _elems.push_back(std::move(v));
    }
    AnyValue getValue(size_t i) const { return _elems.at(i); }
    size_t getSize() const { return _elems.size(); }
};

struct ParameterList: CompositeValue {};

// Swift callable functions
AnyValue makeStringValue(const char* bytes, size_t size);
AnyValue makeBinaryValue(const void* bytes, size_t size);
// Swift calls these helpers directly, outside any C++ try block. They never throw: a value of the wrong kind or an
// index out of range gives an error value, and the Swift wrappers of DjinniSupport turn it into a DjinniError.
struct BinaryRangeResult {
    const void* bytes;
    size_t size;
    bool valid;
};
struct SizeResult {
    size_t size;
    bool valid;
};
BinaryRangeResult getBinaryRange(const AnyValue& v) noexcept;
AnyValue makeRangeValue(const void* bytes, size_t size);
SizeResult getSize(const AnyValue* v) noexcept;
// The result is an ErrorValue when the value is not a composite or the index is out of range
AnyValue getMember(const AnyValue* v, size_t i) noexcept;
// false when the value is not a composite, or when the member cannot be stored
bool addMember(AnyValue* c, const AnyValue& v) noexcept;
AnyValue getMember(const ParameterList* v, size_t i) noexcept;
void setReturnValue(AnyValue* ret, const AnyValue& v);
void setErrorValue(AnyValue* ret, const ErrorValue& v);
void setErrorMessage(AnyValue* ret, const std::string& s);
AnyValue makeVoidValue();
bool isVoidValue(const AnyValue* c);
AnyValue makeCompositeValue();
bool isError(const AnyValue* ret);
// The error of an error value, or an error that says the value is not an error
ErrorValue getError(const AnyValue* ret) noexcept;
// The scalar of a value, or valid == false when the value has another kind. Swift calls these functions, and not
// Number<>::toCpp, whose std::get throws.
struct I32Result {
    I32Value value;
    bool valid;
};
struct I64Result {
    I64Value value;
    bool valid;
};
struct DoubleResult {
    DoubleValue value;
    bool valid;
};
I32Result getI32Value(const AnyValue& v) noexcept;
I64Result getI64Value(const AnyValue& v) noexcept;
DoubleResult getDoubleValue(const AnyValue& v) noexcept;

struct InterfaceInfo {
    void* cppPointer;
    void* ctxPointer;
    // false when the value is not an interface value
    bool valid;
};
InterfaceInfo getInterfaceInfo(const AnyValue* v) noexcept;

// Keeps both pointers because the ProtocolWrapper is a base class, and its address differs from the address of the interface.
struct WeakSwiftProxy {
    std::weak_ptr<void> ptr;
    std::weak_ptr<ProtocolWrapper> sptr;
};
WeakSwiftProxy weakify(const AnyValue& v) noexcept;
AnyValue strongify(const WeakSwiftProxy& v) noexcept;
bool isExpired(const WeakSwiftProxy& v) noexcept;

// -------- Swift protocol trampoline
typedef void (*DispatchFunc)(void* ctx, int idx /* -1 for cleanup*/, const ParameterList* params, AnyValue* ret);
class ProtocolWrapper {
protected:
    void* _ctx;
    DispatchFunc _dispatcher;
    ProtocolWrapper(void* ctx, DispatchFunc dispatcher);
    AnyValue callProtocol(int idx, const ParameterList* params) const;
public:
    ProtocolWrapper(const ProtocolWrapper&) = delete;
    ProtocolWrapper& operator=(const ProtocolWrapper&) = delete;
    virtual ~ProtocolWrapper();
    void* ctx() const { return _ctx; }
};

// -------- Built-in marshallers (conversion between C++ types and intermediate types)
template <typename T /*C++ type*/, typename U/*storage type*/>
struct Number {
    using CppType = T;
    static AnyValue fromCpp(T v) {
        return {static_cast<U>(v)};
    }
    static T toCpp(const AnyValue& v) {
        auto i = std::get<U>(v);
        return static_cast<T>(i);
    }
};

using Bool = Number<bool, I32Value>;
using I8 = Number<int8_t, I32Value>;
using I16 = Number<int16_t, I32Value>;
using I32 = Number<int32_t, I32Value>;
using I64 = Number<int64_t, I64Value>;
using F32 = Number<float, DoubleValue>;
using F64 = Number<double, DoubleValue>;

template <typename T>
struct Enum {
    using CppType = T;
    static AnyValue fromCpp(T v) {
        return {static_cast<int32_t>(v)};
    }
    static T toCpp(const AnyValue& v) {
        auto i = std::get<I32Value>(v);
        return static_cast<T>(i);
    }
};

struct String {
    using CppType = std::string;
    static AnyValue fromCpp(const CppType& c) {
        return c;
    }
    static CppType toCpp(const AnyValue& v) {
        return std::get<StringValue>(v);
    }
};

struct WString {
    using Utf8Converter = std::wstring_convert<std::codecvt_utf8<wchar_t>>;
    using CppType = std::wstring;
    static AnyValue fromCpp(const CppType& c) {
        return Utf8Converter().to_bytes(c);
    }
    static CppType toCpp(const AnyValue& v) {
        auto utf8str = std::get<StringValue>(v);
        return Utf8Converter{}.from_bytes(utf8str);
    }
};

template<typename T>
struct List {
    using CppType = std::vector<typename T::CppType>;
    static AnyValue fromCpp(const CppType& v) {
        auto ret = std::make_shared<CompositeValue>();
        for (const auto& e: v) {
            ret->addValue(T::fromCpp(e));
        }
        return {ret};
    }
    static CppType toCpp(const AnyValue& v) {
        CppType vec;
        auto c = std::get<CompositeValuePtr>(v);
        for (const auto& item: c->_elems) {
            vec.push_back(T::toCpp(item));
        }
        return vec;
    }
};

template<typename T> using Array = List<T>;

template<typename T>
struct Set {
    using CppType = std::unordered_set<typename T::CppType>;
    static AnyValue fromCpp(const CppType& v) {
        auto ret = std::make_shared<CompositeValue>();
        for (const auto& e: v) {
            ret->addValue(T::fromCpp(e));
        }
        return {ret};
    }
    static CppType toCpp(const AnyValue& v) {
        CppType vec;
        auto c = std::get<CompositeValuePtr>(v);
        for (const auto& item: c->_elems) {
            vec.insert(T::toCpp(item));
        }
        return vec;
    }
};

template<typename T, typename U>
struct Map {
    using CppType = std::unordered_map<typename T::CppType, typename U::CppType>;
    static AnyValue fromCpp(const CppType& c) {
        auto ret = std::make_shared<CompositeValue>();
        for (const auto& [k, v]: c) {
            ret->addValue(T::fromCpp(k));
            ret->addValue(U::fromCpp(v));
        }
        return {ret};
    }
    static CppType toCpp(const AnyValue& v) {
        CppType map;
        auto c = std::get<CompositeValuePtr>(v);
        if (c->_elems.size() % 2 != 0) {
            throw ErrorValue("a map has an odd number of keys and values");
        }
        for (auto i = c->_elems.begin(); i != c->_elems.end(); i += 2) {
            map.insert_or_assign(T::toCpp(*i), U::toCpp(*(i+1)));
        }
        return map;
    }
};

template<template<class> class OptionalType, class T>
struct Optional {
    template<typename C>
    static OptionalType<typename C::CppType> opt_type(...);
    template<typename C>
    static typename C::CppOptType opt_type(typename C::CppOptType*);
    using CppType = decltype(opt_type<T>(nullptr));

    static AnyValue fromCpp(const OptionalType<typename T::CppType>& c) {
        return c ? T::fromCpp(*c) : makeVoidValue();
    }
    static AnyValue fromCpp(OptionalType<typename T::CppType>&& c) {
        return c ? T::fromCpp(std::move(*c)) : makeVoidValue();
    }
    static CppType toCpp(const AnyValue& v) {
        if (std::holds_alternative<VoidValue>(v)) {
            return CppType{};
        } else {
            return T::toCpp(v);
        }
    }
    template<typename C = T>
    static AnyValue fromCpp(const typename C::CppOptType& cppOpt) {
        return cppOpt ? T::fromCppOpt(cppOpt) : makeVoidValue();
    }
};

class Date {
public:
    using CppType = std::chrono::system_clock::time_point;
    
    static CppType toCpp(const AnyValue& v) {
        auto millisecondsSinceEpoch = std::chrono::milliseconds(std::get<I64Value>(v));
        return CppType(std::chrono::duration_cast<std::chrono::system_clock::duration>(millisecondsSinceEpoch));
    }
    static AnyValue fromCpp(const CppType& c) {
        auto millisecondsSinceEpoch = std::chrono::duration_cast<std::chrono::milliseconds>(c.time_since_epoch());
        return {static_cast<I64Value>(millisecondsSinceEpoch.count())};
    }
};

class Binary {
public:
    using CppType = std::vector<uint8_t>;

    static AnyValue fromCpp(const CppType& c) {
        return makeBinaryValue(c.data(), c.size());
    }
    static CppType toCpp(const AnyValue& v) {
        return std::get<BinaryValue>(v);
    }
};

class Void {
public:
    using CppType = void;
};

template <typename T>
struct Interface {
    using CppType = std::shared_ptr<T>;
    using CppOptType = std::shared_ptr<T>;
    static AnyValue fromCpp(const CppType& c) {
        // A null shared_ptr is not an interface value. An optional interface uses fromCppOpt.
        if (!c) {
            throw ErrorValue("null value for a non-optional interface");
        }
        return {c};
    }
    static CppType toCpp(const AnyValue& v) {
        const auto& i = std::get<InterfaceValue>(v);
        return std::reinterpret_pointer_cast<T>(i.ptr);
    }
    static AnyValue fromCppOpt(const CppOptType& c) {
        return {c};
    }
};

template <typename CPP_PROTO>
class Protobuf {
public:
    using CppType = CPP_PROTO;
    static CppType toCpp(const AnyValue& s) {
        auto bin = std::get<BinaryValue>(s);
        CPP_PROTO cppProto;
        bool success = cppProto.ParseFromArray(bin.data(), bin.size());
        if (!success) {
            throw ErrorValue(std::string("failed to parse protobuf type ") + cppProto.GetTypeName());
        }
        return cppProto;
    }
    static AnyValue fromCpp(const CppType& c) {
        BinaryValue bin(c.ByteSizeLong());
        bool success = c.SerializeToArray(bin.data(), static_cast<int>(bin.size()));
        if (!success) {
            // A returned ErrorValue nested in a record or a list would surface as bad_variant_access
            throw ErrorValue("failed to serialize protobuf type " + c.GetTypeName());
        }
        return {bin};
    }
};

}
