#pragma once
#include <vera/vera.h>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

inline std::vector<VeraPointLight> readPointLights(const char *path) {
    std::ifstream input(path);
    if (!input)
        throw std::runtime_error("Cannot open light list " + std::string(path));
    std::vector<VeraPointLight> result;
    std::string line;
    unsigned row = 0;
    while (std::getline(input, line)) {
        ++row;
        std::istringstream fields(line.substr(0, line.find('#')));
        if ((fields >> std::ws).eof())
            continue;
        VeraPointLight l{};
        if (!(fields >> l.position[0] >> l.position[1] >> l.position[2] >> l.radius >> l.intensity[0] >>
              l.intensity[1] >> l.intensity[2]) ||
            !(fields >> std::ws).eof())
            throw std::runtime_error("Expected x y z radius red green blue on line " + std::to_string(row));
        if (result.size() == 65535)
            throw std::runtime_error("Too many lights");
        result.push_back(l);
    }
    if (input.bad() || result.empty())
        throw std::runtime_error("Empty or unreadable light list");
    return result;
}
