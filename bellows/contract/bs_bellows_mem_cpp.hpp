/*
 * Blacksmith/bellows/contract/bs_bellows_mem_cpp.hpp
 * Single-Source-of-Truth C++20 / ObjC++20 Memory & Container Primitives (Bellows;
 * grandfathered solely for Smelter / kit_spirv until their C23 rewrite).
 *
 * Every allocation, copy, zero, fill, comparison, and search flows 100% through
 * bellows/contract/bs_bellows_mem_ops.h (bellows/src/bs_bellows_mem_host.c) — ZERO raw libc mem/heap
 * calls and ZERO C++ global operator new / operator delete!
 *
 * ZERO Metal, ObjC, AppKit, Vulkan, Win32, or bs_core.h dependencies;
 * ZERO mutable globals (Gate A6a clean); pure .hpp template header (Gate A7a clean).
 */
#ifndef BS_BELLOWS_MEM_CPP_HPP
#define BS_BELLOWS_MEM_CPP_HPP

#include "bs_bellows_hash.h"
#include "bs_bellows_mem_ops.h"

#include <initializer_list>
#include <new>
#include <stddef.h>
#include <stdint.h>
#include <type_traits>
#include <utility>

namespace bs_mem {

namespace detail {

template <typename T>
inline constexpr uint32_t kAlign = (alignof(T) > 16u) ? static_cast<uint32_t>(alignof(T)) : 16u;

constexpr size_t cstr_len(const char *s) noexcept {
    if (!s) return 0u;
    size_t n = 0u;
    while (s[n] != '\0') ++n;
    return n;
}

inline void *alloc_zeroed(bs_mem_t *mem, uint64_t bytes, uint32_t align) noexcept {
    if (bytes == 0ull) return nullptr;
    if (align <= 16u) return bs_mem_host_calloc(mem, 1ull, bytes);
    void *p = bs_mem_host_alloc(mem, bytes, align);
    if (p) bs_mem_zero(mem, p, bytes);
    return p;
}

template <typename T>
inline void copy_elem(T *dst, const T &src) {
    if constexpr (std::is_trivially_copyable_v<T>) {
        if constexpr (sizeof(T) >= 16u) {
            bs_mem_copy(nullptr, dst, sizeof(T), &src, sizeof(T));
        } else {
            *dst = src;
        }
    } else {
        *dst = src;
    }
}

template <typename T>
inline void construct_copy_elem(T *dst, const T &src) {
    if constexpr (std::is_trivially_copyable_v<T>) {
        if constexpr (sizeof(T) >= 16u) {
            bs_mem_copy(nullptr, dst, sizeof(T), &src, sizeof(T));
        } else {
            ::new (static_cast<void *>(dst)) T(src);
        }
    } else {
        ::new (static_cast<void *>(dst)) T(src);
    }
}

template <typename T>
inline void construct_move_elem(T *dst, T &&src) {
    if constexpr (std::is_trivially_copyable_v<T>) {
        if constexpr (sizeof(T) >= 16u) {
            bs_mem_copy(nullptr, dst, sizeof(T), &src, sizeof(T));
        } else {
            ::new (static_cast<void *>(dst)) T(std::move(src));
        }
    } else {
        ::new (static_cast<void *>(dst)) T(std::move(src));
    }
}

template <typename T>
inline void move_assign_elem(T *dst, T &&src) {
    if constexpr (std::is_trivially_copyable_v<T>) {
        if constexpr (sizeof(T) >= 16u) {
            bs_mem_copy(nullptr, dst, sizeof(T), &src, sizeof(T));
        } else {
            *dst = std::move(src);
        }
    } else {
        *dst = std::move(src);
    }
}

template <typename T>
inline void default_init_range(T *dst, size_t count) {
    if (count == 0u) return;
    if constexpr (std::is_trivially_default_constructible_v<T> && std::is_trivially_copyable_v<T>) {
        bs_mem_zero(nullptr, dst, static_cast<uint64_t>(count) * sizeof(T));
    } else {
        bs_mem_zero(nullptr, dst, static_cast<uint64_t>(count) * sizeof(T));
        for (size_t i = 0u; i < count; ++i) {
            ::new (static_cast<void *>(dst + i)) T;
        }
    }
}

template <typename T>
inline void destroy_range(T *dst, size_t count) noexcept {
    if constexpr (!std::is_trivially_destructible_v<T>) {
        for (size_t i = count; i > 0u; --i) {
            dst[i - 1u].~T();
        }
    } else {
        (void)dst;
        (void)count;
    }
}

} // namespace detail

/* ---- Typed POD Copy / Zero / Fill / Swap / String Compare ---- */

template <typename T>
inline void copy_obj(T &dst, const T &src, bs_mem_t *mem = nullptr) noexcept {
    static_assert(std::is_trivially_copyable_v<T>, "bs_mem::copy_obj requires trivially copyable T");
    bs_mem_copy(mem, &dst, sizeof(T), &src, sizeof(T));
}

template <typename T>
inline void zero_obj(T &dst, bs_mem_t *mem = nullptr) noexcept {
    static_assert(std::is_trivially_copyable_v<T>, "bs_mem::zero_obj requires trivially copyable T");
    bs_mem_zero(mem, &dst, sizeof(T));
}

template <typename T>
inline void fill_n(T *dst, size_t n, const T &val) {
    if (!dst || n == 0u) return;
    if constexpr (sizeof(T) == 1u && std::is_trivially_copyable_v<T>) {
        uint8_t b = 0u;
        bs_mem_copy(nullptr, &b, 1u, &val, 1u);
        bs_mem_fill(nullptr, dst, b, static_cast<uint64_t>(n));
    } else {
        for (size_t i = 0u; i < n; ++i) {
            detail::copy_elem(dst + i, val);
        }
    }
}

template <typename T>
inline void swap_val(T &a, T &b) {
    if (&a == &b) return;
    if constexpr (std::is_trivially_copyable_v<T> && sizeof(T) >= 16u) {
        alignas(T) uint8_t tmp[sizeof(T)];
        bs_mem_copy(nullptr, tmp, sizeof(T), &a, sizeof(T));
        bs_mem_copy(nullptr, &a, sizeof(T), &b, sizeof(T));
        bs_mem_copy(nullptr, &b, sizeof(T), tmp, sizeof(T));
    } else {
        T tmp(std::move(a));
        a = std::move(b);
        b = std::move(tmp);
    }
}

/* ---- StrView (zero-libc++ string slice; replaces std::string_view, zero _memcmp) ---- */

class StrView {
public:
    static constexpr size_t npos = ~static_cast<size_t>(0u);

    constexpr StrView() noexcept : data_(nullptr), len_(0u) {}
    constexpr StrView(const char *s) noexcept : data_(s), len_(detail::cstr_len(s)) {}
    constexpr StrView(const char *s, size_t n) noexcept : data_(s), len_(n) {}

    constexpr const char *data() const noexcept { return data_; }
    constexpr size_t size() const noexcept { return len_; }
    constexpr size_t length() const noexcept { return len_; }
    constexpr bool empty() const noexcept { return len_ == 0u; }
    constexpr char operator[](size_t i) const noexcept { return data_[i]; }
    constexpr char front() const noexcept { return data_[0]; }
    constexpr char back() const noexcept { return data_[len_ - 1u]; }
    constexpr const char *begin() const noexcept { return data_; }
    constexpr const char *end() const noexcept { return data_ ? (data_ + len_) : nullptr; }

    constexpr StrView substr(size_t pos, size_t count = npos) const noexcept {
        if (pos >= len_) return StrView();
        size_t avail = len_ - pos;
        return StrView(data_ + pos, (count < avail) ? count : avail);
    }

    constexpr void remove_prefix(size_t n) noexcept {
        if (n > len_) n = len_;
        data_ += n;
        len_ -= n;
    }

    constexpr void remove_suffix(size_t n) noexcept {
        if (n > len_) n = len_;
        len_ -= n;
    }

    size_t find(char c, size_t pos = 0u) const noexcept {
        if (!data_ || pos >= len_) return npos;
        const void *hit = bs_mem_find(data_ + pos, static_cast<uint64_t>(len_ - pos), &c, 1ull);
        return hit ? static_cast<size_t>(static_cast<const char *>(hit) - data_) : npos;
    }

    size_t find(StrView needle, size_t pos = 0u) const noexcept {
        if (needle.empty()) return (pos <= len_) ? pos : npos;
        if (!data_ || pos >= len_ || needle.len_ > len_ - pos) return npos;
        const void *hit = bs_mem_find(data_ + pos, static_cast<uint64_t>(len_ - pos),
                                      needle.data_, static_cast<uint64_t>(needle.len_));
        return hit ? static_cast<size_t>(static_cast<const char *>(hit) - data_) : npos;
    }

    size_t rfind(char c, size_t pos = npos) const noexcept {
        if (!data_ || len_ == 0u) return npos;
        size_t i = (pos < len_) ? pos : (len_ - 1u);
        for (;;) {
            if (data_[i] == c) return i;
            if (i == 0u) break;
            --i;
        }
        return npos;
    }

    size_t rfind(StrView needle, size_t pos = npos) const noexcept {
        if (needle.len_ > len_) return npos;
        if (needle.len_ == 0u) return (pos < len_) ? pos : len_;
        size_t max_i = len_ - needle.len_;
        size_t i = (pos < max_i) ? pos : max_i;
        for (;;) {
            if (bs_mem_cmp(data_ + i, needle.data_, static_cast<uint64_t>(needle.len_)) == 0) return i;
            if (i == 0u) break;
            --i;
        }
        return npos;
    }

    bool starts_with(StrView pfx) const noexcept {
        if (pfx.len_ > len_) return false;
        if (pfx.len_ == 0u) return true;
        return bs_mem_cmp(data_, pfx.data_, static_cast<uint64_t>(pfx.len_)) == 0;
    }

