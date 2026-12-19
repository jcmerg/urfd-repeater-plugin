#include "tests/check.h"

int main()
{
    for (const auto &t : CheckRegistry::Tests())
    {
        CheckRegistry::Current() = 0;
        t.fn();
        if (CheckRegistry::Current())
            std::printf("test %s failed\n", t.name);
    }
    const int n = int(CheckRegistry::Tests().size());
    std::printf("%d test%s, %d failure%s\n", n, n == 1 ? "" : "s",
                CheckRegistry::Failures(), CheckRegistry::Failures() == 1 ? "" : "s");
    return CheckRegistry::Failures() ? 1 : 0;
}
