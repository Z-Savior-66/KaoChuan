// VMProtect 标记包装：不加 -DAGENT_WITH_VMP 时全部编译成空操作。
#pragma once

#ifdef AGENT_WITH_VMP
#include "VMProtectSDK.h"
#define AGENT_VMP_ULTRA(name) VMProtectBeginUltra(name)
#define AGENT_VMP_VIRT(name) VMProtectBeginVirtualization(name)
#define AGENT_VMP_MUTATE(name) VMProtectBeginMutation(name)
#define AGENT_VMP_END() VMProtectEnd()
#else
#define AGENT_VMP_ULTRA(name) ((void)0)
#define AGENT_VMP_VIRT(name) ((void)0)
#define AGENT_VMP_MUTATE(name) ((void)0)
#define AGENT_VMP_END() ((void)0)
#endif