    bool ends_with(StrView sfx) const noexcept {
        if (sfx.len_ > len_) return false;
        if (sfx.len_ == 0u) return true;
        return bs_mem_cmp(data_ + (len_ - sfx.len_), sfx.data_, static_cast<uint64_t>(sfx.len_)) == 0;
    }

private:
    const char *data_;
    size_t len_;
};

inline int str_cmp(StrView a, StrView b) noexcept {
    size_t n = (a.size() < b.size()) ? a.size() : b.size();
    if (n > 0u) {
        int c = bs_mem_cmp(a.data(), b.data(), static_cast<uint64_t>(n));
        if (c != 0) return c;
    }
    if (a.size() < b.size()) return -1;
    if (a.size() > b.size()) return 1;
    return 0;
}

inline bool str_eq(StrView a, StrView b) noexcept {
    if (a.size() != b.size()) return false;
    if (a.empty()) return true;
    return bs_mem_cmp(a.data(), b.data(), static_cast<uint64_t>(a.size())) == 0;
}

inline bool operator==(StrView a, StrView b) noexcept { return str_eq(a, b); }
inline bool operator!=(StrView a, StrView b) noexcept { return !str_eq(a, b); }
inline bool operator<(StrView a, StrView b) noexcept  { return str_cmp(a, b) < 0; }
inline bool operator==(StrView a, const char *b) noexcept { return str_eq(a, StrView(b)); }
inline bool operator!=(StrView a, const char *b) noexcept { return !str_eq(a, StrView(b)); }
inline bool operator==(const char *a, StrView b) noexcept { return str_eq(StrView(a), b); }
inline bool operator!=(const char *a, StrView b) noexcept { return !str_eq(StrView(a), b); }

/* ---- Typed Object & Array Allocation (replaces C++ operator new/delete) ---- */

template <typename T, typename... Args>
inline T *create_on(bs_mem_t *mem, Args &&...args) {
    void *p = detail::alloc_zeroed(mem, sizeof(T), detail::kAlign<T>);
    if (!p) return nullptr;
    if constexpr (sizeof...(Args) == 0u) {
        if constexpr (std::is_trivially_default_constructible_v<T>) {
            return static_cast<T *>(p);
        } else {
            return ::new (p) T;
        }
    } else {
        return ::new (p) T(std::forward<Args>(args)...);
    }
}

template <typename T, typename... Args>
inline T *create(Args &&...args) {
    return create_on<T>(nullptr, std::forward<Args>(args)...);
}

template <typename T>
inline void destroy_on(bs_mem_t *mem, T *p) noexcept {
    if (!p) return;
    if constexpr (!std::is_trivially_destructible_v<T>) {
        p->~T();
    }
    bs_mem_host_free(mem, p);
}

template <typename T>
inline void destroy(T *p) noexcept {
    destroy_on<T>(nullptr, p);
}

template <typename T>
inline T *create_array_on(bs_mem_t *mem, size_t count) {
    if (count == 0u) return nullptr;
    if (count > static_cast<size_t>(UINT64_MAX / sizeof(T))) return nullptr;
    void *p = detail::alloc_zeroed(mem, static_cast<uint64_t>(count) * sizeof(T), detail::kAlign<T>);
    if (!p) return nullptr;
    T *arr = static_cast<T *>(p);
    if constexpr (!std::is_trivially_default_constructible_v<T>) {
        for (size_t i = 0u; i < count; ++i) {
            ::new (static_cast<void *>(arr + i)) T;
        }
    }
    return arr;
}

template <typename T>
inline T *create_array(size_t count) {
    return create_array_on<T>(nullptr, count);
}

template <typename T>
inline void destroy_array_on(bs_mem_t *mem, T *p, size_t count) noexcept {
    if (!p) return;
    detail::destroy_range(p, count);
    bs_mem_host_free(mem, p);
}

template <typename T>
inline void destroy_array(T *p, size_t count) noexcept {
    destroy_array_on<T>(nullptr, p, count);
}

/* ---- Unique<T> (replaces std::unique_ptr) ---- */

template <typename T>
class Unique {
public:
    Unique() noexcept : ptr_(nullptr) {}
    Unique(std::nullptr_t) noexcept : ptr_(nullptr) {}
    explicit Unique(T *p) noexcept : ptr_(p) {}
    ~Unique() noexcept { destroy(ptr_); }

    Unique(const Unique &) = delete;
    Unique &operator=(const Unique &) = delete;

    Unique(Unique &&o) noexcept : ptr_(o.ptr_) { o.ptr_ = nullptr; }
    Unique &operator=(Unique &&o) noexcept {
        if (this != &o) {
            destroy(ptr_);
            ptr_ = o.ptr_;
            o.ptr_ = nullptr;
        }
        return *this;
    }
    Unique &operator=(std::nullptr_t) noexcept {
        reset(nullptr);
        return *this;
    }

    T *get() const noexcept { return ptr_; }
    T &operator*() const noexcept { return *ptr_; }
    T *operator->() const noexcept { return ptr_; }
    explicit operator bool() const noexcept { return ptr_ != nullptr; }

    T *release() noexcept {
        T *p = ptr_;
        ptr_ = nullptr;
        return p;
    }

    void reset(T *p = nullptr) noexcept {
        if (ptr_ != p) {
            destroy(ptr_);
            ptr_ = p;
        }
    }

private:
    T *ptr_;
};

template <typename T, typename... Args>
inline Unique<T> make_unique(Args &&...args) {
    return Unique<T>(create<T>(std::forward<Args>(args)...));
}

/* ---- Shared<T> (atomic refcounted handle; replaces std::shared_ptr, ObjC++ block safe) ---- */

template <typename T>
class Shared {
public:
    Shared() noexcept : blk_(nullptr) {}
    Shared(std::nullptr_t) noexcept : blk_(nullptr) {}

    Shared(const Shared &o) noexcept : blk_(o.blk_) {
        if (blk_) __atomic_add_fetch(&blk_->refs, 1u, __ATOMIC_RELAXED);
    }

    Shared(Shared &&o) noexcept : blk_(o.blk_) { o.blk_ = nullptr; }

    ~Shared() noexcept { release_block(); }

    Shared &operator=(const Shared &o) noexcept {
        if (this != &o) {
            if (o.blk_) __atomic_add_fetch(&o.blk_->refs, 1u, __ATOMIC_RELAXED);
            release_block();
            blk_ = o.blk_;
        }
        return *this;
    }

    Shared &operator=(Shared &&o) noexcept {
        if (this != &o) {
            release_block();
            blk_ = o.blk_;
            o.blk_ = nullptr;
        }
        return *this;
    }

    Shared &operator=(std::nullptr_t) noexcept {
        reset();
        return *this;
    }

    T *get() const noexcept { return blk_ ? blk_->ptr() : nullptr; }
    T &operator*() const noexcept { return *blk_->ptr(); }
    T *operator->() const noexcept { return blk_->ptr(); }
    explicit operator bool() const noexcept { return blk_ != nullptr; }

    void reset() noexcept {
        release_block();
        blk_ = nullptr;
    }

    template <typename U, typename... Args>
    friend Shared<U> make_shared_on(bs_mem_t *mem, Args &&...args);

private:
    struct Block {
        uint32_t refs;
        bs_mem_t *mem;
        alignas(T) uint8_t storage[sizeof(T)];
        T *ptr() noexcept { return reinterpret_cast<T *>(storage); }
    };

    explicit Shared(Block *b) noexcept : blk_(b) {}

    void release_block() noexcept {
        if (!blk_) return;
        if (__atomic_sub_fetch(&blk_->refs, 1u, __ATOMIC_ACQ_REL) == 0u) {
            bs_mem_t *m = blk_->mem;
            if constexpr (!std::is_trivially_destructible_v<T>) {
                blk_->ptr()->~T();
            }
            bs_mem_host_free(m, blk_);
        }
    }

    Block *blk_;
};

template <typename T, typename... Args>
inline Shared<T> make_shared_on(bs_mem_t *mem, Args &&...args) {
    using Block = typename Shared<T>::Block;
    void *raw = detail::alloc_zeroed(mem, sizeof(Block), detail::kAlign<Block>);
    if (!raw) return Shared<T>();
    Block *b = static_cast<Block *>(raw);
    b->refs = 1u;
    b->mem = mem;
    if constexpr (sizeof...(Args) == 0u) {
        if constexpr (!std::is_trivially_default_constructible_v<T>) {
            ::new (static_cast<void *>(b->storage)) T;
        }
    } else {
        ::new (static_cast<void *>(b->storage)) T(std::forward<Args>(args)...);
    }
    return Shared<T>(b);
}

template <typename T, typename... Args>
inline Shared<T> make_shared(Args &&...args) {
    return make_shared_on<T>(nullptr, std::forward<Args>(args)...);
}

/* ---- Vec<T> (replaces std::vector) ---- */

template <typename T>
class Vec {
public:
    using value_type = T;
    using iterator = T *;
    using const_iterator = const T *;

    template <bool IsConst>
    class RevIter {
    public:
        using Ptr = std::conditional_t<IsConst, const T *, T *>;
        using Ref = std::conditional_t<IsConst, const T &, T &>;
        explicit RevIter(Ptr p) noexcept : ptr_(p) {}
        Ref operator*() const noexcept { return *(ptr_ - 1); }
        Ptr operator->() const noexcept { return ptr_ - 1; }
        RevIter &operator++() noexcept { --ptr_; return *this; }
        bool operator==(const RevIter &o) const noexcept { return ptr_ == o.ptr_; }
        bool operator!=(const RevIter &o) const noexcept { return ptr_ != o.ptr_; }
    private:
        Ptr ptr_;
    };
    using reverse_iterator = RevIter<false>;
    using const_reverse_iterator = RevIter<true>;

