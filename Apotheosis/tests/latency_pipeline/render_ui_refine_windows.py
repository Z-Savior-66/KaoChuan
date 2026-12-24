"""Render production Qt widgets on a private Windows desktop, without login bypass."""
import ctypes as c
from ctypes import wintypes as w
import json,msvcrt,os,subprocess,sys,shutil
from pathlib import Path
sys.path.insert(0,str(Path(__file__).resolve().parent))
from run_requested_features import ROOT,environment

WORK=ROOT/'build/local-release/pipeline-checks/nov15-ui-refine'
def main():
    suffix='-vectors-final' if '--vectors-final' in sys.argv else '-vectors' if '--vectors' in sys.argv else ''
    assert not (WORK/('windows-render'+suffix+'.json')).exists(), 'Preserve earlier render results'
    previous=WORK/'offscreen';previous.mkdir(exist_ok=True)
    for path in WORK.glob('*.png'):shutil.copyfile(path,previous/path.name)
    user=c.WinDLL('user32',use_last_error=True);kernel=c.WinDLL('kernel32',use_last_error=True)
    class Startup(c.Structure):
        _fields_=[('cb',w.DWORD),('lpReserved',w.LPWSTR),('lpDesktop',w.LPWSTR),('lpTitle',w.LPWSTR),('dwX',w.DWORD),('dwY',w.DWORD),('dwXSize',w.DWORD),('dwYSize',w.DWORD),('dwXCountChars',w.DWORD),('dwYCountChars',w.DWORD),('dwFillAttribute',w.DWORD),('dwFlags',w.DWORD),('wShowWindow',w.WORD),('cbReserved2',w.WORD),('lpReserved2',c.c_void_p),('hStdInput',w.HANDLE),('hStdOutput',w.HANDLE),('hStdError',w.HANDLE)]
    class Process(c.Structure):
        _fields_=[('hProcess',w.HANDLE),('hThread',w.HANDLE),('pid',w.DWORD),('tid',w.DWORD)]
    user.CreateDesktopW.argtypes=[w.LPCWSTR,w.LPCWSTR,c.c_void_p,w.DWORD,w.DWORD,c.c_void_p];user.CreateDesktopW.restype=w.HANDLE
    user.CloseDesktop.argtypes=[w.HANDLE]
    kernel.CreateProcessW.argtypes=[w.LPCWSTR,w.LPWSTR,c.c_void_p,c.c_void_p,w.BOOL,w.DWORD,c.c_void_p,w.LPCWSTR,c.POINTER(Startup),c.POINTER(Process)]
    kernel.WaitForSingleObject.argtypes=[w.HANDLE,w.DWORD];kernel.GetExitCodeProcess.argtypes=[w.HANDLE,c.POINTER(w.DWORD)];kernel.CloseHandle.argtypes=[w.HANDLE]
    kernel.TerminateProcess.argtypes=[w.HANDLE,w.UINT]
    name='ApotheosisUiReview_'+str(os.getpid());desktop=user.CreateDesktopW(name,None,None,0,0x1ff,None);assert desktop,c.get_last_error()
    env=environment();env['QT_QPA_PLATFORM']='windows';env['QT_SCALE_FACTOR']='1'
    block=c.create_unicode_buffer('\0'.join(k+'='+v for k,v in sorted(env.items()))+'\0\0')
    pi=Process()
    try:
        with (WORK/('windows-render'+suffix+'.log')).open('wb') as stream:
            os.set_inheritable(stream.fileno(),True);handle=msvcrt.get_osfhandle(stream.fileno())
            si=Startup();si.cb=c.sizeof(si);si.lpDesktop=name;si.dwFlags=0x101;si.wShowWindow=0;si.hStdOutput=si.hStdError=handle
            exe=ROOT/'build/local-release/pipeline-checks/ui/nov15_features_check.exe';cmd=c.create_unicode_buffer(subprocess.list2cmdline([str(exe)]+(['--ui-refine-only'] if suffix else [])))
            assert kernel.CreateProcessW(str(exe),cmd,None,None,True,0x400,block,str(ROOT),c.byref(si),c.byref(pi)),c.get_last_error()
            wait=kernel.WaitForSingleObject(pi.hProcess,45000)
            if wait!=0:kernel.TerminateProcess(pi.hProcess,1)
            code=w.DWORD();kernel.GetExitCodeProcess(pi.hProcess,c.byref(code))
        result=dict(exit_code=code.value,wait=wait,platform='windows',private_desktop=True,auth_and_runtime_boundaries='Test fixtures, not authenticated MainWindow')
        (WORK/('windows-render'+suffix+'.json')).write_text(json.dumps(result,indent=2),encoding='utf-8')
        assert wait==0 and code.value==0,result
        print('PASS real Windows Qt rendering on private desktop')
    finally:
        if pi.hThread:kernel.CloseHandle(pi.hThread)
        if pi.hProcess:kernel.CloseHandle(pi.hProcess)
        user.CloseDesktop(desktop)
if __name__=='__main__':main()
