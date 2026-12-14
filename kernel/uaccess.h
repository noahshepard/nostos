#ifndef UACCESS_H
#define UACCESS_H

#include "utils.h"

bool user_range_ok(const void* uaddr, size_t n);
bool user_writable_range_ok(const void* uaddr, size_t n);
bool copy_to_user(void* uaddr, const void* kaddr, size_t n);
bool copy_from_user(void* kaddr, const void* uaddr, size_t n);
ssize_t copy_string_from_user(char* kstr, const char* ustr, size_t n);

#endif  // UACCESS_H
