/**
 * Copyright 2021 Snap, Inc.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *    http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#pragma once

#include "expected.hpp"

#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <condition_variable>
#include <stdexcept>
#include <mutex>
#include <cassert>

#ifdef __has_include
#if __has_include(<version>)
#include <version>
#endif
#endif

#if defined(__cpp_impl_coroutine) && defined(__cpp_lib_coroutine)
    #include <coroutine>
    namespace djinni::detail {
        template <typename Promise = void> using CoroutineHandle = std::coroutine_handle<Promise>;
        using SuspendNever = std::suspend_never;
    }
    #define DJINNI_FUTURE_HAS_COROUTINE_SUPPORT 1
#elif defined(__cpp_coroutines) && __has_include(<experimental/coroutine>)
    #include <experimental/coroutine>
    namespace djinni::detail {
        template <typename Promise = void> using CoroutineHandle = std::experimental::coroutine_handle<Promise>;
        using SuspendNever = std::experimental::suspend_never;
    }
    #define DJINNI_FUTURE_HAS_COROUTINE_SUPPORT 1
#endif

namespace djinni {

template <typename T>
class Future;

// The error of a future whose promise was destroyed before it got a value or an exception. Without it, the
// handler of the future never runs and the waiter on the other side (a Swift task or a Kotlin coroutine)
// waits for ever.
class BrokenPromiseException : public std::logic_error {
public:
    BrokenPromiseException() : std::logic_error("broken promise: the promise was destroyed without a value") {}
};

namespace detail {

// A wrapper object to support both void and non-void result types in
// Promise/Future
template <typename T>
struct ValueHolder {
    using type = T;
    std::optional<T> value;
    T getValueUnsafe() const {return *value;}
};
template <>
struct ValueHolder<void> {
    using type = bool;
    std::optional<bool> value;
    void getValueUnsafe() const {}
};

template<typename T>
class SharedState;

// A simple type erased function container. It would be nice if std::function<>
// supports move only lambdas.
template <typename T>
struct ValueHandlerBase {
    virtual ~ValueHandlerBase() = default;
    virtual void call(const std::shared_ptr<SharedState<T>>&) = 0;
};
template <typename T, typename F>
class ValueHandler : public ValueHandlerBase<T> {
public:
    explicit ValueHandler(F&& f) : _f(std::forward<F>(f)) {}
    ValueHandler(ValueHandler&& other) noexcept(std::is_nothrow_move_constructible_v<std::decay_t<F>>)
        : _f(std::move(other._f)) {}
    void call (const std::shared_ptr<SharedState<T>>& s) override {
        _f(s);
    }
private:
    std::decay_t<F> _f;
};
template<typename T, typename FUNC>
static auto createValueHandler(FUNC&& f) {
    return std::make_unique<ValueHandler<T, FUNC>>(std::forward<FUNC>(f));
}

// The shared state object that links the promise and future objects
template<typename T>
class SharedState {
public:
    bool isReady() const {
        std::unique_lock lk(_mutex);
        return isReadyLocked();
    }

    void wait() const {
        std::unique_lock lk(_mutex);
#if defined(__EMSCRIPTEN__)
        assert(isReadyLocked()); // in wasm we must not block and wait
#else
        _cv.wait(lk, [this] { return isReadyLocked(); });
#endif
    }

    T get() {
        std::unique_lock lk(_mutex);
#if defined(__EMSCRIPTEN__)
        assert(isReadyLocked()); // in wasm we must not block and wait
#else
        _cv.wait(lk, [this] { return isReadyLocked(); });
#endif
        if (!_exception) {
            return _holder.getValueUnsafe();
        } else {
            std::rethrow_exception(_exception);
        }
    }

    std::unique_ptr<ValueHandlerBase<T>> completeWithValue(const typename ValueHolder<T>::type& val) {
        std::unique_ptr<ValueHandlerBase<T>> handler;
        {
            std::lock_guard lk(_mutex);
            _holder.value = val;
            handler = std::move(_handler);
        }
        if (!handler) {
            _cv.notify_all();
        }
        return handler;
    }

    std::unique_ptr<ValueHandlerBase<T>> completeWithValue(typename ValueHolder<T>::type&& val) {
        std::unique_ptr<ValueHandlerBase<T>> handler;
        {
            std::lock_guard lk(_mutex);
            _holder.value = std::move(val);
            handler = std::move(_handler);
        }
        if (!handler) {
            _cv.notify_all();
        }
        return handler;
    }

    std::unique_ptr<ValueHandlerBase<T>> completeWithException(std::exception_ptr ex) {
        std::unique_ptr<ValueHandlerBase<T>> handler;
        {
            std::lock_guard lk(_mutex);
            _exception = std::move(ex);
            handler = std::move(_handler);
        }
        if (!handler) {
            _cv.notify_all();
        }
        return handler;
    }

    template <typename MakeHandler>
    bool installHandlerIfPending(
        MakeHandler&& makeHandler,
        std::unique_ptr<ValueHandlerBase<T>>& replaced) {
        std::unique_lock lk(_mutex);
        if (isReadyLocked()) {
            return false;
        }
        replaced = std::move(_handler);
        _handler = makeHandler();
        return true;
    }

private:
    bool isReadyLocked() const {
        return _holder.value.has_value() || _exception != nullptr;
    }

    mutable std::condition_variable _cv;
    mutable std::mutex _mutex;
    ValueHolder<T> _holder{};
    std::exception_ptr _exception;
    std::unique_ptr<ValueHandlerBase<T>> _handler;
};

template<typename T>
using SharedStatePtr = std::shared_ptr<SharedState<T>>;

// Common promise base class, shared by both `void` and `T` results.
template <typename T>
class PromiseBase {
public:
    PromiseBase()
        : _sharedState(std::make_shared<SharedState<T>>()),
          _sharedStateReadOnly(_sharedState) {}
    PromiseBase(PromiseBase&& other) noexcept
        : _sharedState(std::move(other._sharedState)), _sharedStateReadOnly(std::move(other._sharedStateReadOnly)) {}
    PromiseBase& operator=(PromiseBase&& other) noexcept {
        if (this != &other) {
            breakPromise();
            _sharedState = std::move(other._sharedState);
            _sharedStateReadOnly = std::move(other._sharedStateReadOnly);
        }
        return *this;
    }
    PromiseBase(const PromiseBase&) = delete;
    PromiseBase& operator=(const PromiseBase&) = delete;
    // A promise that was not completed (and not moved from) completes its future with BrokenPromiseException.
    ~PromiseBase() { breakPromise(); }

    Future<T> getFuture();
    // Use to immediately resolve a promise and return the resulting future.
    // Useful for returning from trivial cases in functions that return djinni::Future<>
    // Examples:
    //   return Promise<int>::resolve(4);
    //   return Promise<std::string>::resolve(std::move(someStr));
    [[nodiscard]] static Future<T> resolve(const typename ValueHolder<T>::type& val) {
        PromiseBase<T> promise;
        promise.setValue(val);
        return promise.getFuture();
    }
    [[nodiscard]] static Future<T> resolve(typename ValueHolder<T>::type&& val) {
        PromiseBase<T> promise;
        promise.setValue(std::move(val));
        return promise.getFuture();
    }

    // Use to immediately reject a promise and return the resulting future.
    // Useful for returning from synchronous error handling in functions that return djinni::Future<>
    // Examples:
    //   return Promise<int>::reject(std::runtime_error("something bad"));
    //
    //   try {
    //     throwingFunc();
    //   } catch (const std::exception& e) {
    //     return Promise<std::string>::reject(e);
    //   }
    //
    //   try {
    //     throwingFunc();
    //   } catch (...) {
    //     return Promise<std::string>::reject(std::current_exception());
    //   }
    [[nodiscard]] static Future<T> reject(const std::exception& e) {
        PromiseBase<T> promise;
        promise.setException(e);
        return promise.getFuture();
    }
    [[nodiscard]] static Future<T> reject(std::exception_ptr ex) {
        PromiseBase<T> promise;
        promise.setException(ex);
        return promise.getFuture();
    }

protected:
    // `setValue()` or `setException()` can only be called once. After which the
    // shared state is set to null and further calls to `setValue()` or
    // `setException()` will fail.  If at the moment of calling `setValue()` or
    // `setException()`, the `then()` method is already called on the future
    // object, then the handler routine specified by `then()` will immediately
    // be called in the current thread.
    void setValue(const typename ValueHolder<T>::type& val) {
        completeAndCallResultHandler([&](const detail::SharedStatePtr<T>& sharedState) {
            return sharedState->completeWithValue(val);
        });
    }
    void setValue(typename ValueHolder<T>::type&& val) {
        completeAndCallResultHandler([&](const detail::SharedStatePtr<T>& sharedState) {
            return sharedState->completeWithValue(std::move(val));
        });
    }
    template <typename E>
    void setException(const E& ex) {
        // Let's try to prevent throwing non-exception types.
        static_assert(std::is_convertible_v<E, std::exception>, "setException() called with type that is not convertible to std::exception");

        setException(std::make_exception_ptr(ex));
    }
    void setException(std::exception_ptr ex) {
        completeAndCallResultHandler([&](const detail::SharedStatePtr<T>& sharedState) {
            return sharedState->completeWithException(std::move(ex));
        });
    }
private:
    detail::SharedStatePtr<T> _sharedState{};
    detail::SharedStatePtr<T> _sharedStateReadOnly{}; // allow calling getFuture() after setValue()

    template <typename CompleteFunc>
    void completeAndCallResultHandler(CompleteFunc&& completer) {
        detail::SharedStatePtr<T> sharedState;
        sharedState = std::atomic_exchange(&_sharedState, sharedState);
        assert(sharedState);    // a second call will trigger assertion
        auto handler = completer(sharedState);
        if (handler) {
            // handler already assigned, call it inline
            handler->call(sharedState);
        }
    }

    // The shared state is null after a completion or a move, so only a live, uncompleted promise breaks. A
    // destructor must not throw: the handler of a future can throw, and its error has no receiver here.
    void breakPromise() noexcept {
        if (std::atomic_load(&_sharedState)) {
            try {
                setException(std::make_exception_ptr(BrokenPromiseException()));
            } catch (...) {
            }
        }
    }
};
} // namespace detail

// Promise with non-void result type `T`
template <typename T>
class Promise: public detail::PromiseBase<T> {
public:
    using detail::PromiseBase<T>::setValue;
    using detail::PromiseBase<T>::setException;
    // default constructable
    Promise() = default;
    // moveable
    Promise(Promise&&) noexcept = default;
    Promise& operator= (Promise&&) noexcept = default;
    // not copyable
    Promise(const Promise&) = delete;
    Promise& operator= (const Promise&) = delete;
};

// Promise with a void result
template <>
class Promise<void>: public detail::PromiseBase<void> {
public:
    void setValue() {setValue(true);}
    using detail::PromiseBase<void>::setException;
    // default constructable
    Promise() = default;
    // moveable
    Promise(Promise&&) noexcept = default;
    Promise& operator= (Promise&&) noexcept = default;
    // not copyable
    Promise(const Promise&) = delete;
    Promise& operator= (const Promise&) = delete;
private:
    // hide the bool version
    void setValue(const bool&) {detail::PromiseBase<void>::setValue(true);}
    void setValue(bool&&) {detail::PromiseBase<void>::setValue(true);}
};

template<typename T>
class Future {
    template<typename U>
    friend class detail::PromiseBase;
    // not user constructable
    explicit Future(detail::SharedStatePtr<T> sharedState) noexcept : _sharedState(std::move(sharedState)) {}
public:
    // moveable
    Future(Future&& other) noexcept = default;
    Future& operator= (Future&& other) noexcept = default;
    // not copyable
    Future(const Future& other) = delete;
    Future& operator= (const Future& other) = delete;
    // Future becomes invalid after `then()` is called on it
    bool isValid() const {
        return std::atomic_load(&_sharedState) != nullptr;
    }
    // returns true if the result can be `get()` without blocking
    bool isReady() const {
        auto sharedState = std::atomic_load(&_sharedState);
        assert(sharedState);    // call on invalid future will trigger assertion
        return sharedState->isReady();
    }
    // wait until future becomes `isReady()`
    void wait() const {
        auto sharedState = std::atomic_load(&_sharedState);
        assert(sharedState);    // call on invalid future will trigger assertion
        sharedState->wait();
    }
    // wait until future becomes `isReady()` and return the result. This can
    // only be called once.
    auto get() {
        detail::SharedStatePtr<T> sharedState;
        sharedState = std::atomic_exchange(&_sharedState, sharedState);
        assert(sharedState);    // call on invalid future will trigger assertion
        return sharedState->get();
    }
    // If at the moment of calling `then()`, the result (or exception) is
    // already available, then the handler routine will immediately be called in
    // the current thread. Returns a new future that wraps the return value of
    // the handler routine. The current future becomes invalid after this call.
    template<typename FUNC>
    auto then(FUNC&& handler) {
        using HandlerReturnType = std::invoke_result_t<FUNC, Future<T>>;
        detail::SharedStatePtr<T> sharedState;
        sharedState = std::atomic_exchange(&_sharedState, sharedState);
        assert(sharedState);    // a second call will trigger assertion
        auto nextPromise = std::make_unique<Promise<HandlerReturnType>>();
        auto nextFuture = nextPromise->getFuture();
        auto continuation = [handler = std::forward<FUNC>(handler), nextPromise = std::move(nextPromise)] (detail::SharedStatePtr<T> x) mutable {
            // The handler runs inside the try block and the next promise completes outside it. A completion runs the
            // handlers of the next future in this thread, and a second completion of a used promise is undefined.
            std::exception_ptr error;
            [[maybe_unused]] std::optional<typename detail::ValueHolder<HandlerReturnType>::type> result;
            try {
                if constexpr(std::is_void_v<HandlerReturnType>) {
                    handler(Future<T>(x));
                    result = true;
                } else {
                    result.emplace(handler(Future<T>(x)));
                }
            } catch (...) {
                error = std::current_exception();
            }
            if (error) {
                nextPromise->setException(error);
            } else if constexpr(std::is_void_v<HandlerReturnType>) {
                nextPromise->setValue();
            } else {
                nextPromise->setValue(std::move(*result));
            }
        };
        // Destroy a replaced handler after the unlock: its broken next promise runs handlers that can take this lock.
        std::unique_ptr<detail::ValueHandlerBase<T>> replaced;
        const bool installed = sharedState->installHandlerIfPending(
            [&] { return detail::createValueHandler<T>(std::move(continuation)); },
            replaced);
        if (!installed) {
            continuation(std::move(sharedState));
        }
        return nextFuture;
    }

private:
    detail::SharedStatePtr<T> _sharedState;

#if defined(DJINNI_FUTURE_HAS_COROUTINE_SUPPORT)
public:
    bool await_ready() {
        return isReady();
    }
    auto await_resume() {
        // after resuming from await, the future should be in an invalid state
        // (_sharedState is null)
        detail::SharedStatePtr<T> sharedState;
        sharedState = std::atomic_exchange(&_sharedState, sharedState);
        return Future<T>(sharedState).get();
    }
    bool await_suspend(detail::CoroutineHandle<> h) {
        this->then([h, this] (Future<T> x) mutable {
            std::atomic_store(&_sharedState, x._sharedState);
            h();
        });
        return true;
    }

    template<typename ConcretePromise>
    struct PromiseTypeBase {
        Promise<T> _promise;
        std::optional<djinni::expected<T, std::exception_ptr>> _result{};

        struct FinalAwaiter {
            constexpr bool await_ready() const noexcept {
                return false;
            }
            bool await_suspend(detail::CoroutineHandle<ConcretePromise> finished) const noexcept {
                auto& promise_type = finished.promise();
                if (*promise_type._result) {
                    if constexpr (std::is_void_v<T>) {
                        promise_type._promise.setValue();
                    } else {
                        promise_type._promise.setValue(std::move(**promise_type._result));
                    }
                } else {
                    promise_type._promise.setException(std::move(promise_type._result->error()));
                }
                return false;
            }
            constexpr void await_resume() const noexcept {}
        };

        constexpr detail::SuspendNever initial_suspend() const noexcept { return {}; }
        FinalAwaiter final_suspend() const noexcept { return {}; }

        Future<T> get_return_object() noexcept {
            return _promise.getFuture();
        }
        void unhandled_exception() {
            _result.emplace(::tl::unexpect, std::current_exception());
        }
    };

    struct PromiseType: PromiseTypeBase<PromiseType>{
        // The final suspend moves the result into the shared state, and it must not throw.
        static_assert(std::is_nothrow_move_constructible_v<T>,
                      "a coroutine that returns djinni::Future<T> needs a T that is nothrow move constructible");

        template <typename V, typename = std::enable_if_t<std::is_convertible_v<V, T>>>
        void return_value(V&& value) {
            this->_result.emplace(::tl::in_place, std::forward<V>(value));
        }
        void return_value(T&& value) {
            this->_result.emplace(::tl::in_place, std::move(value));
        }
        void return_value(const T& value) {
            this->_result.emplace(::tl::in_place, value);
        }
    };
    using promise_type = PromiseType;
#endif
};

#if defined(DJINNI_FUTURE_HAS_COROUTINE_SUPPORT)
template<>
struct Future<void>::PromiseType : PromiseTypeBase<PromiseType> {
    void return_void() {
        _result.emplace();
    }
};
#endif

template <typename T>
Future<T> detail::PromiseBase<T>::getFuture() {
    return Future<T>(_sharedStateReadOnly);
}

template <typename U>
Future<void> combine(U&& futures, size_t c) {
    struct Context {
        std::atomic<size_t> counter{0};
        Promise<void> promise;
        explicit Context(size_t c) noexcept : counter(c) {}
    };
    auto context = std::make_shared<Context>(c);
    auto future = context->promise.getFuture();
    if (futures.empty()) {
        context->promise.setValue();
        return future;
    }
    for (auto& f: futures) {
        f.then([context] (auto) {
            if (--(context->counter) == 0) {
                context->promise.setValue();
            }
        });
    }
    return future;
}

template <typename U>
Future<void> whenAll(U&& futures) {
    return combine(std::forward<U>(futures), futures.size());
}

template <typename U>
Future<void> whenAny(U&& futures) {
    return combine(std::forward<U>(futures), 1);
}

} // namespace djinni
