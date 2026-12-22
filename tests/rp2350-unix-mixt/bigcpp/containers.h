/*
 * containers.h - the app's own containers (no C++ standard library here:
 * apps are freestanding): a growable array, an open-addressing hash map,
 * a small string, and an introsort. Templates: each type they are used
 * with adds its own code.
 */
#ifndef BIGCPP_CONTAINERS_H_
#define BIGCPP_CONTAINERS_H_

#include <stddef.h>
#include <stdint.h>
#include <string.h>

template <typename T>
class Vec
{
public:
  Vec () = default;
  Vec (const Vec&)            = delete;
  Vec& operator= (const Vec&) = delete;
  ~Vec () { delete[] p_; }
  void push (const T& v)
  {
    if (n_ == cap_)
      grow (cap_ ? cap_ * 2 : 8);
    p_[n_++] = v;
  }
  T&       operator[] (size_t i) { return p_[i]; }
  const T& operator[] (size_t i) const { return p_[i]; }
  size_t   size () const { return n_; }
  T*       data () { return p_; }
  T&       back () { return p_[n_ - 1]; }
  void     pop () { n_--; }
  void     clear () { n_ = 0; }
  void     resize (size_t n)
  {
    if (n > cap_)
      grow (n);
    for (size_t i = n_; i < n; ++i)
      p_[i] = T ();
    n_ = n;
  }

private:
  void grow (size_t c)
  {
    T* q = new T[c];
    for (size_t i = 0; i < n_; ++i)
      q[i] = p_[i];
    delete[] p_;
    p_   = q;
    cap_ = c;
  }
  T*     p_   = nullptr;
  size_t n_   = 0;
  size_t cap_ = 0;
};

class Str
{
public:
  Str () { buf_[0] = 0; }
  Str (const char* s, size_t n)
  {
    n_ = n < sizeof buf_ - 1 ? n : sizeof buf_ - 1;
    memcpy (buf_, s, n_);
    buf_[n_] = 0;
  }
  const char* c_str () const { return buf_; }
  size_t      size () const { return n_; }
  bool        operator== (const Str& o) const { return n_ == o.n_ && memcmp (buf_, o.buf_, n_) == 0; }
  bool        operator< (const Str& o) const { return strcmp (buf_, o.buf_) < 0; }

private:
  char   buf_[24];
  size_t n_ = 0;
};

inline uint32_t
hash_of (uint32_t v)
{
  v ^= v >> 16;
  v *= 0x7feb352dU;
  v ^= v >> 15;
  v *= 0x846ca68bU;
  return v ^ (v >> 16);
}
inline uint32_t
hash_of (const Str& s)
{
  uint32_t h = 2166136261u; /* FNV-1a */
  for (size_t i = 0; i < s.size (); ++i)
    h = (h ^ uint8_t (s.c_str ()[i])) * 16777619u;
  return h;
}

template <typename K, typename V>
class HashMap
{
public:
  struct Slot
  {
    K    key{};
    V    val{};
    bool used = false;
  };
  HashMap () { rehash (16); }
  ~HashMap () { delete[] s_; }
  HashMap (const HashMap&)            = delete;
  HashMap& operator= (const HashMap&) = delete;
  V& operator[] (const K& k)
  {
    if ((n_ + 1) * 4 > cap_ * 3)
      rehash (cap_ * 2);
    size_t i = hash_of (k) & (cap_ - 1);
    while (s_[i].used && !(s_[i].key == k))
      i = (i + 1) & (cap_ - 1);
    if (!s_[i].used)
      {
        s_[i].used = true;
        s_[i].key  = k;
        s_[i].val  = V ();
        n_++;
      }
    return s_[i].val;
  }
  const V* find (const K& k) const
  {
    size_t i = hash_of (k) & (cap_ - 1);
    while (s_[i].used)
      {
        if (s_[i].key == k)
          return &s_[i].val;
        i = (i + 1) & (cap_ - 1);
      }
    return nullptr;
  }
  size_t      size () const { return n_; }
  size_t      capacity () const { return cap_; }
  const Slot& slot (size_t i) const { return s_[i]; }

private:
  void rehash (size_t c)
  {
    Slot*  old = s_;
    size_t oc  = cap_;
    s_         = new Slot[c];
    cap_       = c;
    n_         = 0;
    for (size_t i = 0; i < oc; ++i)
      if (old[i].used)
        (*this)[old[i].key] = old[i].val;
    delete[] old;
  }
  Slot*  s_   = nullptr;
  size_t cap_ = 0, n_ = 0;
};

/* Introsort: quicksort (median of three), heapsort when too deep,
 * insertion sort for short runs. */
template <typename T, typename Less>
void
sort_insertion (T* a, size_t n, Less less)
{
  for (size_t i = 1; i < n; ++i)
    {
      T      v = a[i];
      size_t j = i;
      for (; j > 0 && less (v, a[j - 1]); --j)
        a[j] = a[j - 1];
      a[j] = v;
    }
}

template <typename T, typename Less>
void
sift_down (T* a, size_t i, size_t n, Less less)
{
  for (;;)
    {
      size_t c = 2 * i + 1;
      if (c >= n)
        return;
      if (c + 1 < n && less (a[c], a[c + 1]))
        c++;
      if (!less (a[i], a[c]))
        return;
      T t  = a[i];
      a[i] = a[c];
      a[c] = t;
      i    = c;
    }
}

template <typename T, typename Less>
void
sort_heap (T* a, size_t n, Less less)
{
  for (size_t i = n / 2; i-- > 0;)
    sift_down (a, i, n, less);
  for (size_t e = n; e-- > 1;)
    {
      T t  = a[0];
      a[0] = a[e];
      a[e] = t;
      sift_down (a, 0, e, less);
    }
}

template <typename T, typename Less>
void
sort_intro (T* a, size_t n, Less less, unsigned depth)
{
  while (n > 16)
    {
      if (depth-- == 0)
        {
          sort_heap (a, n, less);
          return;
        }
      T&       x = a[0];
      T&       y = a[n / 2];
      T&       z = a[n - 1];
      const T  p = less (x, y) ? (less (y, z) ? y : (less (x, z) ? z : x))
                               : (less (x, z) ? x : (less (y, z) ? z : y));
      size_t   i = 0, j = n - 1;
      for (;;)
        {
          while (less (a[i], p))
            i++;
          while (less (p, a[j]))
            j--;
          if (i >= j)
            break;
          T t  = a[i];
          a[i] = a[j];
          a[j] = t;
          i++;
          j--;
        }
      sort_intro (a, j + 1, less, depth);
      a += j + 1;
      n -= j + 1;
    }
  sort_insertion (a, n, less);
}

template <typename T, typename Less>
void
sort (T* a, size_t n, Less less)
{
  unsigned d = 0;
  for (size_t m = n; m > 1; m >>= 1)
    d += 2;
  sort_intro (a, n, less, d);
}

template <typename T, typename Less>
bool
is_sorted (const T* a, size_t n, Less less)
{
  for (size_t i = 1; i < n; ++i)
    if (less (a[i], a[i - 1]))
      return false;
  return true;
}

/* The app's random numbers: the same sequence on every ISA. */
struct Rng
{
  uint32_t s;
  explicit Rng (uint32_t seed) : s (seed) {}
  uint32_t next ()
  {
    s ^= s << 13;
    s ^= s >> 17;
    s ^= s << 5;
    return s;
  }
};

#endif
