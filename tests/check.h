// Minimal self-registering test runner for make check
#pragma once

#include <cstdio>
#include <functional>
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

#define CHECK(cond) \
    do { if (!(cond)) { \
        std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        CheckRegistry::Failures()++; CheckRegistry::Current()++; } } while (0)

#define CHECK_EQ(a, b) \
    do { auto va_ = (a); auto vb_ = (b); if (!(va_ == vb_)) { \
        std::printf("FAIL %s:%d: %s == %s\n", __FILE__, __LINE__, #a, #b); \
        CheckRegistry::Failures()++; CheckRegistry::Current()++; } } while (0)