    Vec() noexcept : data_(nullptr), len_(0u), cap_(0u) {}

    explicit Vec(size_t n) : data_(nullptr), len_(0u), cap_(0u) {
        resize(n);
    }

    Vec(size_t n, const T &val) : data_(nullptr), len_(0u), cap_(0u) {
        assign(n, val);
    }

    Vec(std::initializer_list<T> il) : data_(nullptr), len_(0u), cap_(0u) {
        assign(il);
    }

    template <typename It, typename = std::enable_if_t<!std::is_integral_v<It>>>
    Vec(It first, It last) : data_(nullptr), len_(0u), cap_(0u) {
        assign(first, last);
    }

    Vec(const Vec &o) : data_(nullptr), len_(0u), cap_(0u) {
        if (o.len_ > 0u) {
            reserve(o.len_);
            if constexpr (std::is_trivially_copyable_v<T>) {
                bs_mem_copy(nullptr, data_, static_cast<uint64_t>(cap_) * sizeof(T),
                            o.data_, static_cast<uint64_t>(o.len_) * sizeof(T));
            } else {
                for (size_t i = 0u; i < o.len_; ++i) {
                    detail::construct_copy_elem(data_ + i, o.data_[i]);
                }
            }
            len_ = o.len_;
        }
    }

    Vec(Vec &&o) noexcept : data_(o.data_), len_(o.len_), cap_(o.cap_) {
        o.data_ = nullptr;
        o.len_ = 0u;
        o.cap_ = 0u;
    }

    ~Vec() noexcept {
        clear();
        if (data_) bs_mem_host_free(nullptr, data_);
    }

    Vec &operator=(const Vec &o) {
        if (this == &o) return *this;
        clear();
        if (o.len_ > 0u) {
            reserve(o.len_);
            if constexpr (std::is_trivially_copyable_v<T>) {
                bs_mem_copy(nullptr, data_, static_cast<uint64_t>(cap_) * sizeof(T),
                            o.data_, static_cast<uint64_t>(o.len_) * sizeof(T));
            } else {
                for (size_t i = 0u; i < o.len_; ++i) {
                    detail::construct_copy_elem(data_ + i, o.data_[i]);
                }
            }
            len_ = o.len_;
        }
        return *this;
    }

    Vec &operator=(Vec &&o) noexcept {
        if (this != &o) {
            clear();
            if (data_) bs_mem_host_free(nullptr, data_);
            data_ = o.data_;
            len_ = o.len_;
            cap_ = o.cap_;
            o.data_ = nullptr;
            o.len_ = 0u;
            o.cap_ = 0u;
        }
        return *this;
    }

    Vec &operator=(std::initializer_list<T> il) {
        assign(il);
        return *this;
    }

    size_t size() const noexcept { return len_; }
    size_t capacity() const noexcept { return cap_; }
    bool empty() const noexcept { return len_ == 0u; }

    T *data() noexcept { return data_; }
    const T *data() const noexcept { return data_; }

    T &operator[](size_t i) noexcept { return data_[i]; }
    const T &operator[](size_t i) const noexcept { return data_[i]; }
    T &at(size_t i) noexcept { return data_[i]; }
    const T &at(size_t i) const noexcept { return data_[i]; }

    T &front() noexcept { return data_[0]; }
    const T &front() const noexcept { return data_[0]; }
    T &back() noexcept { return data_[len_ - 1u]; }
    const T &back() const noexcept { return data_[len_ - 1u]; }

    iterator begin() noexcept { return data_; }
    iterator end() noexcept { return data_ + len_; }
    const_iterator begin() const noexcept { return data_; }
    const_iterator end() const noexcept { return data_ + len_; }
    const_iterator cbegin() const noexcept { return data_; }
    const_iterator cend() const noexcept { return data_ + len_; }
    reverse_iterator rbegin() noexcept { return reverse_iterator(data_ + len_); }
    reverse_iterator rend() noexcept { return reverse_iterator(data_); }
    const_reverse_iterator rbegin() const noexcept { return const_reverse_iterator(data_ + len_); }
    const_reverse_iterator rend() const noexcept { return const_reverse_iterator(data_); }

    void clear() noexcept {
        detail::destroy_range(data_, len_);
        len_ = 0u;
    }

    void reserve(size_t new_cap) {
        if (new_cap <= cap_) return;
        reallocate(new_cap);
    }

    void shrink_to_fit() {
        if (len_ == 0u) {
            if (data_) {
                bs_mem_host_free(nullptr, data_);
                data_ = nullptr;
                cap_ = 0u;
            }
        } else if (len_ < cap_) {
            reallocate(len_);
        }
    }

    void resize(size_t n) {
        if (n < len_) {
            detail::destroy_range(data_ + n, len_ - n);
            len_ = n;
        } else if (n > len_) {
            if (n > cap_) reallocate(grow_cap(n));
            detail::default_init_range(data_ + len_, n - len_);
            len_ = n;
        }
    }

    void resize(size_t n, const T &val) {
        if (n < len_) {
            detail::destroy_range(data_ + n, len_ - n);
            len_ = n;
        } else if (n > len_) {
            bool aliased = (data_ && &val >= data_ && &val < data_ + len_);
            size_t idx = aliased ? static_cast<size_t>(&val - data_) : 0u;
            if (n > cap_) reallocate(grow_cap(n));
            const T &src = aliased ? data_[idx] : val;
            if constexpr (sizeof(T) == 1u && std::is_trivially_copyable_v<T>) {
                uint8_t b = 0u;
                bs_mem_copy(nullptr, &b, 1u, &src, 1u);
                bs_mem_fill(nullptr, data_ + len_, b, static_cast<uint64_t>(n - len_));
            } else {
                for (size_t i = len_; i < n; ++i) {
                    detail::construct_copy_elem(data_ + i, src);
                }
            }
            len_ = n;
        }
    }

    void assign(size_t n, const T &val) {
        bool aliased = (data_ && &val >= data_ && &val < data_ + len_);
        if (aliased) {
            T copy_val(val);
            assign(n, copy_val);
            return;
        }
        clear();
        if (n > 0u) {
            if (n > cap_) reallocate(n);
            if constexpr (sizeof(T) == 1u && std::is_trivially_copyable_v<T>) {
                uint8_t b = 0u;
                bs_mem_copy(nullptr, &b, 1u, &val, 1u);
                bs_mem_fill(nullptr, data_, b, static_cast<uint64_t>(n));
            } else {
                for (size_t i = 0u; i < n; ++i) {
                    detail::construct_copy_elem(data_ + i, val);
                }
            }
            len_ = n;
        }
    }

    void assign(std::initializer_list<T> il) {
        clear();
        if (il.size() > 0u) {
            if (il.size() > cap_) reallocate(il.size());
            if constexpr (std::is_trivially_copyable_v<T>) {
                bs_mem_copy(nullptr, data_, static_cast<uint64_t>(cap_) * sizeof(T),
                            il.begin(), static_cast<uint64_t>(il.size()) * sizeof(T));
            } else {
                size_t i = 0u;
                for (const T &v : il) {
                    detail::construct_copy_elem(data_ + i, v);
                    ++i;
                }
            }
            len_ = il.size();
        }
    }

    template <typename It, typename = std::enable_if_t<!std::is_integral_v<It>>>
    void assign(It first, It last) {
        clear();
        if constexpr (std::is_pointer_v<It> && std::is_trivially_copyable_v<T> &&
                      std::is_same_v<std::remove_cv_t<std::remove_pointer_t<It>>, T>) {
            size_t n = static_cast<size_t>(last - first);
            if (n > 0u) {
                if (n > cap_) reallocate(n);
                bs_mem_copy(nullptr, data_, static_cast<uint64_t>(cap_) * sizeof(T),
                            first, static_cast<uint64_t>(n) * sizeof(T));
                len_ = n;
            }
        } else {
            for (It it = first; it != last; ++it) {
                push_back(*it);
            }
        }
    }

    void push_back(const T &val) {
        if (len_ == cap_) {
            bool aliased = (data_ && &val >= data_ && &val < data_ + len_);
            size_t idx = aliased ? static_cast<size_t>(&val - data_) : 0u;
            reallocate(grow_cap(len_ + 1u));
            detail::construct_copy_elem(data_ + len_, aliased ? data_[idx] : val);
        } else {
            detail::construct_copy_elem(data_ + len_, val);
        }
        ++len_;
    }

    void push_back(T &&val) {
        if (len_ == cap_) {
            bool aliased = (data_ && &val >= data_ && &val < data_ + len_);
            size_t idx = aliased ? static_cast<size_t>(&val - data_) : 0u;
            reallocate(grow_cap(len_ + 1u));
            detail::construct_move_elem(data_ + len_, std::move(aliased ? data_[idx] : val));
        } else {
            detail::construct_move_elem(data_ + len_, std::move(val));
        }
        ++len_;
    }

    template <typename... Args>
    T &emplace_back(Args &&...args) {
        if (len_ == cap_) reallocate(grow_cap(len_ + 1u));
        T *slot = data_ + len_;
        if constexpr (sizeof...(Args) == 0u) {
            detail::default_init_range(slot, 1u);
        } else {
            ::new (static_cast<void *>(slot)) T(std::forward<Args>(args)...);
        }
        ++len_;
        return *slot;
    }

    void pop_back() noexcept {
        if (len_ == 0u) return;
        --len_;
        if constexpr (!std::is_trivially_destructible_v<T>) {
            data_[len_].~T();
        }
    }

