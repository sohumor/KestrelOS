#include <kxx/core.h>
extern "C" int puts(const char*);
extern "C" int printf(const char*, ...);
#define CHECK(x)                                                      \
  do {                                                                \
    if (!(x)) {                                                       \
      printf("kxx check failed %s:%d: %s\n", __FILE__, __LINE__, #x); \
      return 1;                                                       \
    }                                                                 \
  } while (0)

struct Counter {
  static int live;
  int v;
  Counter() : v(0) { live++; }
  explicit Counter(int x) : v(x) { live++; }
  Counter(const Counter& o) : v(o.v) { live++; }
  Counter(Counter&& o) : v(o.v) {
    o.v = -1;
    live++;
  }
  ~Counter() { live--; }
};
int Counter::live = 0;

static int TestSpan() {
  int a[4] = {1, 2, 3, 4};
  kxx::Span<int> s(a);
  CHECK(s.size() == 4 && !s.empty() && s.data() == a);
  CHECK(s[2] == 3);
  int sum = 0;
  for (int v : s) sum += v;
  CHECK(sum == 10);
  kxx::Span<int> sub = s.Subspan(1, 2);
  CHECK(sub.size() == 2 && sub[0] == 2 && sub[1] == 3);
  CHECK(s.Subspan(3, 99).size() == 1);
  CHECK(s.Subspan(9, 1).empty());
  return 0;
}

static int TestStringView() {
  constexpr kxx::StringView sv("kestrel/atlas");
  static_assert(sv.size() == 13);
  static_assert(sv.StartsWith("kestrel"));
  static_assert(sv.Contains("atlas"));
  CHECK(sv == kxx::StringView("kestrel/atlas"));
  CHECK(sv != kxx::StringView("kestrel"));
  CHECK(sv.Substr(8) == kxx::StringView("atlas"));
  CHECK(sv.Substr(0, 7) == kxx::StringView("kestrel"));
  CHECK(!kxx::StringView("").StartsWith("x"));
  CHECK(kxx::StringView("abc").Contains(""));
  return 0;
}

static int TestFixedVec() {
  Counter::live = 0;
  {
    kxx::FixedVec<Counter, 3> v;
    CHECK(v.empty() && v.capacity() == 3 && !v.full());
    CHECK(v.PushBack(Counter(1)));
    CHECK(v.EmplaceBack(2) != nullptr);
    CHECK(v.PushBack(Counter(3)));
    CHECK(v.full() && v.size() == 3);
    CHECK(!v.PushBack(Counter(4)));
    CHECK(v[0].v == 1 && v[1].v == 2 && v[2].v == 3);
    CHECK(v.PopBack() && v.size() == 2);
    CHECK(v.begin() + v.size() == v.end());
    v.Clear();
    CHECK(v.empty());
  }
  CHECK(Counter::live == 0);
  return 0;
}

static int TestOptionalExpected() {
  Counter::live = 0;
  {
    kxx::Optional<Counter> none;
    CHECK(!none.HasValue() && !none);
    kxx::Optional<Counter> some(Counter(7));
    CHECK(some.HasValue() && some->v == 7 && (*some).v == 7);
    kxx::Optional<Counter> copy(some);
    CHECK(copy.HasValue() && copy->v == 7);
    kxx::Optional<Counter> moved(static_cast<kxx::Optional<Counter>&&>(copy));
    CHECK(moved.HasValue() && !copy.HasValue());
    CHECK(moved.ValueOr(Counter(9)).v == 7);
    CHECK(none.ValueOr(Counter(9)).v == 9);
  }
  CHECK(Counter::live == 0);

  kxx::Expected<int, const char*> ok(42);
  kxx::Expected<int, const char*> bad("denied");
  CHECK(ok.HasValue() && ok.value() == 42 && ok.ValueOr(0) == 42);
  CHECK(!bad.HasValue() && bad.error() == kxx::StringView("denied"));
  CHECK(bad.ValueOr(13) == 13);
  kxx::Expected<int, const char*> copy(ok);
  CHECK(copy && copy.value() == 42);
  copy = bad;
  CHECK(!copy && copy.error() == kxx::StringView("denied"));
  kxx::Expected<int, const char*> move_assigned(1);
  move_assigned = static_cast<kxx::Expected<int, const char*>&&>(bad);
  CHECK(!move_assigned &&
        move_assigned.error() == kxx::StringView("denied"));
  return 0;
}

static int TestRaii() {
  kxx::ScopedFd fd(3);
  CHECK(fd && fd.get() == 3);
  kxx::ScopedFd moved(static_cast<kxx::ScopedFd&&>(fd));
  CHECK(!fd && moved.get() == 3);
  CHECK(moved.Release() == 3 && !moved);
  kxx::ScopedSlip sl(9);
  CHECK(sl && sl.get() == 9);
  kxx::ScopedSlip sl2(static_cast<kxx::ScopedSlip&&>(sl));
  CHECK(!sl && sl2.Release() == 9);
  return 0;
}

int main() {
  int rc;
  if ((rc = TestSpan()) != 0) return rc;
  if ((rc = TestStringView()) != 0) return rc;
  if ((rc = TestFixedVec()) != 0) return rc;
  if ((rc = TestOptionalExpected()) != 0) return rc;
  if ((rc = TestRaii()) != 0) return rc;
  puts("kxx: span, StringView, FixedVec, Optional, Expected and RAII passed");
  return 0;
}
