#ifndef LIBC_INCLUDE_KXX_CORE_H_
#define LIBC_INCLUDE_KXX_CORE_H_

// Freestanding C++20 core vocabulary types for KestrelOS userspace.
// No exceptions, RTTI, or C++ standard library dependency.

#include <kestrel.h>

inline void* operator new(__SIZE_TYPE__, void* p) noexcept { return p; }
inline void operator delete(void*, void*) noexcept {}

namespace kxx {

using size_t = __SIZE_TYPE__;
using ptrdiff_t = __PTRDIFF_TYPE__;

template <typename T>
class Span {
 public:
  using element_type = T;
  using iterator = T*;

  constexpr Span() : data_(nullptr), size_(0) {}
  constexpr Span(T* data, size_t size) : data_(data), size_(size) {}
  template <size_t N>
  constexpr Span(T (&arr)[N]) : data_(arr), size_(N) {}

  constexpr T* data() const { return data_; }
  constexpr size_t size() const { return size_; }
  constexpr bool empty() const { return size_ == 0; }
  constexpr T& operator[](size_t i) const { return data_[i]; }
  constexpr iterator begin() const { return data_; }
  constexpr iterator end() const { return data_ + size_; }
  constexpr Span Subspan(size_t off, size_t count) const {
    if (off > size_) return Span();
    size_t avail = size_ - off;
    if (count > avail) count = avail;
    return Span(data_ + off, count);
  }

 private:
  T* data_;
  size_t size_;
};

class StringView {
 public:
  constexpr StringView() : data_(""), size_(0) {}
  constexpr StringView(const char* s) : data_(s), size_(Len(s)) {}
  constexpr StringView(const char* s, size_t n) : data_(s), size_(n) {}

  constexpr const char* data() const { return data_; }
  constexpr size_t size() const { return size_; }
  constexpr bool empty() const { return size_ == 0; }
  constexpr char operator[](size_t i) const { return data_[i]; }
  constexpr const char* begin() const { return data_; }
  constexpr const char* end() const { return data_ + size_; }

  constexpr bool StartsWith(StringView prefix) const {
    if (prefix.size_ > size_) return false;
    for (size_t i = 0; i < prefix.size_; i++)
      if (data_[i] != prefix.data_[i]) return false;
    return true;
  }

  constexpr bool Contains(StringView needle) const {
    if (needle.size_ > size_) return false;
    for (size_t i = 0; i + needle.size_ <= size_; i++) {
      bool same = true;
      for (size_t j = 0; j < needle.size_; j++)
        if (data_[i + j] != needle.data_[j]) {
          same = false;
          break;
        }
      if (same) return true;
    }
    return needle.size_ == 0;
  }

  constexpr StringView Substr(size_t off,
                              size_t count = static_cast<size_t>(-1)) const {
    if (off > size_) return StringView();
    size_t avail = size_ - off;
    if (count > avail) count = avail;
    return StringView(data_ + off, count);
  }

  constexpr bool Eq(StringView other) const {
    if (size_ != other.size_) return false;
    for (size_t i = 0; i < size_; i++)
      if (data_[i] != other.data_[i]) return false;
    return true;
  }

 private:
  static constexpr size_t Len(const char* s) {
    size_t n = 0;
    while (s && s[n]) n++;
    return n;
  }

  const char* data_;
  size_t size_;
};

constexpr bool operator==(StringView a, StringView b) { return a.Eq(b); }
constexpr bool operator!=(StringView a, StringView b) { return !a.Eq(b); }

template <typename T, size_t N>
class FixedVec {
 public:
  using iterator = T*;

  FixedVec() : len_(0) {}
  FixedVec(const FixedVec&) = delete;
  FixedVec& operator=(const FixedVec&) = delete;
  ~FixedVec() { Clear(); }

  constexpr size_t size() const { return len_; }
  constexpr size_t capacity() const { return N; }
  constexpr bool empty() const { return len_ == 0; }
  constexpr bool full() const { return len_ == N; }

  bool PushBack(const T& value) {
    if (full()) return false;
    new (Ptr(len_)) T(value);
    len_++;
    return true;
  }

  template <typename... Args>
  T* EmplaceBack(Args&&... args) {
    if (full()) return nullptr;
    T* out = Ptr(len_);
    new (out) T(static_cast<Args&&>(args)...);
    len_++;
    return out;
  }

  bool PopBack() {
    if (empty()) return false;
    len_--;
    Ptr(len_)->~T();
    return true;
  }

  void Clear() {
    while (!empty()) PopBack();
  }

  T& operator[](size_t i) { return *Ptr(i); }
  const T& operator[](size_t i) const { return *Ptr(i); }
  iterator begin() { return Ptr(0); }
  iterator end() { return Ptr(len_); }
  const T* begin() const { return Ptr(0); }
  const T* end() const { return Ptr(len_); }
  T* data() { return Ptr(0); }
  const T* data() const { return Ptr(0); }

 private:
  T* Ptr(size_t i) { return reinterpret_cast<T*>(storage_) + i; }
  const T* Ptr(size_t i) const {
    return reinterpret_cast<const T*>(storage_) + i;
  }

