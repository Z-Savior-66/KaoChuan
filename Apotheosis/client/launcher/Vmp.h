// VMProtect 标记包装：没开 BH_WITH_VMP 时全部编译成空操作。
#pragma once

#ifdef BH_WITH_VMP
#include "VMProtectSDK.h"

#define VMP_ULTRA(name) VMProtectBeginUltra(name)
#define VMP_VIRT(name) VMProtectBeginVirtualization(name)
#define VMP_MUTATE(name) VMProtectBeginMutation(name)
#define VMP_END() VMProtectEnd()
#define VMP_PROTECTED() (VMProtectIsProtected())
#define VMP_DEBUGGER_PRESENT() (VMProtectIsDebuggerPresent(false))
#define VMP_VM_PRESENT() (VMProtectIsVirtualMachinePresent())
#define VMP_IMAGE_OK() (VMProtectIsValidImageCRC())
#else
#define VMP_ULTRA(name) ((void)0)
#define VMP_VIRT(name) ((void)0)
#define VMP_MUTATE(name) ((void)0)
#define VMP_END() ((void)0)
#define VMP_PROTECTED() (false)
#define VMP_DEBUGGER_PRESENT() (false)
#define VMP_VM_PRESENT() (false)
#define VMP_IMAGE_OK() (true)
#endif
