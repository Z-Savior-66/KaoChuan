#include "DebugTelemetryPolicy.h"
#include "../../../shared/security/env_probe.h"
#include <cstring>
#include <cstdio>
int main(){
    unsigned checks=0,failures=0;
    auto check=[&](const char* bits,const char* event,int severity){++checks;const auto actual=launcher_security::telemetryEvent(bits);if((event?(!actual || std::strcmp(actual,event)!=0):actual!=nullptr) || launcher_security::telemetrySeverity(bits)!=severity){++failures;std::printf("FAIL: %s\n",bits);}};
    check("{}",nullptr,0);
    check("{\"debugflags\":\"ProcessDebugFlags\"}",nullptr,0);
    check("{\"debugflags\":\"1\",\"vm\":\"cpuid\"}",nullptr,0);
    check("{\"vm\":\"cpuid\"}",nullptr,0);check("{\"vmp\":\"vm\"}",nullptr,0);
    check("{\"rdtsc\":\"slow\"}",nullptr,0);check("{\"hwbp\":\"1\"}",nullptr,0);
    check("{\"dbg\":\"IsDebuggerPresent\"}","debug_detected",3);
    check("{\"remote\":\"CheckRemote\"}","debug_detected",3);
    check("{\"debugport\":\"1\"}","debug_detected",3);
    check("{\"dbgobj\":\"1\"}","debug_detected",3);
    check("{\"kdbg\":\"1\"}","debug_detected",3);
    check("{\"vmp\":\"debugger\"}","debug_detected",3);
    check("{\"vmp_dbg\":\"1\"}","debug_detected",3);
    check("{\"vmp\":\"crc\",\"debugflags\":\"1\"}","integrity_fail",3);
    check("{\"vmp_crc\":\"fail\",\"vm_real\":\"vmware\"}","integrity_fail",3);
    check("{\"dbg\":\"IsDebuggerPresent\",\"vmp\":\"crc\"}","integrity_fail",3);
    check("{\"vm_real\":\"vmware\"}","vm_detected",1);
    check("{\"vm_real\":\"vbox\",\"dbgobj\":\"1\"}","debug_detected",3);
    for(unsigned i=0;i<100;i++)check("{\"debugflags\":\"ProcessDebugFlags\",\"rdtsc\":\"slow\",\"vm\":\"cpuid\"}",nullptr,0);

    // Accurate VM matching unit tests (real VMs vs Win11 VBS/WSL2 physical hosts)
    auto checkVm=[&](const char* mfg,const char* prod,const char* board,const char* bios,const char* hv,const char* want){
        ++checks;
        const std::string got=security::detail::MatchVmFromHardwareStrings(mfg,prod,board,bios,hv);
        if(got!=want){++failures;std::printf("FAIL VM: got='%s' want='%s'\n",got.c_str(),want);}
    };
    // Win11 physical PC with VBS/HVCI/WSL2 enabled (CPUID hypervisor = "Microsoft Hv") -> NOT a VM!
    checkVm("ASUS","ROG STRIX Z790","ASUSTeK","American Megatrends","Microsoft Hv","");
    checkVm("Micro-Star International","MS-7D91","MSI","AMI","Microsoft Hv","");
    // Real VMs -> accurately detected
    checkVm("VMware, Inc.","VMware Virtual Platform","Intel","Phoenix","VMwareVMware","vmware");
    checkVm("innotek GmbH","VirtualBox","Oracle","innotek","VBoxVBoxVBox","vbox");
    checkVm("QEMU","Standard PC (Q35)","QEMU","SeaBIOS","KVMKVMKVM","kvm");
    checkVm("Microsoft Corporation","Virtual Machine","Microsoft Corporation","Hyper-V UEFI","Microsoft Hv","hyperv_guest");
    checkVm("Parallels Software","Parallels Virtual Platform","Parallels","Parallels","prl hyperv  ","parallels");

    std::printf("Debugger & VM telemetry policy: %u checks, %u failures\n",checks,failures);return failures?1:0;
}
