#pragma once
#include "types.h"
namespace control {
struct DeadzoneGeometry {
    Vec2 softCenter{},softRadius{};
    Box percentBounds{};
    bool percentX=false,percentY=false;
};
}
