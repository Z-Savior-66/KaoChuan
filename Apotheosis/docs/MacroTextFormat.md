宏文本使用 UTF-8 JSON，界面「宏编排 → AI 格式说明」可复制完整规则、全部动作参数、触发事件和条件指标给其他 AI。

动作 `{"type":"block_key","key":"Q+E"}` 在当前宏内屏蔽手动 Q 和 E，后续 KeyDown / KeyUp 仍可发送这两个键。结束或停止宏时自动解除。此动作需要 Windows 本机输入或支持逐键屏蔽的键盘设备。

整套宏选择「导出全部宏文本」或「导出当前宏」，会包含触发方式、调度、条件树和动作。导入默认追加；只有勾选「覆盖相同 ID」才更新同 ID 的宏，其余宏保留。动作时间线还有单独的动作文本导入、导出；动作导入替换当前动作列表，沿用当前宏的条件。

```json
{
  "format": "apotheosis-macros",
  "version": 1,
  "programs": [{
    "id": "trigger-y",
    "name": "扳机启动点按 Y",
    "enabled": true,
    "mode": "Once",
    "options": {"event": "trigger_start", "parallel": "1", "concurrency_version": "2"},
    "conditions": [],
    "actions": [{"type": "KeyPress", "key": "Y", "b": 30}]
  }, {
    "id": "aim-five-keys",
    "name": "自瞄启动点按五键",
    "enabled": true,
    "mode": "Once",
    "options": {"event": "aim_start", "parallel": "1", "concurrency_version": "2"},
    "conditions": [],
    "actions": [{"type": "KeyPress", "key": "Q+A+D+E+C", "b": 30}]
  }]
}
```

动作片段的根格式是 `{"format":"apotheosis-actions","version":1,"actions":[...]}`。

字段区分大小写；动作使用英文类型名。`options` 的值全部为字符串，数字动作参数用 JSON 数值，布尔字段用 `true` / `false`。键盘组合键通过 `+` 表示同时按住。`KeyPress.b` 是保持毫秒数；`Delay.a/b` 是最短和最长等待。其余动作参数以界面生成的完整格式说明为准。

最多 64 条宏，每宏 512 个动作、128 个条件。条件 `parent=-1` 为根 AND；其他父级是从 0 开始的条件下标，动作中的条件编号从 1 开始。导入先检查字段类型、参数范围、重复 ID、条件父级和流程结构；校验失败不改现有宏。

不同宏默认允许并行，按键分别持有和释放；同名 `mutex` 组仍互斥，可将 `parallel` 设为 `"0"` 选择独占。旧版编辑器自动保存的默认独占设置只迁移一次，迁移后手动选择会保留。Lua 脚本库仍按原来的单个活动脚本规则运行。

动作左侧的「☰ 编号」可拖到其他动作的上半部或下半部，分别插到其前方或后方。循环、分支、跳转动作需保持流程结构完整。
