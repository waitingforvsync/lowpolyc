// asan.h
//
// AddressSanitizer's hooks for memory it did not hand out itself: poisoned memory is reported when
// anything touches it. In a build without the sanitizer they do nothing. Private to core.
//
// The sanitizer's own header isn't one the compiler always finds, so its functions are declared
// here, under the names every compiler's runtime gives them.

#ifndef RC_ASAN_H_
#define RC_ASAN_H_

#include <stdbool.h>
#include <stddef.h>

// gcc and MSVC define a macro in such a build, where clang has a feature to ask for
#if defined(__SANITIZE_ADDRESS__)
#  define RC_ASAN 1
#elif defined(__has_feature)
#  if __has_feature(address_sanitizer)
#    define RC_ASAN 1
#  endif
#endif

#ifndef RC_ASAN
#  define RC_ASAN 0
#endif

#if RC_ASAN
void __asan_poison_memory_region(const volatile void *ptr, size_t size);
void __asan_unpoison_memory_region(const volatile void *ptr, size_t size);
int __asan_address_is_poisoned(const volatile void *ptr);
#endif

// Report any use of the size bytes at ptr from now on. They should end at a multiple of 8, or where
// what follows is poisoned already, as the sanitizer keeps track of 8 bytes at a time.
static inline void rc_asan_poison(const void *ptr, size_t size)
{
#if RC_ASAN
    __asan_poison_memory_region(ptr, size);
#else
    (void)ptr;
    (void)size;
#endif
}


// Let the size bytes at ptr, a multiple of 8, be used again.
static inline void rc_asan_unpoison(const void *ptr, size_t size)
{
#if RC_ASAN
    __asan_unpoison_memory_region(ptr, size);
#else
    (void)ptr;
    (void)size;
#endif
}


// Whether using the byte at ptr would be reported. Always false without the sanitizer.
static inline bool rc_asan_is_poisoned(const void *ptr)
{
#if RC_ASAN
    return __asan_address_is_poisoned(ptr) != 0;
#else
    (void)ptr;
    return false;
#endif
}

#endif // RC_ASAN_H_
