// Compile with -fno-rtti. Clang then gives each thrown type a hidden weak copy of its type info and of its bases.
#include <new>
#include <stdexcept>

void hiddenRttiCopies(int which) {
    switch (which) {
    case 0:
        throw std::bad_alloc();
    case 1:
        throw std::bad_array_new_length();
    case 2:
        throw std::length_error("length");
    case 3:
        throw std::out_of_range("range");
    default:
        break;
    }
}
