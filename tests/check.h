// Minimal self-registering test runner for make check
#pragma once

#include <cstdio>
#include <functional>
#include <string>
#include <type_traits>
#include <vector>

struct CheckRegistry
{
    struct Test { const char *name; void (*fn)(); };
    static std::vector<Test> &Tests() { static std::vector<Test> t; return t; }
    static int &Failures() { static int f = 0; return f; }
    static int &Current() { static int f = 0; return f; }
};

struct CheckRegistrar
{
    CheckRegistrar(const char *name, void (*fn)()) { CheckRegistry::Tests().push_back({name, fn}); }
};

#define TEST(name) \
    static void test_##name(); \
    static CheckRegistrar registrar_##name(#name, test_##name); \
    static void test_##name()

// text of a value for a failed CHECK_EQ: decimal for integers, hex for byte containers, "?" otherwise
template <typename T>
typename std::enable_if<std::is_integral<T>::value, std::string>::type CheckStr(const T &v)
{
    return std::to_string(static_cast<long long>(v));
}

template <typename T>
auto CheckStr(const T &v) -> decltype(v.size(), v[0], std::string())
{
    std::string s;
    char h[4];
    for (size_t i = 0; i < v.size(); i++)
    {
        std::snprintf(h, sizeof h, "%02x", unsigned(v[i]) & 0xFF);
        s += h;
    }
    return "{" + s + "}";
}

inline std::string CheckStr(...) { return "?"; }

#define CHECK(cond) \
    do { if (!(cond)) { \
        std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        CheckRegistry::Failures()++; CheckRegistry::Current()++; } } while (0)

#define CHECK_EQ(a, b) \
    do { auto va_ = (a); auto vb_ = (b); if (!(va_ == vb_)) { \
        std::printf("FAIL %s:%d: %s == %s (%s vs %s)\n", __FILE__, __LINE__, #a, #b, \
                    CheckStr(va_).c_str(), CheckStr(vb_).c_str()); \
        CheckRegistry::Failures()++; CheckRegistry::Current()++; } } while (0)
