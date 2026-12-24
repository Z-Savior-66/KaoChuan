import os
from pathlib import Path
import subprocess
import sys

root=Path(__file__).resolve().parents[3]
src=root/'Apotheosis/src'
out=root/'build/local-release/pipeline-checks'
out.mkdir(exist_ok=True)
tool=Path(r'D:\Kaochuan\tool')
env=os.environ.copy()
setup=out/'test-env.cmd'
setup.write_text('@call "'+str(tool/'msvc/setup_x64.bat')+'" >nul\n@set\n',encoding='ascii')
result=subprocess.run([env['COMSPEC'],'/d','/c',str(setup)],capture_output=True,text=True,check=True)
for line in result.stdout.splitlines():
    key,sep,value=line.partition('=')
    if sep and key.upper() in ('PATH','INCLUDE','LIB','VCTOOLSINSTALLDIR','VCTOOLSVERSION','WINDOWSSDKVERSION'):
        env[key.upper()]=value
env['PATH']=str(tool/'cuda/bin')+os.pathsep+str(root/'Release')+os.pathsep+env['PATH']
env['QT_QPA_PLATFORM']='offscreen'
env['QT_PLUGIN_PATH']=str(tool/'qt/6.8.3/msvc2022_64/plugins')
commands=[
    [str(sorted((tool/'msvc/VC/Tools/MSVC').glob('*/bin/Hostx64/x64/cl.exe'))[-1]),'/nologo','/std:c++20','/EHsc','/utf-8','/Zc:char8_t-','/I'+str(src),
     str(Path(__file__).with_name('test_pipeline.cpp')),'/Fe:'+str(out/'pipeline-check.exe')],
    [str(out/'pipeline-check.exe')],
    [str(tool/'cuda/bin/nvcc.exe'),'-std=c++17','-arch=sm_52','-O2','-Xcompiler','/utf-8','-I'+str(src),
     str(Path(__file__).with_name('test_nv12.cu')),str(src/'detector/cuda_preprocess.cu'),
     str(src/'capture/gpu_color_ops.cu'),
     '-L'+str(tool/'cuda/lib/x64'),'-lnppicc','-lnppc','-o',str(out/'nv12-check.exe')],
    [str(out/'nv12-check.exe')],
]
log_name='checks.log'
if '--color-fixture' in sys.argv:
    commands[3].append(sys.argv[sys.argv.index('--color-fixture')+1])
if '--capture' in sys.argv:
    commands=[
        [str(tool/'cuda/bin/nvcc.exe'),'-std=c++17','-arch=sm_52','-O2','-Xcompiler','/utf-8',
         '-DNOMINMAX','-DWIN32_LEAN_AND_MEAN','-I'+str(src),
         '-I'+str(tool/'opencv/opencv/build/include'),
         str(Path(__file__).with_name('test_capture.cpp')),str(src/'capture/dshow_capture.cpp'),str(src/'runtime/kx_diagnostics.cpp'),
         str(src/'mem/gpu_image.cpp'),str(src/'capture/gpu_color_ops.cu'),
         '-L'+str(tool/'cuda/lib/x64'),'-L'+str(tool/'opencv/opencv/build/x64/vc16/lib'),
         '-lopencv_world4130','-lole32','-loleaut32','-lstrmiids','-luuid','-luser32',
         '-o',str(out/'capture-check.exe')],
        [str(out/'capture-check.exe')],
    ]
    log_name='capture-checks.log'