    iterator insert(const_iterator pos, const T &val) {
        size_t idx = data_ ? static_cast<size_t>(pos - data_) : 0u;
        bool aliased = (data_ && &val >= data_ && &val < data_ + len_);
        size_t src_idx = aliased ? static_cast<size_t>(&val - data_) : 0u;
        if (len_ == cap_) reallocate(grow_cap(len_ + 1u));
        const T &src = aliased ? data_[src_idx] : val;
        if (idx < len_) {
            if constexpr (std::is_trivially_copyable_v<T>) {
                bs_mem_copy(nullptr, data_ + idx + 1u,
                            static_cast<uint64_t>(cap_ - idx - 1u) * sizeof(T),
                            data_ + idx, static_cast<uint64_t>(len_ - idx) * sizeof(T));
            } else {
                detail::construct_move_elem(data_ + len_, std::move(data_[len_ - 1u]));
                for (size_t i = len_ - 1u; i > idx; --i) {
                    detail::move_assign_elem(data_ + i, std::move(data_[i - 1u]));
                }
                data_[idx].~T();
            }
        }
        if (aliased && src_idx >= idx) {
            detail::construct_copy_elem(data_ + idx, data_[src_idx + 1u]);
        } else {
            detail::construct_copy_elem(data_ + idx, src);
        }
        ++len_;
        return data_ + idx;
    }

    template <typename It, typename = std::enable_if_t<!std::is_integral_v<It>>>
    iterator insert(const_iterator pos, It first, It last) {
        size_t idx = data_ ? static_cast<size_t>(pos - data_) : 0u;
        if constexpr (std::is_pointer_v<It> && std::is_trivially_copyable_v<T> &&
                      std::is_same_v<std::remove_cv_t<std::remove_pointer_t<It>>, T>) {
            size_t count = static_cast<size_t>(last - first);
            if (count == 0u) return data_ + idx;
            if (len_ + count > cap_) reallocate(grow_cap(len_ + count));
            if (idx < len_) {
                bs_mem_copy(nullptr, data_ + idx + count,
                            static_cast<uint64_t>(cap_ - idx - count) * sizeof(T),
                            data_ + idx, static_cast<uint64_t>(len_ - idx) * sizeof(T));
            }
            bs_mem_copy(nullptr, data_ + idx,
                        static_cast<uint64_t>(cap_ - idx) * sizeof(T),
                        first, static_cast<uint64_t>(count) * sizeof(T));
            len_ += count;
            return data_ + idx;
        } else {
            Vec<T> tmp(first, last);
            if (tmp.empty()) return data_ + idx;
            size_t count = tmp.size();
            if (len_ + count > cap_) reallocate(grow_cap(len_ + count));
            for (size_t i = 0u; i < count; ++i) {
                insert(data_ + idx + i, tmp[i]);
            }
            return data_ + idx;
        }
    }

    iterator insert(const_iterator pos, std::initializer_list<T> il) {
        return insert(pos, il.begin(), il.end());
    }

    iterator erase(const_iterator pos) {
        return erase(pos, pos + 1u);
    }

    iterator erase(const_iterator first, const_iterator last) {
        if (!data_ || first >= last) return data_ + (data_ ? static_cast<size_t>(first - data_) : 0u);
        size_t s = static_cast<size_t>(first - data_);
        size_t e = static_cast<size_t>(last - data_);
        size_t count = e - s;
        size_t tail = len_ - e;
        if constexpr (std::is_trivially_copyable_v<T>) {
            if (tail > 0u) {
                bs_mem_copy(nullptr, data_ + s, static_cast<uint64_t>(cap_ - s) * sizeof(T),
                            data_ + e, static_cast<uint64_t>(tail) * sizeof(T));
            }
        } else {
            for (size_t i = 0u; i < tail; ++i) {
                detail::move_assign_elem(data_ + s + i, std::move(data_[e + i]));
            }
            detail::destroy_range(data_ + len_ - count, count);
        }
        len_ -= count;
        return data_ + s;
    }

    void swap(Vec &o) noexcept {
        T *td = data_; data_ = o.data_; o.data_ = td;
        size_t tl = len_; len_ = o.len_; o.len_ = tl;
        size_t tc = cap_; cap_ = o.cap_; o.cap_ = tc;
    }

    bool operator==(const Vec &o) const {
        if (len_ != o.len_) return false;
        for (size_t i = 0u; i < len_; ++i) {
            if (!(data_[i] == o.data_[i])) return false;
        }
        return true;
    }

    bool operator!=(const Vec &o) const { return !(*this == o); }

private:
    size_t grow_cap(size_t need) const noexcept {
        size_t c = (cap_ == 0u) ? 8u : cap_;
        while (c < need) c = (c < 1024u) ? (c * 2u) : (c + c / 2u);
        return c;
    }

    void reallocate(size_t new_cap) {
        void *raw = bs_mem_host_alloc(nullptr, static_cast<uint64_t>(new_cap) * sizeof(T),
                                      detail::kAlign<T>);
        T *next = static_cast<T *>(raw);
        if (len_ > 0u) {
            if constexpr (std::is_trivially_copyable_v<T>) {
                bs_mem_copy(nullptr, next, static_cast<uint64_t>(new_cap) * sizeof(T),
                            data_, static_cast<uint64_t>(len_) * sizeof(T));
            } else {
                for (size_t i = 0u; i < len_; ++i) {
                    detail::construct_move_elem(next + i, std::move(data_[i]));
                    data_[i].~T();
                }
            }
        }
        if (data_) bs_mem_host_free(nullptr, data_);
        data_ = next;
        cap_ = new_cap;
    }

    T *data_;
    size_t len_;
    size_t cap_;
};

/* ---- Str (owned null-terminated string; replaces std::string) ---- */

class Str {
public:
    static constexpr size_t npos = ~static_cast<size_t>(0u);

    Str() noexcept : data_(nullptr), len_(0u), cap_(0u) {}

    Str(const char *s) : data_(nullptr), len_(0u), cap_(0u) {
        if (s) append(s, detail::cstr_len(s));
    }

    Str(const char *s, size_t n) : data_(nullptr), len_(0u), cap_(0u) {
        if (s && n > 0u) append(s, n);
    }

    Str(StrView sv) : data_(nullptr), len_(0u), cap_(0u) {
        if (!sv.empty()) append(sv.data(), sv.size());
    }

    Str(size_t n, char c) : data_(nullptr), len_(0u), cap_(0u) {
        if (n > 0u) {
            reserve(n);
            bs_mem_fill(nullptr, data_, static_cast<uint8_t>(c), static_cast<uint64_t>(n));
            len_ = n;
            data_[len_] = '\0';
        }
    }

    Str(const Str &o) : data_(nullptr), len_(0u), cap_(0u) {
        if (o.len_ > 0u) append(o.data_, o.len_);
    }

    Str(Str &&o) noexcept : data_(o.data_), len_(o.len_), cap_(o.cap_) {
        o.data_ = nullptr;
        o.len_ = 0u;
        o.cap_ = 0u;
    }

    ~Str() noexcept {
        if (data_) bs_mem_host_free(nullptr, data_);
    }

    Str &operator=(const Str &o) {
        if (this != &o) {
            clear();
            if (o.len_ > 0u) append(o.data_, o.len_);
        }
        return *this;
    }

    Str &operator=(Str &&o) noexcept {
        if (this != &o) {
            if (data_) bs_mem_host_free(nullptr, data_);
            data_ = o.data_;
            len_ = o.len_;
            cap_ = o.cap_;
            o.data_ = nullptr;
            o.len_ = 0u;
            o.cap_ = 0u;
        }
        return *this;
    }

    Str &operator=(const char *s) {
        clear();
        if (s) append(s, detail::cstr_len(s));
        return *this;
    }

    Str &operator=(StrView sv) {
        clear();
        if (!sv.empty()) append(sv.data(), sv.size());
        return *this;
    }

    const char *c_str() const noexcept { return data_ ? data_ : kEmpty; }
    const char *data() const noexcept { return data_ ? data_ : kEmpty; }
    char *data() noexcept { return data_; }
    size_t size() const noexcept { return len_; }
    size_t length() const noexcept { return len_; }
    size_t capacity() const noexcept { return cap_; }
    bool empty() const noexcept { return len_ == 0u; }

    char &operator[](size_t i) noexcept { return data_[i]; }
    const char &operator[](size_t i) const noexcept { return data_[i]; }
    char &front() noexcept { return data_[0]; }
    const char &front() const noexcept { return data_[0]; }
    char &back() noexcept { return data_[len_ - 1u]; }
    const char &back() const noexcept { return data_[len_ - 1u]; }

    char *begin() noexcept { return data_; }
    char *end() noexcept { return data_ ? data_ + len_ : nullptr; }
    const char *begin() const noexcept { return data(); }
    const char *end() const noexcept { return data() + len_; }

    operator StrView() const noexcept { return StrView(data(), len_); }

    void clear() noexcept {
        len_ = 0u;
        if (data_) data_[0] = '\0';
    }

    void reserve(size_t need) {
        if (need <= cap_) return;
        size_t new_cap = (cap_ == 0u) ? 24u : cap_;
        while (new_cap < need) new_cap *= 2u;
        char *next = static_cast<char *>(bs_mem_host_alloc(nullptr, static_cast<uint64_t>(new_cap + 1u), 16u));
        if (len_ > 0u && data_) {
            bs_mem_copy(nullptr, next, static_cast<uint64_t>(new_cap + 1u), data_, static_cast<uint64_t>(len_));
        }
        next[len_] = '\0';
        if (data_) bs_mem_host_free(nullptr, data_);
        data_ = next;
        cap_ = new_cap;
    }

    void resize(size_t n, char c = '\0') {
        if (n < len_) {
            len_ = n;
            if (data_) data_[len_] = '\0';
        } else if (n > len_) {
            reserve(n);
            bs_mem_fill(nullptr, data_ + len_, static_cast<uint8_t>(c), static_cast<uint64_t>(n - len_));
            len_ = n;
            data_[len_] = '\0';
        }
    }

