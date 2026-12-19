// Hex helpers of the host tests
#pragma once

#include <cstdint>
#include <fstream>
#include <string>
#include <vector>

#include "core/Dmrd.h"

// spaces ignored; every two hex digits are one byte
inline RPT_NS::Bytes FromHex(const std::string &hex)
{
    RPT_NS::Bytes out;
    int hi = -1;
    for (char c : hex)
    {
        int v;
        if (c >= '0' && c <= '9') v = c - '0';
        else if (c >= 'a' && c <= 'f') v = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') v = c - 'A' + 10;
        else continue;
        if (hi < 0) hi = v;
        else { out.push_back(uint8_t(hi << 4 | v)); hi = -1; }
    }
    return out;
}

// one packet per line, empty lines and lines starting with # skipped (RYSEN tests wire_fixture)
inline std::vector<RPT_NS::Bytes> ReadHexLines(const std::string &path)
{
    std::vector<RPT_NS::Bytes> out;
    std::ifstream f(path);
    std::string line;
    while (std::getline(f, line))
    {
        if (line.empty() || line[0] == '#') continue;
        out.push_back(FromHex(line));
    }
    return out;
}
