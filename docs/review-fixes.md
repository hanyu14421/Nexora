# 第十九节审查发现的核实与修复状态

issue #1 第十九节记录了一轮静态审查的发现（**尚未动态复现**）。本文件逐项记录当前处理状态，区分「已修复」「部分修复」「待处理/属评估项」，并注明对应的回归测试。修复以代码 + 测试为准，不以本文的陈述为准。

## A. 日志写入与轮转

| # | 发现 | 状态 | 处理方式与证据 |
|---|---|---|---|
| A1 | 轮转失败可能让 sink 失去可写 FD | **已修复** | 轮转先做重命名、再打开新文件；`rename` 失败直接返回 `NX_ERR_IO` 且**不关闭**现有描述符；新文件 `open` 失败时把当前文件改回原名。测试：`test_log_hardening/nx_test_failed_rotation_keeps_sink`（用同名目录挡住重命名）。 |
| A2 | 多进程写入与轮转缺少协调 | **部分修复** | 大小判定改为 `fstat(fd)` 读真实尺寸；写入前比较 inode，发现已被轮转则重开当前文件；轮转仍用 `<path>.lock` 的 `flock(LOCK_EX｜LOCK_NB)`。**未做**：单写入者/写线程架构、跨进程的“同时轮转”仲裁。测试：`nx_test_multiprocess_rotation_keeps_framing`（真实父/子进程各写 40 条，校验行完整与尺寸上限）。 |
| A3 | 短写可能留下不完整 JSONL 记录 | **已修复** | `write_all()` 循环处理 EINTR 与部分写入；仍短写时标记 `partial_pending`，下一次写入先补 `\n`。`PIPE_BUF` 不作为原子性依据已写进文档。测试：`nx_test_unwritable_sink_reports_loss`（`/dev/full` 上计数 `dropped`，不产生半行）。 |
| A4 | 轮转文件操作错误处理不足 | **已修复** | `unlink`/`rename` 返回值检查；任意一步失败即中止并返回 `NX_ERR_IO`，链式 rename 对 `ENOENT` 视为“该代尚不存在”而非失败。 |
| A5 | `O_NONBLOCK` 不能保证普通文件 I/O 不阻塞 | **已修复** | 去掉 `O_NONBLOCK`，文档改为“写入是普通 `write(2)`，慢盘可能阻塞调用线程；实现不做异步队列”。不再声称非阻塞。 |

## B. 日志查询与 follow

| # | 发现 | 状态 | 处理方式与证据 |
|---|---|---|---|
| B1 | follow 未应用与普通查询相同的过滤 | **已修复** | follow 的初始尾部与新增记录都经 `nx_log_line_matches()`。测试：`nx_test_follow_applies_filters`（只收到 web 记录，db 记录不输出）。 |
| B2 | follow 与 `-n` 的初始行为不完整 | **已修复** | 给定 `-n N`：先输出最近 N 条匹配记录再跟踪；未给 `-n`：先输出全部匹配历史。 |
| B3 | 字符串搜索提取字段不可靠 | **已修复** | 改为顶层成员扫描：逐 key 解析、匹配目标 key、跳过其它值（含嵌套对象/数组），不再受 `msg` 内容影响。测试：`nx_test_field_parser_is_strict`。 |
| B4 | `\uXXXX` 只保留低 8 位 | **已修复** | 正确解析 Unicode 码点，支持代理对并输出 UTF-8；孤立代理按非法转义拒绝。测试：`nx_test_unicode_surrogates`（U+1F600）。 |
| B5 | 需补充畸形/截断/超长输入测试 | **已修复** | 覆盖伪装字段、代理对、截断记录（截断点之前字段仍可读）、重复 key（首值优先）、非字符串值、目标缓冲过小（报不匹配而非截断）、6000 字符超长行。测试：`test_log_edges/nx_test_field_parser_edge_cases`。 |

## C. 事件到日志

| # | 发现 | 状态 | 处理方式与证据 |
|---|---|---|---|
| C1 | 事件出队后忽略日志写入结果 | **已修复** | 改为“先 peek、写入成功才 pop”：写入失败时事件留在环形队列，计数 `log_failures`；同一记录连续失败 `NX_EVENT_LOG_RETRY_MAX`（3）次后放弃并计入 `log_lost`，避免一条不可写记录堵住整个队列。测试：`nx_test_failed_event_stays_queued`。 |
| C2 | 事件时间与日志记录时间语义不一致 | **已修复（统一语义）** | 事件新增 `wall_ms`（`CLOCK_REALTIME`，发布时记录），日志 `ts` 用事件发生时间；**明确约定**：日志时间 = 事件时间，不另存落盘时间，跨进程顺序以写入为准。`timestamp_ms`（单调）仍用于 IPC 展示。 |
| C3 | 需测试队列满/写入失败/消费者延迟 | **已修复** | 覆盖写入失败与恢复、环形队列溢出（丢最旧、`dropped` 计数、`oldest` 前移）、每次只取一片的延迟消费者（limit 生效、余量仍在队列、顺序不乱）。测试：`test_log_edges/nx_test_queue_overflow_and_delayed_consumer`。 |