    void push_back(char c) {
        if (len_ + 1u > cap_) reserve(len_ + 1u);
        data_[len_++] = c;
        data_[len_] = '\0';
    }

    void pop_back() noexcept {
        if (len_ > 0u) {
            --len_;
            data_[len_] = '\0';
        }
    }

    Str &append(const char *s, size_t n) {
        if (!s || n == 0u) return *this;
        bool aliased = (data_ && s >= data_ && s < data_ + len_);
        size_t off = aliased ? static_cast<size_t>(s - data_) : 0u;
        if (len_ + n > cap_) reserve(len_ + n);
        const char *src = aliased ? (data_ + off) : s;
        bs_mem_copy(nullptr, data_ + len_, static_cast<uint64_t>(cap_ - len_ + 1u),
                    src, static_cast<uint64_t>(n));
        len_ += n;
        data_[len_] = '\0';
        return *this;
    }

    Str &append(const char *s) { return s ? append(s, detail::cstr_len(s)) : *this; }
    Str &append(StrView sv) { return append(sv.data(), sv.size()); }
    Str &append(const Str &o) { return append(o.data(), o.size()); }
    Str &append(size_t n, char c) {
        if (n == 0u) return *this;
        if (len_ + n > cap_) reserve(len_ + n);
        bs_mem_fill(nullptr, data_ + len_, static_cast<uint8_t>(c), static_cast<uint64_t>(n));
        len_ += n;
        data_[len_] = '\0';
        return *this;
    }

    Str &operator+=(char c) { push_back(c); return *this; }
    Str &operator+=(const char *s) { return append(s); }
    Str &operator+=(StrView sv) { return append(sv); }
    Str &operator+=(const Str &o) { return append(o); }

    Str substr(size_t pos, size_t count = npos) const {
        if (pos >= len_) return Str();
        size_t avail = len_ - pos;
        size_t n = (count < avail) ? count : avail;
        return Str(data_ + pos, n);
    }

    size_t find(char c, size_t pos = 0u) const noexcept {
        if (pos >= len_) return npos;
        const void *hit = bs_mem_find(data_ + pos, static_cast<uint64_t>(len_ - pos), &c, 1ull);
        return hit ? static_cast<size_t>(static_cast<const char *>(hit) - data_) : npos;
    }

    size_t find(StrView needle, size_t pos = 0u) const noexcept {
        if (needle.empty()) return (pos <= len_) ? pos : npos;
        if (pos >= len_ || needle.size() > len_ - pos) return npos;
        const void *hit = bs_mem_find(data_ + pos, static_cast<uint64_t>(len_ - pos),
                                      needle.data(), static_cast<uint64_t>(needle.size()));
        return hit ? static_cast<size_t>(static_cast<const char *>(hit) - data_) : npos;
    }

    size_t find(const char *needle, size_t pos = 0u) const noexcept {
        return find(StrView(needle ? needle : "", detail::cstr_len(needle)), pos);
    }

    size_t rfind(char c, size_t pos = npos) const noexcept {
        if (len_ == 0u) return npos;
        size_t i = (pos < len_) ? pos : (len_ - 1u);
        for (;;) {
            if (data_[i] == c) return i;
            if (i == 0u) break;
            --i;
        }
        return npos;
    }

    size_t rfind(StrView needle, size_t pos = npos) const noexcept {
        return StrView(data(), len_).rfind(needle, pos);
    }

    size_t rfind(const char *needle, size_t pos = npos) const noexcept {
        return StrView(data(), len_).rfind(StrView(needle ? needle : "", detail::cstr_len(needle)), pos);
    }

    bool starts_with(StrView pfx) const noexcept {
        if (pfx.size() > len_) return false;
        if (pfx.empty()) return true;
        return bs_mem_cmp(data(), pfx.data(), static_cast<uint64_t>(pfx.size())) == 0;
    }

    bool ends_with(StrView sfx) const noexcept {
        if (sfx.size() > len_) return false;
        if (sfx.empty()) return true;
        return bs_mem_cmp(data() + (len_ - sfx.size()), sfx.data(), static_cast<uint64_t>(sfx.size())) == 0;
    }

    int compare(StrView o) const noexcept {
        return str_cmp(StrView(data(), len_), o);
    }

private:
    static constexpr char kEmpty[1] = { '\0' };
    char *data_;
    size_t len_;
    size_t cap_;
};

inline bool operator==(const Str &a, const Str &b) noexcept { return str_eq(a, b); }
inline bool operator!=(const Str &a, const Str &b) noexcept { return !str_eq(a, b); }
inline bool operator<(const Str &a, const Str &b) noexcept { return str_cmp(a, b) < 0; }
inline bool operator==(const Str &a, const char *b) noexcept {
    return str_eq(a, StrView(b ? b : "", detail::cstr_len(b)));
}
inline bool operator!=(const Str &a, const char *b) noexcept { return !(a == b); }
inline bool operator==(const char *a, const Str &b) noexcept { return b == a; }
inline bool operator!=(const char *a, const Str &b) noexcept { return !(b == a); }
inline bool operator==(const Str &a, StrView b) noexcept { return str_eq(a, b); }
inline bool operator!=(const Str &a, StrView b) noexcept { return !str_eq(a, b); }
inline bool operator==(StrView a, const Str &b) noexcept { return str_eq(a, b); }
inline bool operator!=(StrView a, const Str &b) noexcept { return !str_eq(a, b); }

inline Str operator+(const Str &a, const Str &b) {
    Str r; r.reserve(a.size() + b.size()); r.append(a); r.append(b); return r;
}
inline Str operator+(const Str &a, const char *b) {
    size_t bl = detail::cstr_len(b);
    Str r; r.reserve(a.size() + bl); r.append(a); r.append(b, bl); return r;
}
inline Str operator+(const char *a, const Str &b) {
    size_t al = detail::cstr_len(a);
    Str r; r.reserve(al + b.size()); r.append(a, al); r.append(b); return r;
}
inline Str operator+(const Str &a, StrView b) {
    Str r; r.reserve(a.size() + b.size()); r.append(a); r.append(b); return r;
}
inline Str operator+(StrView a, const Str &b) {
    Str r; r.reserve(a.size() + b.size()); r.append(a); r.append(b); return r;
}

inline Str to_str(uint64_t v) {
    char buf[32];
    size_t n = 0u;
    do {
        buf[n++] = static_cast<char>('0' + (v % 10ull));
        v /= 10ull;
    } while (v != 0ull);
    char rev[32];
    for (size_t i = 0u; i < n; ++i) rev[i] = buf[n - 1u - i];
    return Str(rev, n);
}

inline Str to_str(int64_t v) {
    if (v < 0) {
        uint64_t mag = static_cast<uint64_t>(-(v + 1)) + 1ull;
        Str s;
        s.push_back('-');
        s.append(to_str(mag));
        return s;
    }
    return to_str(static_cast<uint64_t>(v));
}

inline Str to_str(uint32_t v) { return to_str(static_cast<uint64_t>(v)); }
inline Str to_str(int32_t v)  { return to_str(static_cast<int64_t>(v)); }
inline Str to_str(unsigned long v) { return to_str(static_cast<uint64_t>(v)); }
inline Str to_str(long v)          { return to_str(static_cast<int64_t>(v)); }

/* ---- Deque<T> (power-of-2 ring buffer; replaces std::deque) ---- */

template <typename T>
class Deque {
public:
    class Iterator {
    public:
        Iterator(Deque *dq, size_t idx) noexcept : dq_(dq), idx_(idx) {}
        T &operator*() const noexcept { return (*dq_)[idx_]; }
        T *operator->() const noexcept { return &(*dq_)[idx_]; }
        Iterator &operator++() noexcept { ++idx_; return *this; }
        Iterator operator+(ptrdiff_t n) const noexcept {
            return Iterator(dq_, static_cast<size_t>(static_cast<ptrdiff_t>(idx_) + n));
        }
        bool operator==(const Iterator &o) const noexcept { return idx_ == o.idx_; }
        bool operator!=(const Iterator &o) const noexcept { return idx_ != o.idx_; }
        size_t index() const noexcept { return idx_; }
    private:
        Deque *dq_;
        size_t idx_;
    };

    Deque() noexcept : data_(nullptr), cap_(0u), head_(0u), len_(0u) {}
    ~Deque() noexcept {
        clear();
        if (data_) bs_mem_host_free(nullptr, data_);
    }

    Deque(const Deque &) = delete;
    Deque &operator=(const Deque &) = delete;

    Deque(Deque &&o) noexcept : data_(o.data_), cap_(o.cap_), head_(o.head_), len_(o.len_) {
        o.data_ = nullptr; o.cap_ = 0u; o.head_ = 0u; o.len_ = 0u;
    }
    Deque &operator=(Deque &&o) noexcept {
        if (this != &o) {
            clear();
            if (data_) bs_mem_host_free(nullptr, data_);
            data_ = o.data_; cap_ = o.cap_; head_ = o.head_; len_ = o.len_;
            o.data_ = nullptr; o.cap_ = 0u; o.head_ = 0u; o.len_ = 0u;
        }
        return *this;
    }

    size_t size() const noexcept { return len_; }
    bool empty() const noexcept { return len_ == 0u; }

    T &operator[](size_t i) noexcept { return data_[(head_ + i) & (cap_ - 1u)]; }
    const T &operator[](size_t i) const noexcept { return data_[(head_ + i) & (cap_ - 1u)]; }
    T &front() noexcept { return data_[head_]; }
    const T &front() const noexcept { return data_[head_]; }
    T &back() noexcept { return data_[(head_ + len_ - 1u) & (cap_ - 1u)]; }
    const T &back() const noexcept { return data_[(head_ + len_ - 1u) & (cap_ - 1u)]; }

