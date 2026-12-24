#pragma once
#include "lua_engine.h"
namespace lua_scripts {
void tick();
void restart();
void stop();
void pause();
void resume();
Status status();
}
