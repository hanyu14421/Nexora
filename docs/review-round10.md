# 第二十七节修复状态

审查基线：main `cbc3c4e`（第二十七节正文基于 `550fa83`）。
执行环境：Linux 本地 GCC Debug；`ctest --test-dir build -j4` 70 项通过、1 项既有 skip
（`test_exec_stop_cleanup`）。

## A. Accept=yes 实例依赖租约

状态：已实现。

- `nx_instance` 新增 `lease_deps[]` / `lease_count`，按 service-table 索引记录本次依赖闭包
  实际带入的 Unit；`nx_service` 新增 `transient_leases` 计数。
- 租约在 `nx_mgr_run_plan()` **之前** acquire，保证计划启动的依赖有明确 owner；计划失败、
  强依赖不可用、日志打开或 spawn 失败时统一 rollback，不让部分闭包遗留为无主服务。
- 实例正常退出、spawn 失败、重启失败、`nx_mgr_stop_instances()` 与 shutdown 都在
  `close_instance()` 中释放一次；`Restart=` 等待期间实例槽仍在，租约继续持有。
- `nx_mgr_dependency_needed()` 统一判断显式 lease、实例 transient lease 与活跃
  `Requires`；scheduler release、实例释放和公开的 `nx_manager_active_requires()` 使用同一语义。
- 多个实例共享依赖按计数释放；显式启动的依赖不会被最后一个 handler 退出停掉。

## B. Requires 反向停止失败传播

状态：已修复。

- `stop_dependents()` 返回 `nx_error`；任一强依赖方未达到 `STOPPED` 且释放进程/ExecStop/
  containment/restart 资源时，`nx_mgr_stop_with_release()` 返回该错误，不继续停止被依赖目标。
- 嵌套链按最深依赖方优先；上游失败截断该分支，目标与尚未轮到的依赖保持运行。
- 错误保留首个失败 Unit 与原因，不被根目标的成功覆盖。

## C. 回归测试

- `tests/integration/test_instance_leases.c`：
  1. 两个实例共享 helper，逐个释放，最后一个退出后 helper 才停止；
  2. 显式启动的 helper 在所有实例退出后仍运行；
  3. 依赖闭包成功后日志打开失败，隐式依赖回滚；
  4. 另一个服务释放自己的依赖声明时，活动实例租约阻止 helper 被提前停止；
  5. `Restart=always` 等待重启期间租约保持，关闭实例后 helper 停止。
- `tests/integration/test_stop_propagation.c`：
  1. A Requires B，A 清理失败时 stop(B) 返回错误且 B 保持 RUNNING；
  2. C Requires A Requires B，C 失败时 A/B 均不越过停止顺序；
  3. 清理恢复后按 C→A→B 成功停止。

## D. 验证边界

- 本节为本地构建与真实子进程测试；ASan/TSan、musl/Alpine/Chimera 与独立故障注入仍由
  ChatGPT 的 Deep CI 承担。
- 释放失败仍保留 `release_pending` 与监督资源，但本轮未新增后台无限重试；失败会通过
  API/事件报告，避免把“未释放”伪装成成功。