    Iterator begin() noexcept { return Iterator(this, 0u); }
    Iterator end() noexcept { return Iterator(this, len_); }

    void clear() noexcept {
        if constexpr (!std::is_trivially_destructible_v<T>) {
            for (size_t i = 0u; i < len_; ++i) {
                data_[(head_ + i) & (cap_ - 1u)].~T();
            }
        }
        head_ = 0u;
        len_ = 0u;
    }

    void push_back(const T &v) {
        if (len_ == cap_) grow();
        detail::construct_copy_elem(data_ + ((head_ + len_) & (cap_ - 1u)), v);
        ++len_;
    }

    void push_back(T &&v) {
        if (len_ == cap_) grow();
        detail::construct_move_elem(data_ + ((head_ + len_) & (cap_ - 1u)), std::move(v));
        ++len_;
    }

    template <typename... Args>
    T &emplace_back(Args &&...args) {
        if (len_ == cap_) grow();
        T *slot = data_ + ((head_ + len_) & (cap_ - 1u));
        ::new (static_cast<void *>(slot)) T(std::forward<Args>(args)...);
        ++len_;
        return *slot;
    }

    void push_front(const T &v) {
        if (len_ == cap_) grow();
        head_ = (head_ - 1u) & (cap_ - 1u);
        detail::construct_copy_elem(data_ + head_, v);
        ++len_;
    }

    void push_front(T &&v) {
        if (len_ == cap_) grow();
        head_ = (head_ - 1u) & (cap_ - 1u);
        detail::construct_move_elem(data_ + head_, std::move(v));
        ++len_;
    }

    void pop_front() noexcept {
        if (len_ == 0u) return;
        if constexpr (!std::is_trivially_destructible_v<T>) data_[head_].~T();
        head_ = (head_ + 1u) & (cap_ - 1u);
        --len_;
    }

    void pop_back() noexcept {
        if (len_ == 0u) return;
        --len_;
        if constexpr (!std::is_trivially_destructible_v<T>) {
            data_[(head_ + len_) & (cap_ - 1u)].~T();
        }
    }

    Iterator erase(Iterator it) {
        size_t idx = it.index();
        if (idx >= len_) return end();
        for (size_t i = idx; i + 1u < len_; ++i) {
            detail::move_assign_elem(&(*this)[i], std::move((*this)[i + 1u]));
        }
        pop_back();
        return Iterator(this, idx);
    }

private:
    void grow() {
        size_t new_cap = (cap_ == 0u) ? 16u : (cap_ * 2u);
        T *next = static_cast<T *>(bs_mem_host_alloc(nullptr, static_cast<uint64_t>(new_cap) * sizeof(T),
                                                     detail::kAlign<T>));
        for (size_t i = 0u; i < len_; ++i) {
            T &src = data_[(head_ + i) & (cap_ - 1u)];
            detail::construct_move_elem(next + i, std::move(src));
            if constexpr (!std::is_trivially_destructible_v<T>) src.~T();
        }
        if (data_) bs_mem_host_free(nullptr, data_);
        data_ = next;
        cap_ = new_cap;
        head_ = 0u;
    }

    T *data_;
    size_t cap_;
    size_t head_;
    size_t len_;
};

/* ---- Default Hasher ---- */

template <typename K, typename Enable = void>
struct Hash;

template <typename K>
struct Hash<K, std::enable_if_t<std::is_integral_v<K> || std::is_enum_v<K>>> {
    size_t operator()(K k) const noexcept {
        return static_cast<size_t>(bs_hash_mix64(static_cast<uint64_t>(k)));
    }
};

template <typename K>
struct Hash<K *, void> {
    size_t operator()(K *k) const noexcept {
        return static_cast<size_t>(bs_hash_mix64(reinterpret_cast<uintptr_t>(k)));
    }
};

template <>
struct Hash<Str, void> {
    size_t operator()(const Str &s) const noexcept {
        return static_cast<size_t>(bs_hash_fast64(s.data(), s.size()));
    }
};

template <>
struct Hash<StrView, void> {
    size_t operator()(StrView s) const noexcept {
        return static_cast<size_t>(bs_hash_fast64(s.data(), s.size()));
    }
};

/* ---- Map<K, V, H> (open-addressing flat hash map; replaces std::unordered_map) ---- */

template <typename K, typename V, typename H = Hash<K>>
class Map {
public:
    struct Entry {
        K first;
        V second;
    };

    template <bool IsConst>
    class Iter {
    public:
        using Ptr = std::conditional_t<IsConst, const Entry *, Entry *>;
        using Ref = std::conditional_t<IsConst, const Entry &, Entry &>;
        using Owner = std::conditional_t<IsConst, const Map *, Map *>;

        Iter(Owner m, size_t idx) noexcept : m_(m), idx_(idx) { advance(); }
        Ref operator*() const noexcept { return m_->entries_[idx_]; }
        Ptr operator->() const noexcept { return &m_->entries_[idx_]; }
        Iter &operator++() noexcept { ++idx_; advance(); return *this; }
        bool operator==(const Iter &o) const noexcept { return idx_ == o.idx_; }
        bool operator!=(const Iter &o) const noexcept { return idx_ != o.idx_; }
        size_t slot() const noexcept { return idx_; }
    private:
        void advance() noexcept {
            while (m_ && idx_ < m_->cap_ && m_->states_[idx_] != 1u) ++idx_;
        }
        Owner m_;
        size_t idx_;
    };

    using iterator = Iter<false>;
    using const_iterator = Iter<true>;

    Map() noexcept : states_(nullptr), entries_(nullptr), cap_(0u), len_(0u), used_(0u) {}

    Map(const Map &o) : states_(nullptr), entries_(nullptr), cap_(0u), len_(0u), used_(0u) {
        if (o.len_ > 0u) {
            reserve(o.len_);
            for (size_t i = 0u; i < o.cap_; ++i) {
                if (o.states_[i] == 1u) {
                    emplace(o.entries_[i].first, o.entries_[i].second);
                }
            }
        }
    }

    Map(Map &&o) noexcept
        : states_(o.states_), entries_(o.entries_), cap_(o.cap_), len_(o.len_), used_(o.used_) {
        o.states_ = nullptr; o.entries_ = nullptr; o.cap_ = 0u; o.len_ = 0u; o.used_ = 0u;
    }

    ~Map() noexcept { destroy_storage(); }

    Map &operator=(const Map &o) {
        if (this == &o) return *this;
        clear();
        if (o.len_ > 0u) {
            reserve(o.len_);
            for (size_t i = 0u; i < o.cap_; ++i) {
                if (o.states_[i] == 1u) emplace(o.entries_[i].first, o.entries_[i].second);
            }
        }
        return *this;
    }

    Map &operator=(Map &&o) noexcept {
        if (this != &o) {
            destroy_storage();
            states_ = o.states_; entries_ = o.entries_; cap_ = o.cap_; len_ = o.len_; used_ = o.used_;
            o.states_ = nullptr; o.entries_ = nullptr; o.cap_ = 0u; o.len_ = 0u; o.used_ = 0u;
        }
        return *this;
    }

    size_t size() const noexcept { return len_; }
    bool empty() const noexcept { return len_ == 0u; }

    iterator begin() noexcept { return iterator(this, 0u); }
    iterator end() noexcept { return iterator(this, cap_); }
    const_iterator begin() const noexcept { return const_iterator(this, 0u); }
    const_iterator end() const noexcept { return const_iterator(this, cap_); }

    void clear() noexcept {
        if (cap_ == 0u) return;
        for (size_t i = 0u; i < cap_; ++i) {
            if (states_[i] == 1u) {
                if constexpr (!std::is_trivially_destructible_v<Entry>) entries_[i].~Entry();
            }
        }
        bs_mem_zero(nullptr, states_, static_cast<uint64_t>(cap_));
        len_ = 0u;
        used_ = 0u;
    }

    void reserve(size_t count) {
        size_t need = (count * 10u) / 7u + 2u;
        if (need <= cap_) return;
        size_t nc = (cap_ == 0u) ? 16u : cap_;
        while (nc < need) nc *= 2u;
        rehash(nc);
    }

    iterator find(const K &k) noexcept {
        size_t idx = find_slot(k);
        return (idx < cap_) ? iterator(this, idx) : end();
    }

    const_iterator find(const K &k) const noexcept {
        size_t idx = find_slot(k);
        return (idx < cap_) ? const_iterator(this, idx) : end();
    }

    size_t count(const K &k) const noexcept { return find_slot(k) < cap_ ? 1u : 0u; }
    bool contains(const K &k) const noexcept { return find_slot(k) < cap_; }

    V &at(const K &k) noexcept {
        size_t idx = find_slot(k);
        return entries_[idx].second;
    }

    const V &at(const K &k) const noexcept {
        size_t idx = find_slot(k);
        return entries_[idx].second;
    }

    V &operator[](const K &k) {
        ensure_capacity();
        size_t idx = find_or_insert_slot(k);
        if (states_[idx] != 1u) {
            if (states_[idx] == 0u) ++used_;
            states_[idx] = 1u;
            bs_mem_zero(nullptr, &entries_[idx], sizeof(Entry));
            detail::construct_copy_elem(&entries_[idx].first, k);
            if constexpr (!std::is_trivially_default_constructible_v<V>) {
                ::new (static_cast<void *>(&entries_[idx].second)) V;
            }
            ++len_;
        }
        return entries_[idx].second;
    }