## D. 配置验证器 nx verify

| # | 发现 | 状态 | 处理方式与证据 |
|---|---|---|---|
| D1 | 报告容量满后退出码不反映被抑制错误 | **已修复** | 报告独立累计 `errors_total`/`warnings_total`/`unverified_total`，`nx_check_count` 返回总数，`summary:` 与退出码都基于总数。测试：`nx_test_suppressed_errors_still_fail`（超过上限 10 条仍 exit 1）。 |
| D2 | 环检测只报告有限信息 | **已修复（策略明确）** | 报告**互不相交**的多个环：每找到一个环就把环上节点标记为已处理并继续搜索；共享节点的环由第一条报告代表。策略写入 `docs/verify.md`。 |
| D3 | 依赖 Unit 类型校验不足 | **已修复** | 依赖名带后缀时必须匹配真实类型（`Requires=db.timer` 而只有 `db.service` → error），裸名按 `.service` 处理。测试：`nx_test_semantic_rules`。 |
| D4 | 依赖别名规范化不一致 | **已修复** | `Requires` 与 `Conflicts` 都先规范化（剥后缀）再比较，`db` 与 `db.service` 会被判为同一目标。测试：同上。 |
| D5 | 无法区分默认值与显式设置值 | **已修复（RestartSec）** | 解析器新增 `nx_unit.has_restart_sec`，`Restart=no` 的警告只在显式写了 `RestartSec` 时触发。测试：同上。 |
| D6 | 运行时容量与验证器容量不一致 | **已修复** | `NX_CHECK_UNIT_MAX` 直接取 `NX_UNIT_MAX`（32），超限目录报 error，“检查通过”即“运行时装得下”。测试：`test_check_capacity`（33 个 Unit 必然报容量 error）。 |
| D7 | `nx verify --all` 未实现 | **已修复** | `--all` 扫描 `/etc/nexora/system`、`/usr/lib/nexora/system`、`/run/nexora/system`；缺失目录跳过并在 stderr 说明，全部缺失才报错。目录列表可由 `NX_VERIFY_ALL_DIRS` 覆盖。 |
| D8 | 需补充大量报告/环/别名/容量回归测试 | **已修复** | `--all` 的目录列表可由 `NX_VERIFY_ALL_DIRS` 覆盖，测试不再依赖宿主路径：正常目录 `exit 0`、坏目录 `exit 1`、缺失目录只给 note、全部缺失 `exit 1`；目录内 33 个 Unit 报容量 error。测试：`test_nx_cli/nx_test_all_scans_system_dirs`、`test_check_capacity/nx_test_unit_capacity_matches_runtime`。 |

## E. main 常规 CI 可信度

| # | 发现 | 状态 | 处理方式与证据 |
|---|---|---|---|
| E1 | `tee` 管道可能吞掉失败 | **已修复** | `.github/workflows/main-ci.yml` 的每条步骤显式 `shell: bash` + `set -euo pipefail`，任一环节失败即步骤失败。 |
| E2 | 检查所有管道退出码传播 | **已修复** | 审计结论：仓库只有 `tools/check-file-size.sh` 与 `tools/check-core-boundary.sh` 两个脚本，两者均为 `set -euo pipefail`；CI 的 tee 管道已在 E1 处理，没有其它管道。 |
| E3 | 测试目标警告参数应与严格基线协调 | **已修复** | 测试与辅助程序改用与库相同的警告集：`-Wall -Wextra -Wpedantic -Wshadow -Wstrict-prototypes -Wmissing-prototypes -Wvla -Wpointer-arith -Wformat=2`；`-Werror` 下全部测试目标零警告。 |

## F. 统一 CLI 与部署架构

| # | 发现 | 状态 |
|---|---|---|
| F1 | `nx` 通过 execv 调多个前端 ELF，安装碎片化 | **未处理（评估项）** | 属架构评估建议，按 issue 要求“未经讨论前不直接重构”。当前事实：`nx` 只内建 `help`/`verify`，其余子命令委派，并在 README「尚未完成的工作」中明示。 |

## 未执行项说明

- 本轮所有结论基于本机 GCC Debug + `-Werror` 构建与 `ctest`（62 项，1 项既有 skip）；**未运行** Clang、ASan/UBSan/LSan、静态分析与发行版矩阵，这些属 Deep CI 范围。
- 并发相关结论来自真实多进程测试，但**未做**长时间压力循环；压力测试仍在 Deep CI/后续任务范围内。