  alignas(T) unsigned char storage_[sizeof(T) * N];
  size_t len_;
};

template <typename T>
class Optional {
 public:
  Optional() : dummy_(0), engaged_(false) {}
  Optional(const T& value) : value_(value), engaged_(true) {}
  Optional(const Optional& other) : dummy_(0), engaged_(false) {
    if (other.engaged_) {
      new (&value_) T(other.value_);
      engaged_ = true;
    }
  }
  Optional(Optional&& other) : dummy_(0), engaged_(false) {
    if (other.engaged_) {
      new (&value_) T(static_cast<T&&>(other.value_));
      engaged_ = true;
      other.Reset();
    }
  }
  ~Optional() { Reset(); }

  Optional& operator=(const Optional& other) {
    if (this != &other) {
      Reset();
      if (other.engaged_) {
        new (&value_) T(other.value_);
        engaged_ = true;
      }
    }
    return *this;
  }

  Optional& operator=(Optional&& other) {
    if (this != &other) {
      Reset();
      if (other.engaged_) {
        new (&value_) T(static_cast<T&&>(other.value_));
        engaged_ = true;
        other.Reset();
      }
    }
    return *this;
  }

  bool HasValue() const { return engaged_; }
  explicit operator bool() const { return engaged_; }
  T& value() { return value_; }
  const T& value() const { return value_; }
  T& operator*() { return value_; }
  const T& operator*() const { return value_; }
  T* operator->() { return &value_; }
  const T* operator->() const { return &value_; }
  T ValueOr(const T& fallback) const { return engaged_ ? value_ : fallback; }

  void Reset() {
    if (engaged_) {
      value_.~T();
      engaged_ = false;
    }
  }

 private:
  union {
    char dummy_;
    T value_;
  };
  bool engaged_;
};

template <typename T, typename E>
class Expected {
 public:
  Expected(const T& value) : value_(value), ok_(true) {}
  Expected(const E& error) : error_(error), ok_(false) {}
  Expected(const Expected& other) : dummy_(0), ok_(false) { CopyFrom(other); }
  Expected(Expected&& other) : dummy_(0), ok_(false) {
    MoveFrom(static_cast<Expected&&>(other));
  }
  ~Expected() { Destroy(); }

  Expected& operator=(const Expected& other) {
    if (this != &other) {
      Destroy();
      CopyFrom(other);
    }
    return *this;
  }

  Expected& operator=(Expected&& other) {
    if (this != &other) {
      Destroy();
      MoveFrom(static_cast<Expected&&>(other));
    }
    return *this;
  }

  bool HasValue() const { return ok_; }
  explicit operator bool() const { return ok_; }
  T& value() { return value_; }
  const T& value() const { return value_; }
  E& error() { return error_; }
  const E& error() const { return error_; }
  T ValueOr(const T& fallback) const { return ok_ ? value_ : fallback; }

 private:
  void Destroy() {
    if (ok_)
      value_.~T();
    else
      error_.~E();
  }
  void CopyFrom(const Expected& other) {
    ok_ = other.ok_;
    if (ok_)
      new (&value_) T(other.value_);
    else
      new (&error_) E(other.error_);
  }
  void MoveFrom(Expected&& other) {
    ok_ = other.ok_;
    if (ok_)
      new (&value_) T(static_cast<T&&>(other.value_));
    else
      new (&error_) E(static_cast<E&&>(other.error_));
    other.Destroy();
    other.ok_ = false;
    new (&other.error_) E();
  }

  union {
    char dummy_;
    T value_;
    E error_;
  };
  bool ok_;
};

class ScopedFd {
 public:
  ScopedFd() : fd_(-1) {}
  explicit ScopedFd(int fd) : fd_(fd) {}
  ScopedFd(const ScopedFd&) = delete;
  ScopedFd& operator=(const ScopedFd&) = delete;
  ScopedFd(ScopedFd&& other) : fd_(other.fd_) { other.fd_ = -1; }
  ScopedFd& operator=(ScopedFd&& other) {
    if (this != &other) {
      Reset();
      fd_ = other.fd_;
      other.fd_ = -1;
    }
    return *this;
  }
  ~ScopedFd() { Reset(); }
  int get() const { return fd_; }
  explicit operator bool() const { return fd_ >= 0; }
  int Release() {
    int out = fd_;
    fd_ = -1;
    return out;
  }
  void Reset(int fd = -1) {
#ifndef KXX_HOST
    if (fd_ >= 0) close(fd_);
#endif
    fd_ = fd;
  }

 private:
  int fd_;
};

class ScopedSlip {
 public:
  ScopedSlip() : handle_(-1) {}
  explicit ScopedSlip(int handle) : handle_(handle) {}
  ScopedSlip(const ScopedSlip&) = delete;
  ScopedSlip& operator=(const ScopedSlip&) = delete;
  ScopedSlip(ScopedSlip&& other) : handle_(other.handle_) {
    other.handle_ = -1;
  }
  ScopedSlip& operator=(ScopedSlip&& other) {
    if (this != &other) {
      Reset();
      handle_ = other.handle_;
      other.handle_ = -1;
    }
    return *this;
  }
  ~ScopedSlip() { Reset(); }
  int get() const { return handle_; }
  explicit operator bool() const { return handle_ >= 0; }
  int Release() {
    int out = handle_;
    handle_ = -1;
    return out;
  }
  void Reset(int handle = -1) {
#ifndef KXX_HOST
    if (handle_ >= 0) slip_close(handle_);
#endif
    handle_ = handle;
  }

 private:
  int handle_;
};

}  // namespace kxx

#endif  // LIBC_INCLUDE_KXX_CORE_H_