    template <typename KV, typename VV>
    std::pair<iterator, bool> emplace(KV &&k, VV &&v) {
        ensure_capacity();
        K key_obj(std::forward<KV>(k));
        size_t idx = find_or_insert_slot(key_obj);
        if (states_[idx] == 1u) {
            return { iterator(this, idx), false };
        }
        if (states_[idx] == 0u) ++used_;
        states_[idx] = 1u;
        detail::construct_move_elem(&entries_[idx].first, std::move(key_obj));
        ::new (static_cast<void *>(&entries_[idx].second)) V(std::forward<VV>(v));
        ++len_;
        return { iterator(this, idx), true };
    }

    std::pair<iterator, bool> insert(const std::pair<K, V> &kv) {
        return emplace(kv.first, kv.second);
    }

    size_t erase(const K &k) noexcept {
        size_t idx = find_slot(k);
        if (idx >= cap_) return 0u;
        erase_slot(idx);
        return 1u;
    }

    iterator erase(iterator it) noexcept {
        size_t idx = it.slot();
        if (idx >= cap_) return end();
        erase_slot(idx);
        return iterator(this, idx + 1u);
    }

private:
    void destroy_storage() noexcept {
        if (cap_ > 0u) {
            for (size_t i = 0u; i < cap_; ++i) {
                if (states_[i] == 1u && !std::is_trivially_destructible_v<Entry>) {
                    entries_[i].~Entry();
                }
            }
            bs_mem_host_free(nullptr, states_);
            bs_mem_host_free(nullptr, entries_);
        }
        states_ = nullptr;
        entries_ = nullptr;
        cap_ = 0u;
        len_ = 0u;
        used_ = 0u;
    }

    void erase_slot(size_t idx) noexcept {
        if constexpr (!std::is_trivially_destructible_v<Entry>) {
            entries_[idx].~Entry();
        }
        states_[idx] = 2u;
        --len_;
    }

    void ensure_capacity() {
        if (cap_ == 0u) {
            rehash(16u);
        } else if ((used_ + 1u) * 10u >= cap_ * 7u) {
            rehash((len_ * 2u < cap_) ? cap_ : (cap_ * 2u));
        }
    }

    size_t find_slot(const K &k) const noexcept {
        if (cap_ == 0u) return 0u;
        size_t mask = cap_ - 1u;
        size_t idx = H{}(k) & mask;
        for (size_t step = 0u; step < cap_; ++step) {
            uint8_t st = states_[idx];
            if (st == 0u) return cap_;
            if (st == 1u && entries_[idx].first == k) return idx;
            idx = (idx + 1u) & mask;
        }
        return cap_;
    }

    size_t find_or_insert_slot(const K &k) const noexcept {
        size_t mask = cap_ - 1u;
        size_t idx = H{}(k) & mask;
        size_t first_tomb = cap_;
        for (size_t step = 0u; step < cap_; ++step) {
            uint8_t st = states_[idx];
            if (st == 0u) return (first_tomb < cap_) ? first_tomb : idx;
            if (st == 1u) {
                if (entries_[idx].first == k) return idx;
            } else if (first_tomb == cap_) {
                first_tomb = idx;
            }
            idx = (idx + 1u) & mask;
        }
        return first_tomb;
    }

    void rehash(size_t new_cap) {
        uint8_t *nst = static_cast<uint8_t *>(bs_mem_host_calloc(nullptr, new_cap, 1ull));
        Entry *nent = static_cast<Entry *>(bs_mem_host_alloc(nullptr,
            static_cast<uint64_t>(new_cap) * sizeof(Entry), detail::kAlign<Entry>));
        size_t mask = new_cap - 1u;
        for (size_t i = 0u; i < cap_; ++i) {
            if (states_[i] != 1u) continue;
            size_t idx = H{}(entries_[i].first) & mask;
            while (nst[idx] == 1u) idx = (idx + 1u) & mask;
            nst[idx] = 1u;
            detail::construct_move_elem(&nent[idx].first, std::move(entries_[i].first));
            detail::construct_move_elem(&nent[idx].second, std::move(entries_[i].second));
            if constexpr (!std::is_trivially_destructible_v<Entry>) entries_[i].~Entry();
        }
        if (states_) bs_mem_host_free(nullptr, states_);
        if (entries_) bs_mem_host_free(nullptr, entries_);
        states_ = nst;
        entries_ = nent;
        cap_ = new_cap;
        used_ = len_;
    }

    uint8_t *states_;
    Entry *entries_;
    size_t cap_;
    size_t len_;
    size_t used_;
};

/* ---- Set<K, H> (open-addressing flat hash set; replaces std::unordered_set) ---- */

template <typename K, typename H = Hash<K>>
class Set {
public:
    template <bool IsConst>
    class Iter {
    public:
        using Ptr = std::conditional_t<IsConst, const K *, K *>;
        using Ref = std::conditional_t<IsConst, const K &, K &>;
        using Owner = std::conditional_t<IsConst, const Set *, Set *>;

        Iter(Owner s, size_t idx) noexcept : s_(s), idx_(idx) { advance(); }
        Ref operator*() const noexcept { return s_->keys_[idx_]; }
        Ptr operator->() const noexcept { return &s_->keys_[idx_]; }
        Iter &operator++() noexcept { ++idx_; advance(); return *this; }
        bool operator==(const Iter &o) const noexcept { return idx_ == o.idx_; }
        bool operator!=(const Iter &o) const noexcept { return idx_ != o.idx_; }
    private:
        void advance() noexcept {
            while (s_ && idx_ < s_->cap_ && s_->states_[idx_] != 1u) ++idx_;
        }
        Owner s_;
        size_t idx_;
    };

    using iterator = Iter<false>;
    using const_iterator = Iter<true>;

    Set() noexcept : states_(nullptr), keys_(nullptr), cap_(0u), len_(0u), used_(0u) {}
    ~Set() noexcept { destroy_storage(); }

    Set(const Set &o) : states_(nullptr), keys_(nullptr), cap_(0u), len_(0u), used_(0u) {
        if (o.len_ > 0u) {
            reserve(o.len_);
            for (size_t i = 0u; i < o.cap_; ++i) {
                if (o.states_[i] == 1u) insert(o.keys_[i]);
            }
        }
    }

    Set(Set &&o) noexcept
        : states_(o.states_), keys_(o.keys_), cap_(o.cap_), len_(o.len_), used_(o.used_) {
        o.states_ = nullptr; o.keys_ = nullptr; o.cap_ = 0u; o.len_ = 0u; o.used_ = 0u;
    }

    Set &operator=(const Set &o) {
        if (this != &o) {
            clear();
            if (o.len_ > 0u) {
                reserve(o.len_);
                for (size_t i = 0u; i < o.cap_; ++i) {
                    if (o.states_[i] == 1u) insert(o.keys_[i]);
                }
            }
        }
        return *this;
    }

    Set &operator=(Set &&o) noexcept {
        if (this != &o) {
            destroy_storage();
            states_ = o.states_; keys_ = o.keys_; cap_ = o.cap_; len_ = o.len_; used_ = o.used_;
            o.states_ = nullptr; o.keys_ = nullptr; o.cap_ = 0u; o.len_ = 0u; o.used_ = 0u;
        }
        return *this;
    }

    size_t size() const noexcept { return len_; }
    bool empty() const noexcept { return len_ == 0u; }

    iterator begin() noexcept { return iterator(this, 0u); }
    iterator end() noexcept { return iterator(this, cap_); }
    const_iterator begin() const noexcept { return const_iterator(this, 0u); }
    const_iterator end() const noexcept { return const_iterator(this, cap_); }

    void clear() noexcept {
        if (cap_ == 0u) return;
        for (size_t i = 0u; i < cap_; ++i) {
            if (states_[i] == 1u && !std::is_trivially_destructible_v<K>) keys_[i].~K();
        }
        bs_mem_zero(nullptr, states_, static_cast<uint64_t>(cap_));
        len_ = 0u;
        used_ = 0u;
    }

    void reserve(size_t count) {
        size_t need = (count * 10u) / 7u + 2u;
        if (need <= cap_) return;
        size_t nc = (cap_ == 0u) ? 16u : cap_;
        while (nc < need) nc *= 2u;
        rehash(nc);
    }

    iterator find(const K &k) noexcept {
        size_t idx = find_slot(k);
        return (idx < cap_) ? iterator(this, idx) : end();
    }

    const_iterator find(const K &k) const noexcept {
        size_t idx = find_slot(k);
        return (idx < cap_) ? const_iterator(this, idx) : end();
    }

    size_t count(const K &k) const noexcept { return find_slot(k) < cap_ ? 1u : 0u; }
    bool contains(const K &k) const noexcept { return find_slot(k) < cap_; }

    std::pair<iterator, bool> insert(const K &k) {
        ensure_capacity();
        size_t idx = find_or_insert_slot(k);
        if (states_[idx] == 1u) return { iterator(this, idx), false };
        if (states_[idx] == 0u) ++used_;
        states_[idx] = 1u;
        detail::construct_copy_elem(keys_ + idx, k);
        ++len_;
        return { iterator(this, idx), true };
    }

    template <typename... Args>
    std::pair<iterator, bool> emplace(Args &&...args) {
        K k(std::forward<Args>(args)...);
        return insert(k);
    }

    size_t erase(const K &k) noexcept {
        size_t idx = find_slot(k);
        if (idx >= cap_) return 0u;
        if constexpr (!std::is_trivially_destructible_v<K>) keys_[idx].~K();
        states_[idx] = 2u;
        --len_;
        return 1u;
    }

private:
    void destroy_storage() noexcept {
        if (cap_ > 0u) {
            for (size_t i = 0u; i < cap_; ++i) {
                if (states_[i] == 1u && !std::is_trivially_destructible_v<K>) keys_[i].~K();
            }
            bs_mem_host_free(nullptr, states_);
            bs_mem_host_free(nullptr, keys_);
        }
        states_ = nullptr; keys_ = nullptr; cap_ = 0u; len_ = 0u; used_ = 0u;
    }

