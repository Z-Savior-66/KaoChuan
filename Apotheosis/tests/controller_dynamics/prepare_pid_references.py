"""Extract immutable historical controllers for differential checks in the build cache."""
from pathlib import Path
import subprocess
import sys

root = Path(__file__).resolve().parents[3]
destination = Path(sys.argv[1]).resolve()
for commit, path, name in [
    ('4fd463e', 'Apotheosis/control', 'classic_reference'),
    ('74cc2e1', 'Apotheosis/src/control', 'observed_reference'),
]:
    folder = destination / name
    folder.mkdir(parents=True, exist_ok=True)
    names = subprocess.check_output(['git', 'ls-tree', '--name-only', f'{commit}:{path}'], cwd=root).decode().splitlines()
    for filename in names:
        if not filename.endswith(('.cpp', '.h')):
            continue
        body = subprocess.check_output(['git', 'show', f'{commit}:{path}/{filename}'], cwd=root).decode('utf-8')
        body = body.replace('namespace control', f'namespace {name}').replace('control::', f'{name}::')
        (folder / filename).write_text(body, encoding='utf-8')
feedback = (root / 'Apotheosis/src/runtime/motion_feedback_window.h').read_text(encoding='utf-8')
feedback = feedback.replace('"control/types.h"', '"classic_reference/types.h"').replace('control::', 'classic_reference::')
(destination / 'baseline_motion_feedback_window.h').write_text(feedback, encoding='utf-8')
timing = Path(__file__).with_name('test_motion_timing.cpp').read_text(encoding='utf-8')
timing = timing.replace('"control/recovered_aim_controller.h"', '"classic_reference/recovered_aim_controller.h"')
timing = timing.replace('"runtime/motion_feedback_window.h"', '"baseline_motion_feedback_window.h"')
timing = timing.replace('using namespace control;', 'using namespace classic_reference;')
timing = timing.replace('in.nowUs=us(t);', '').replace('in.captureSequence=in.frameIndex=', 'in.frameIndex=')
(destination / 'baseline_motion_timing.cpp').write_text(timing, encoding='utf-8')
print('Prepared immutable references: classic 4fd463e, observed 74cc2e1')
