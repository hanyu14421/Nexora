# 第二十六节审查修复状态

审查基线：main `50f6d911eec76f6541ad735cdbee8f45f4a97f37`（issue #1 第二十六节）。
执行环境：Linux 本地 GCC Debug；`ctest --test-dir build -j4` 68 项通过、1 项既有 skip
（`test_exec_stop_cleanup`）；`tools/check-file-size.sh` 与 `tools/check-core-boundary.sh` 通过。
GitHub main workflow 另行验证。

## A. Conflicts 停止失败被忽略

状态：已修复。

- `nx_mgr_stop_conflicts()` 与 `nx_mgr_stop_conflicts_units()` 由 `void` 改为返回 `nx_error`，
  不再用 `(void)nx_manager_stop()` 丢弃结果。
- 冲突判定从“仅 `RUNNING`”扩展为“仍持有资源”：`STARTING`、`STOPPING`、以及仍带进程 /
  containment / ExecStop 助手 / `restart_pending` 的 `FAILED` 都视为占用，必须尝试停止。
  计划自身的成员不互相停。
- 三个调用点全部改为 fail closed：`nx_manager_start()`、`nx_manager_start_all()`、
  依赖重启路径；依赖闭包 / transient overlay 路径同样在 `nx_mgr_stop_conflicts_units()`
  返回错误时中止，不再执行 `nx_mgr_run_plan()`。
- `nx_mgr_start_unit()` 增加最终防线：spawn 前扫描互斥 Unit，只要对方仍在 `RUNNING` /
  `STARTING` / `STOPPING`，或 `STOPPED` 之外仍持有进程 / ExecStop / 待重启资源，直接返回
  `NX_ERR_CONFLICT`。这样即使未来新增调用路径忘了预先停止冲突，也不会出现两个互斥服务重叠。
- 同步停止的超时升级改走 `nx_mgr_kill_process_group()`，与异步路径共用同一 kill 接缝，
  错误处理保持一致。

## B. 回归测试

新增 `tests/integration/test_conflicts.c`：

- `nx_test_conflicts_stop_failure_blocks_start`：A 与 B 互斥；让 A 的停止路径确定性失败
  （ExecReload 辅助进程 reaper 拒绝回收），`nx_manager_start(b)` 必须返回错误，B 保持
  `STOPPED` 且无进程，A 仍保留监督（`STOPPING` + `has_proc`），错误原因包含
  `conflicting unit`；随后恢复停止能力，停止 A 后同一启动成功。
- 该用例同时覆盖“冲突服务处于 `STOPPING` 仍持有进程”这一旧实现会跳过的分支。
