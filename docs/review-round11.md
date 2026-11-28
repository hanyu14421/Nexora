# Round 11：实例租约释放顺序与服务输出接入

基线：main `21d18ce`。本轮处理 issue #1 第二十八节，并把受管服务 stdout/stderr 接入既有结构化 sink。

## 1. 第二十八节：传递依赖在最后一个实例退出后泄漏

修复前 `nx_mgr_release_instance_leases()` 按 acquire 顺序（依赖项在前）逐个递减租约并停止。对于
`handler -> A -> B`，先递减 B 时 A 仍 RUNNING，`nx_mgr_dependency_needed(B)` 为真；随后停止 A 时传
`release=false`，A 停止后不会递归释放 B，最终 B 无 owner 但仍在运行。

修复：

- 先一次性递减整个实例的全部租约，再按数组反向（依赖方优先）停止。
- 每个候选依赖使用 `nx_mgr_stop_with_release(..., true)`，停止成功后递归释放它自己的 Requires 闭包。
- 任一停止失败立即截断剩余释放链，保留 `release_pending` 并记录首个错误；不允许在下游依赖方仍有
  进程/ExecStop/containment 资源时继续停它的依赖项。
- 显式启动的依赖仍由 `explicit_active` 保护；共享链按计数只在最后一个实例退出后回收。

回归（`test_instance_leases`）：

1. 单个 handler -> middle -> helper，实例退出后 middle/helper 均 STOPPED；
2. 两个实例共享同一链条，第一个退出后两者继续 RUNNING，最后一个退出后都 STOPPED；
3. 显式启动 helper，实例退出后 middle 停止但 helper 保持 RUNNING。

## 2. 服务 stdout/stderr 接入结构化日志

实现路径：

- `nx_service_output` 为每个服务/实例持有 stdout、stderr 两个匿名管道读端；子进程得到写端，manager
  只把读端设为 `O_NONBLOCK`，写端保持阻塞。默认尝试 1 MiB 管道容量。
- 新增 `nx_proc_spawn_plan_streams()`：在 fork/exec 前分别 `dup2` stdout 与 stderr；旧单 fd API 保持
  兼容。
- `nx_manager_poll()` 每轮按 64 KiB/服务预算读取，按换行切分，发出
  `type="service-output"`、`stream="stdout"|"stderr"`、`module="service"|"instance"`、`unit`、`pid`、
  `msg` 的 JSON 记录。
- 跨多次 `write()` 的半行会拼接；EOF 时补发最后一条无换行输出；超过 `NX_LOG_LINE_MAX` 的整行丢弃并
  重新同步，不产生半条 JSON。
- `Accept=yes` 实例在 sink 启用时走同一采集，并继续把原始字节镜像到 `LogDirectory/<instance>.log`；
  未启用 sink 时保持原来的直写文件/继承 stdio 行为。
- `nx_runtime_load()` 打开日志后把 sink 交给 manager；`nx_runtime_close()` 先关闭输出 fd，再关闭 sink。

## 3. 测试与验证

新增 `tests/integration/test_service_output.c`：

- 普通服务 stdout/stderr 分别落成记录，半行拼接，退出前无换行尾巴被 flush；
- 超长行整行丢弃后，下一行仍正常成帧；
- `Accept=yes` handler 同时产生结构化记录与原始镜像文件；
- `nx_runtime_load()` 的 sink 接线端到端生效。

现有 `test_instance_leases` 扩展到 8 个场景。完整套件 71 项通过、1 项既有 skip
（`test_exec_stop_cleanup`）。`tools/check-gcc-analyzer.sh`、文件行数门禁与 core boundary 通过。
