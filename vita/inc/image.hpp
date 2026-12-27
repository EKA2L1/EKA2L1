#pragma once
#include <loader/e32img.h>
#include <span>
struct Image {
    eka2l1::loader::e32img_header h{};
    epocver ver{};
    bool parse(std::span<const unsigned char> bytes);
};
