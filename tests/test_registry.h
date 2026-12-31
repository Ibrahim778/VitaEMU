// The tests that the program has: TEST(name) { ... } defines one, and it registers itself.
#pragma once

#include <functional>
#include <map>
#include <string>
#include <string_view>

namespace vitaemu {

struct Test {
    void (*run)();
    bool manual;  // started by hand only: it measures something, or writes something out
};

std::map<std::string, Test, std::less<>>& test_registry();

struct TestRegistration {
    TestRegistration(std::string_view name, Test test);
};

#define REGISTERED_TEST(name, manual)                                                   \
    static void test_##name();                                                          \
    static const TestRegistration registration_of_##name{#name, {test_##name, manual}}; \
    static void test_##name()

#define TEST(name) REGISTERED_TEST(name, false)
#define MANUAL_TEST(name) REGISTERED_TEST(name, true)

}  // namespace vitaemu
