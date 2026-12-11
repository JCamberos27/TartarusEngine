#pragma once

#include <type_traits>
#include <utility>

// A non-owning reference to a callable: what std::function is for a parameter, without the allocation or the copy.
// It must not outlive the callable it refers to, so take it as a parameter, never store it.
template <typename Signature> class FunctionRef;

template <typename R, typename... Args> class FunctionRef<R(Args...)> {
public:
    template <typename F, typename = std::enable_if_t<!std::is_same_v<std::decay_t<F>, FunctionRef>>>
    FunctionRef(F&& f) noexcept // NOLINT: implicit, like std::function
        : m_Object((void*)&f), m_Call([](void* o, Args... args) -> R {
              return (*static_cast<std::remove_reference_t<F>*>(o))(std::forward<Args>(args)...);
          }) {}

    R operator()(Args... args) const { return m_Call(m_Object, std::forward<Args>(args)...); }

private:
    void* m_Object;
    R (*m_Call)(void*, Args...);
};
