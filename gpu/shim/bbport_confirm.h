#pragma once
// Which controller button confirms in LBPPC's own windows over the game (the menu, its lists, the invitation box, the
// on-screen keyboard): Cross, or Circle with the Asian copy, whose own menus confirm with Circle and go back with
// Cross. run.py sets LBPPC_CIRCLE_CONFIRMS=1 when the copy's sku.txt, which the game itself goes by, names that one.

#include <cstdlib>
#include <cstring>

namespace BbConfirm {

inline bool Circle() {
    static const bool circle = [] {
        const char* value = std::getenv("LBPPC_CIRCLE_CONFIRMS");
        return value && std::strcmp(value, "1") == 0;
    }();
    return circle;
}

/// The button that confirms and the one that goes back, of a pair given as (Cross, Circle).
template <typename T>
T Yes(T cross, T circle) {
    return Circle() ? circle : cross;
}
template <typename T>
T Back(T cross, T circle) {
    return Circle() ? cross : circle;
}

} // namespace BbConfirm
