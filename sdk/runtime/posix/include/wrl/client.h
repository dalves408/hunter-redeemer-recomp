// Linux and Android: Microsoft::WRL::ComPtr, as much of it as the runtime uses
#pragma once
#include <cstddef>
#include <utility>

#include "../win_types.h"

namespace Microsoft::WRL {

template <class T>
class ComPtr {
public:
    ComPtr() = default;
    ComPtr(std::nullptr_t) {}
    ComPtr(T* p) : p_(p) { Add(); }
    ComPtr(const ComPtr& o) : p_(o.p_) { Add(); }
    ComPtr(ComPtr&& o) noexcept : p_(std::exchange(o.p_, nullptr)) {}
    template <class U>
    ComPtr(const ComPtr<U>& o) : p_(o.Get()) {
        Add();
    }
    ~ComPtr() { Reset(); }
    ComPtr& operator=(const ComPtr& o) {
        ComPtr(o).Swap(*this);
        return *this;
    }
    ComPtr& operator=(ComPtr&& o) noexcept {
        ComPtr(std::move(o)).Swap(*this);
        return *this;
    }
    ComPtr& operator=(T* p) {
        ComPtr(p).Swap(*this);
        return *this;
    }
    ComPtr& operator=(std::nullptr_t) {
        Reset();
        return *this;
    }
    void Swap(ComPtr& o) noexcept { std::swap(p_, o.p_); }
    void Reset() {
        if (T* p = std::exchange(p_, nullptr)) p->Release();
    }
    T* Get() const { return p_; }
    T* operator->() const { return p_; }
    explicit operator bool() const { return p_ != nullptr; }
    // as WRL's: what it held is released, the pointer is written over
    T** operator&() { return ReleaseAndGetAddressOf(); }
    T** ReleaseAndGetAddressOf() {
        Reset();
        return &p_;
    }
    T** GetAddressOf() { return &p_; }
    T* const* GetAddressOf() const { return &p_; }
    T* Detach() { return std::exchange(p_, nullptr); }
    void Attach(T* p) {
        Reset();
        p_ = p;
    }
    template <class U>
    HRESULT As(ComPtr<U>* o) const {
        return p_->QueryInterface(IidOf<U>(), reinterpret_cast<void**>(o->ReleaseAndGetAddressOf()));
    }
    template <class U>
    HRESULT As(U** o) const {
        return p_->QueryInterface(IidOf<U>(), reinterpret_cast<void**>(o));
    }

private:
    void Add() {
        if (p_) p_->AddRef();
    }
    T* p_ = nullptr;
};

template <class T, class U>
bool operator==(const ComPtr<T>& a, const ComPtr<U>& b) {
    return a.Get() == b.Get();
}
template <class T>
bool operator==(const ComPtr<T>& a, std::nullptr_t) {
    return !a.Get();
}

}  // namespace Microsoft::WRL
