# 第二十六节补充审查修复状态

审查基线：main `b89b5f0`（issue #1 第二十六节修复之后）。
执行环境：Linux 本地 GCC Debug；`ctest --test-dir build -j4` 69 项通过、1 项既有 skip
（`test_exec_stop_cleanup`）。

## A. 同一启动计划内的互斥 Unit

状态：已修复。

`nx_mgr_stop_conflicts()` 为保证“计划自身成员不互相停”，会跳过任何已在本计划内的
Unit。该规则对“计划里只有一个互斥单元、另一个在计划外”是正确的；但
`start_all` 或依赖闭包可能把 `Conflicts=` 两端的 Unit 同时拉进同一个计划，此时两边
互相跳过，逐 Unit 的 spawn 防线只能拦住第二个，第一个已经启动，计划以部分启动失败
收场。

修复：`nx_mgr_run_plan()` 在执行任何状态变更前调用 `plan_check_conflicts()`，成对
扫描计划内 Unit 的 `Conflicts=` 关系；一旦命中即写入
`start plan contains conflicting units '<a>' and '<b>'` 并返回 `NX_ERR_CONFLICT`，
不启动任何 Unit。该检查同时覆盖 `nx_manager_start`、`nx_manager_start_all`、
依赖闭包 / transient overlay 与重启路径，因为四者最终都经过 `run_plan()`。

## B. STOPPING 单元不得被当作已释放

状态：已由回归测试锁定。

已有修复把 `STOPPING` 视为仍持有资源；本次补充测试在首次启动失败后（A 停在
`STOPPING` 且仍有进程组）再次请求启动 B，确认仍返回冲突且不会跳过 A，也不留下
B 的进程。

## C. 回归测试

`tests/integration/test_conflicts.c` 新增：

1. 启动失败后 A 停在 `STOPPING` 且 `has_proc`，第二次启动 B 仍失败，A 未被跳过。
2. `start_all()` 拉入互相 `Conflicts=` 的 A、B，计划级拒绝，两者均保持
   `STOPPED`、无进程，错误信息包含 `conflicting units`。

## D. 仍属 Deep CI 的验证

Alpine / musl / Chimera 矩阵、ASan / TSan、procfs 不可用故障注入、父目录并发替换
竞态注入与真实 cgroup v1/v2 placement 仍由专用验证分支承担，main 常规 CI 不添加。