    void ensure_capacity() {
        if (cap_ == 0u) {
            rehash(16u);
        } else if ((used_ + 1u) * 10u >= cap_ * 7u) {
            rehash((len_ * 2u < cap_) ? cap_ : (cap_ * 2u));
        }
    }

    size_t find_slot(const K &k) const noexcept {
        if (cap_ == 0u) return 0u;
        size_t mask = cap_ - 1u;
        size_t idx = H{}(k) & mask;
        for (size_t step = 0u; step < cap_; ++step) {
            uint8_t st = states_[idx];
            if (st == 0u) return cap_;
            if (st == 1u && keys_[idx] == k) return idx;
            idx = (idx + 1u) & mask;
        }
        return cap_;
    }

    size_t find_or_insert_slot(const K &k) const noexcept {
        size_t mask = cap_ - 1u;
        size_t idx = H{}(k) & mask;
        size_t first_tomb = cap_;
        for (size_t step = 0u; step < cap_; ++step) {
            uint8_t st = states_[idx];
            if (st == 0u) return (first_tomb < cap_) ? first_tomb : idx;
            if (st == 1u) {
                if (keys_[idx] == k) return idx;
            } else if (first_tomb == cap_) {
                first_tomb = idx;
            }
            idx = (idx + 1u) & mask;
        }
        return first_tomb;
    }

    void rehash(size_t new_cap) {
        uint8_t *nst = static_cast<uint8_t *>(bs_mem_host_calloc(nullptr, new_cap, 1ull));
        K *nk = static_cast<K *>(bs_mem_host_alloc(nullptr,
            static_cast<uint64_t>(new_cap) * sizeof(K), detail::kAlign<K>));
        size_t mask = new_cap - 1u;
        for (size_t i = 0u; i < cap_; ++i) {
            if (states_[i] != 1u) continue;
            size_t idx = H{}(keys_[i]) & mask;
            while (nst[idx] == 1u) idx = (idx + 1u) & mask;
            nst[idx] = 1u;
            detail::construct_move_elem(nk + idx, std::move(keys_[i]));
            if constexpr (!std::is_trivially_destructible_v<K>) keys_[i].~K();
        }
        if (states_) bs_mem_host_free(nullptr, states_);
        if (keys_) bs_mem_host_free(nullptr, keys_);
        states_ = nst;
        keys_ = nk;
        cap_ = new_cap;
        used_ = len_;
    }

    uint8_t *states_;
    K *keys_;
    size_t cap_;
    size_t len_;
    size_t used_;
};

/* ---- MultiMap<K, V, H> (flat bucket-chained multimap; replaces std::unordered_multimap) ---- */

template <typename K, typename V, typename H = Hash<K>>
class MultiMap {
public:
    struct Node {
        K first;
        V second;
        uint32_t next;
    };

    class KeyIter {
    public:
        KeyIter(const Node *nodes, uint32_t cur, const K &key) noexcept
            : nodes_(nodes), cur_(cur), key_(key) { advance(); }
        const Node &operator*() const noexcept { return nodes_[cur_]; }
        const Node *operator->() const noexcept { return &nodes_[cur_]; }
        KeyIter &operator++() noexcept {
            if (cur_ != UINT32_MAX) {
                cur_ = nodes_[cur_].next;
                advance();
            }
            return *this;
        }
        bool operator==(const KeyIter &o) const noexcept { return cur_ == o.cur_; }
        bool operator!=(const KeyIter &o) const noexcept { return cur_ != o.cur_; }
    private:
        void advance() noexcept {
            while (cur_ != UINT32_MAX && !(nodes_[cur_].first == key_)) {
                cur_ = nodes_[cur_].next;
            }
        }
        const Node *nodes_;
        uint32_t cur_;
        K key_;
    };

    MultiMap() noexcept : buckets_(nullptr), bucket_cap_(0u) {}
    ~MultiMap() noexcept {
        if (buckets_) bs_mem_host_free(nullptr, buckets_);
    }

    MultiMap(const MultiMap &o) : nodes_(o.nodes_), buckets_(nullptr), bucket_cap_(0u) {
        if (o.bucket_cap_ > 0u) {
            buckets_ = static_cast<uint32_t *>(bs_mem_host_alloc(nullptr,
                static_cast<uint64_t>(o.bucket_cap_) * sizeof(uint32_t), 16u));
            bs_mem_copy(nullptr, buckets_, static_cast<uint64_t>(o.bucket_cap_) * sizeof(uint32_t),
                        o.buckets_, static_cast<uint64_t>(o.bucket_cap_) * sizeof(uint32_t));
            bucket_cap_ = o.bucket_cap_;
        }
    }

    MultiMap(MultiMap &&o) noexcept
        : nodes_(std::move(o.nodes_)), buckets_(o.buckets_), bucket_cap_(o.bucket_cap_) {
        o.buckets_ = nullptr;
        o.bucket_cap_ = 0u;
    }

    MultiMap &operator=(const MultiMap &o) {
        if (this == &o) return *this;
        nodes_ = o.nodes_;
        if (buckets_) { bs_mem_host_free(nullptr, buckets_); buckets_ = nullptr; bucket_cap_ = 0u; }
        if (o.bucket_cap_ > 0u) {
            buckets_ = static_cast<uint32_t *>(bs_mem_host_alloc(nullptr,
                static_cast<uint64_t>(o.bucket_cap_) * sizeof(uint32_t), 16u));
            bs_mem_copy(nullptr, buckets_, static_cast<uint64_t>(o.bucket_cap_) * sizeof(uint32_t),
                        o.buckets_, static_cast<uint64_t>(o.bucket_cap_) * sizeof(uint32_t));
            bucket_cap_ = o.bucket_cap_;
        }
        return *this;
    }

    MultiMap &operator=(MultiMap &&o) noexcept {
        if (this != &o) {
            nodes_ = std::move(o.nodes_);
            if (buckets_) bs_mem_host_free(nullptr, buckets_);
            buckets_ = o.buckets_;
            bucket_cap_ = o.bucket_cap_;
            o.buckets_ = nullptr;
            o.bucket_cap_ = 0u;
        }
        return *this;
    }

    size_t size() const noexcept { return nodes_.size(); }
    bool empty() const noexcept { return nodes_.empty(); }

    void clear() noexcept {
        nodes_.clear();
        if (buckets_ && bucket_cap_ > 0u) {
            bs_mem_fill(nullptr, buckets_, 0xFFu, static_cast<uint64_t>(bucket_cap_) * sizeof(uint32_t));
        }
    }

    void emplace(const K &k, const V &v) {
        if (bucket_cap_ == 0u || (nodes_.size() + 1u) * 4u >= bucket_cap_ * 3u) {
            rehash(bucket_cap_ == 0u ? 32u : bucket_cap_ * 2u);
        }
        size_t b = H{}(k) & (bucket_cap_ - 1u);
        uint32_t idx = static_cast<uint32_t>(nodes_.size());
        Node n{ k, v, buckets_[b] };
        nodes_.push_back(std::move(n));
        buckets_[b] = idx;
    }

    std::pair<KeyIter, KeyIter> equal_range(const K &k) const noexcept {
        if (bucket_cap_ == 0u || nodes_.empty()) {
            KeyIter e(nullptr, UINT32_MAX, k);
            return { e, e };
        }
        size_t b = H{}(k) & (bucket_cap_ - 1u);
        return { KeyIter(nodes_.data(), buckets_[b], k), KeyIter(nodes_.data(), UINT32_MAX, k) };
    }

private:
    void rehash(size_t new_cap) {
        uint32_t *nb = static_cast<uint32_t *>(bs_mem_host_alloc(nullptr,
            static_cast<uint64_t>(new_cap) * sizeof(uint32_t), 16u));
        bs_mem_fill(nullptr, nb, 0xFFu, static_cast<uint64_t>(new_cap) * sizeof(uint32_t));
        size_t mask = new_cap - 1u;
        for (uint32_t i = 0u; i < static_cast<uint32_t>(nodes_.size()); ++i) {
            size_t b = H{}(nodes_[i].first) & mask;
            nodes_[i].next = nb[b];
            nb[b] = i;
        }
        if (buckets_) bs_mem_host_free(nullptr, buckets_);
        buckets_ = nb;
        bucket_cap_ = new_cap;
    }

    Vec<Node> nodes_;
    uint32_t *buckets_;
    size_t bucket_cap_;
};

/* ---- Heapsort (replaces std::sort; zero heap alloc, zero _memcpy/_memmove) ---- */

template <typename It, typename Cmp>
inline void sort(It first, It last, Cmp cmp) {
    if (first >= last) return;
    size_t n = static_cast<size_t>(last - first);
    if (n < 2u) return;
    auto sift_down = [&](size_t start, size_t end) {
        size_t root = start;
        while (root * 2u + 1u <= end) {
            size_t child = root * 2u + 1u;
            size_t sw = root;
            if (cmp(first[sw], first[child])) sw = child;
            if (child + 1u <= end && cmp(first[sw], first[child + 1u])) sw = child + 1u;
            if (sw == root) return;
            swap_val(first[root], first[sw]);
            root = sw;
        }
    };
    for (size_t start = (n - 2u) / 2u + 1u; start > 0u; --start) {
        sift_down(start - 1u, n - 1u);
    }
    for (size_t end = n - 1u; end > 0u; --end) {
        swap_val(first[end], first[0]);
        sift_down(0u, end - 1u);
    }
}

template <typename It>
inline void sort(It first, It last) {
    sort(first, last, [](const auto &a, const auto &b) { return a < b; });
}

template <typename It, typename T>
inline It find(It first, It last, const T &val) {
    for (It it = first; it != last; ++it) {
        if (*it == val) return it;
    }
    return last;
}

} // namespace bs_mem

#endif /* BS_BELLOWS_MEM_CPP_HPP */
