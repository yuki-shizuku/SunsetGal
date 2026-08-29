// wrl_compat.h — Minimal ComPtr implementation for Windows SDK 10.0.26100.0+
//                 which removed the original <wrl/client.h>.
//
// Provides Microsoft::WRL::ComPtr<T> as a COM smart pointer covering the subset
// used by SunsetGal.  Drop-in replacement for the now-missing WRL header.

#pragma once

#include <cstddef>
#include <utility>

#include <Unknwn.h>  // IUnknown, REFIID

namespace Microsoft::WRL { namespace Details {

template <typename T>
class ComPtrRef {
public:
    explicit ComPtrRef(T* p) noexcept : ptr_(p) {}

    // Release the current pointer and return the raw address (T**).
    typename T::Interface** ReleaseAndGetAddressOf() noexcept {
        return ptr_->ReleaseAndGetAddressOf();
    }

    // Allow implicit conversion to T** for direct COM output parameters.
    operator typename T::Interface**() noexcept {
        return ptr_->ReleaseAndGetAddressOf();
    }

private:
    T* ptr_;
};

}}  // namespace Microsoft::WRL::Details

namespace Microsoft::WRL {

template <typename T>
class ComPtr {
public:
    using Interface = T;

    ComPtr() noexcept : ptr_(nullptr) {}
    ComPtr(std::nullptr_t) noexcept : ptr_(nullptr) {}

    explicit ComPtr(T* p, bool add_ref = true) noexcept : ptr_(p) {
        if (ptr_ && add_ref) ptr_->AddRef();
    }

    ComPtr(const ComPtr& other) noexcept : ptr_(other.ptr_) {
        if (ptr_) ptr_->AddRef();
    }

    ComPtr(ComPtr&& other) noexcept : ptr_(other.ptr_) {
        other.ptr_ = nullptr;
    }

    ~ComPtr() noexcept { Release_(); }

    // ---- assignment --------------------------------------------------------
    ComPtr& operator=(const ComPtr& other) noexcept {
        if (ptr_ != other.ptr_) {
            Release_();
            ptr_ = other.ptr_;
            if (ptr_) ptr_->AddRef();
        }
        return *this;
    }

    ComPtr& operator=(ComPtr&& other) noexcept {
        if (ptr_ != other.ptr_) {
            Release_();
            ptr_ = other.ptr_;
            other.ptr_ = nullptr;
        }
        return *this;
    }

    ComPtr& operator=(T* p) noexcept {
        if (ptr_ != p) {
            Release_();
            ptr_ = p;
            if (ptr_) ptr_->AddRef();
        }
        return *this;
    }

    // ---- accessors ---------------------------------------------------------
    T* Get() const noexcept { return ptr_; }

    T** GetAddressOf() noexcept { return &ptr_; }

    // Releases the current pointer and returns the address of the internal
    // pointer (useful for COM output parameters).
    T** ReleaseAndGetAddressOf() noexcept {
        Release_();
        return &ptr_;
    }

    T* Detach() noexcept {
        T* p = ptr_;
        ptr_ = nullptr;
        return p;
    }

    void Attach(T* p) noexcept {
        Release_();
        ptr_ = p;
    }

    void Reset() noexcept { Release_(); }

    void Swap(ComPtr& other) noexcept {
        T* tmp = ptr_;
        ptr_ = other.ptr_;
        other.ptr_ = tmp;
    }

    // ---- COM helpers -------------------------------------------------------
    HRESULT CopyTo(REFIID riid, void** p) const {
        return ptr_ ? ptr_->QueryInterface(riid, p) : E_POINTER;
    }

    template <typename U>
    HRESULT As(ComPtr<U>& out) const {
        return ptr_->QueryInterface(__uuidof(U),
                                    reinterpret_cast<void**>(out.GetAddressOf()));
    }

    // As() overload for &comPtr syntax (returns ComPtrRef).
    template <typename U>
    HRESULT As(Details::ComPtrRef<ComPtr<U>> out) const {
        return ptr_->QueryInterface(__uuidof(U),
                                    reinterpret_cast<void**>(out.ReleaseAndGetAddressOf()));
    }

    // ---- operator& for IID_PPV_ARGS compatibility --------------------------
    Details::ComPtrRef<ComPtr<T>> operator&() noexcept {
        return Details::ComPtrRef<ComPtr<T>>(this);
    }

    // ---- operators ---------------------------------------------------------
    T* operator->() const noexcept { return ptr_; }
    T& operator*() const noexcept { return *ptr_; }
    explicit operator bool() const noexcept { return ptr_ != nullptr; }

    bool operator==(const ComPtr& other) const noexcept { return ptr_ == other.ptr_; }
    bool operator!=(const ComPtr& other) const noexcept { return ptr_ != other.ptr_; }

private:
    void Release_() noexcept {
        if (ptr_) {
            ptr_->Release();
            ptr_ = nullptr;
        }
    }

    T* ptr_;
};

}  // namespace Microsoft::WRL

// ---- Global IID_PPV_ARGS_Helper overload -----------------------------------
// This overload allows IID_PPV_ARGS(&comPtr) to work with our ComPtr.
// The original WRL provides the same overload in the global namespace.
template <typename T>
void** IID_PPV_ARGS_Helper(
    ::Microsoft::WRL::Details::ComPtrRef<T> ref) noexcept {
    return reinterpret_cast<void**>(ref.ReleaseAndGetAddressOf());
}