if any(flag in sys.argv for flag in ('--ui','--io-fixes','--control-regression','--response','--kx')):
    cmake=tool/'python/Lib/site-packages/cmake/data/bin/cmake.exe'
    cache=(root/'build/local-release/CMakeCache.txt').read_text(encoding='utf-8')
    import re
    ninja=re.search(r'^CMAKE_MAKE_PROGRAM:[^=]+=(.*)$',cache,re.M).group(1)
    ui_out=out/'ui'
    commands=[
        [str(cmake),'-S',str(Path(__file__).parent),'-B',str(ui_out),'-G','Ninja',
         '-DCMAKE_BUILD_TYPE=Release','-DCMAKE_PREFIX_PATH='+str(tool/'qt/6.8.3/msvc2022_64'),
         '-DCMAKE_MAKE_PROGRAM='+ninja,
         '-DCMAKE_CXX_COMPILER='+str(sorted((tool/'msvc/VC/Tools/MSVC').glob('*/bin/Hostx64/x64/cl.exe'))[-1])],
        [str(cmake),'--build',str(ui_out),'--parallel','2'],
        [str(ui_out/'pipeline_ui_check.exe'),str(out/'timing-table.png')],
    ]
    log_name='ui-checks.log'
    if '--kx' in sys.argv:
        commands=commands[:1]+[
            [str(cmake),'--build',str(ui_out),'--parallel','2','--target','kx_diagnostics_check','pipeline_ui_check'],
            [str(ui_out/'kx_diagnostics_check.exe'),str(out/'kx-fixtures')],
            [str(ui_out/'pipeline_ui_check.exe'),str(out/'kx-diagnostics-ui.png')],
        ]
        log_name='kx-checks.log'
    if '--io-fixes' in sys.argv:
        commands=commands[:1]+[
            [str(cmake),'--build',str(ui_out),'--parallel','2','--target','capture_recovery_check','janus_bridge_check','reacquire_latency_check','independent_response_check'],
            [str(ui_out/'capture_recovery_check.exe')],
            [str(ui_out/'janus_bridge_check.exe')],
            [str(ui_out/'reacquire_latency_check.exe')],
            [str(ui_out/'independent_response_check.exe')],
        ]
        log_name='io-fixes.log'
    if '--control-regression' in sys.argv:
        commands=commands[:1]+[
            [str(cmake),'--build',str(ui_out),'--parallel','2','--target','reacquire_latency_check','legacy_controller_check','aim_motion_check','world_logic_check'],
            [str(ui_out/'reacquire_latency_check.exe')],
            [str(ui_out/'legacy_controller_check.exe')],
            [str(ui_out/'aim_motion_check.exe')],
            [str(ui_out/'world_logic_check.exe')],
        ]
        log_name='control-regression.log'
    if '--response' in sys.argv:
        commands=commands[:1]+[
            [str(cmake),'--build',str(ui_out),'--parallel','2','--target','response_dispatch_check','response_flash_check','response_protocol_check','response_ui_check','legacy_gamepad_check','legacy_mapping_check'],
            [str(ui_out/'response_dispatch_check.exe')],[str(ui_out/'response_flash_check.exe')],
            [str(ui_out/'response_protocol_check.exe')],[str(ui_out/'response_ui_check.exe'),str(out/'independent-response.png')],
            [str(ui_out/'legacy_gamepad_check.exe')],[str(ui_out/'legacy_mapping_check.exe')],
        ]
        log_name='response-checks.log'
if '--mf' in sys.argv:
    commands=[
        [str(tool/'cuda/bin/nvcc.exe'),'-std=c++20','-arch=sm_52','-O2','-Xcompiler','/utf-8,/Zc:char8_t-',
         '-DNOMINMAX','-DWIN32_LEAN_AND_MEAN','-I'+str(src),'-I'+str(src/'config'),
         '-I'+str(tool/'opencv/opencv/build/include'),
         str(Path(__file__).with_name('test_mf.cpp')),str(src/'capture/mf_capture.cpp'),str(src/'runtime/kx_diagnostics.cpp'),
         str(src/'runtime/sched_boost.cpp'),
         str(src/'capture/dshow_capture.cpp'),str(src/'capture/gpu_jpeg_decoder.cpp'),
         str(src/'mem/gpu_image.cpp'),str(src/'capture/gpu_color_ops.cu'),
         '-L'+str(tool/'cuda/lib/x64'),'-L'+str(tool/'opencv/opencv/build/x64/vc16/lib'),
         '-lopencv_world4130','-lnvjpeg','-lnppicc','-lnppig','-lnppc',
         '-lmf','-lmfplat','-lmfreadwrite','-lmfuuid','-lole32','-loleaut32',
         '-lstrmiids','-luuid','-luser32','-lavrt','-lwinmm','-o',str(out/'mf-check.exe')],
        [str(out/'mf-check.exe')],
    ]
    log_name='mf-checks.log'
with (out/log_name).open('w',encoding='utf-8') as log:
    for command in commands:
        p=subprocess.run(command,cwd=out,env=env,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,text=True,encoding='utf-8',errors='replace')
        print(p.stdout if len(p.stdout)<6500 else p.stdout[:1200]+'\n[full compiler output saved to log]\n'+p.stdout[-4200:],flush=True);log.write(p.stdout);log.flush()
        if p.returncode==77 and ('--capture' in sys.argv or '--mf' in sys.argv):
            message='RUNTIME_SKIPPED: required local capture device/mode is unavailable; compilation passed.\n'
            print(message,flush=True);log.write(message);log.flush();continue
        if p.returncode:
            print('Exit:',p.returncode,hex(p.returncode&0xffffffff),flush=True)
            sys.exit(1)
