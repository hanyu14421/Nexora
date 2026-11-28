# 第二轮/第三轮审查（§20、§21）修复状态

审查基线：main `b5a0a1bf93ee45d1d8d489713f53947461e78c2e`（issue #1 第二十节、两个第二十一节）。
本节记录实现侧的逐项处理结果。所有条目都在本机 GCC Debug + `-Werror` 下编译并运行 `ctest`
（63 项，1 项既有 skip）。**未运行** Clang、ASan/UBSan/LSan/TSan、静态分析与发行版矩阵，
这些属 ChatGPT 专属 Deep CI 范围。

## §20 Socket / FD Holder / IPC / cgroup 第二轮

| # | 发现 | 状态 | 处理与证据 |
|---|---|---|---|
| A1 | 启动时可能 unlink 仍在使用的 IPC socket | **已修复** | `nx_ipc_start()` 在删除既有路径前用 `socket_is_live()` 真实 connect 探测；活跃监听端返回 `NX_ERR_CONFLICT`，不再 unlink。`bind()` 返回 `EADDRINUSE` 时也只允许替换探测为死连接的路径，且仅重试一次。测试：`test_ipc_protocol/nx_test_second_server_conflicts`（第二个 Manager 启动失败，第一个仍能完成 `welcome`）。 |
| A2 | quit 后同一缓冲区中的后续命令仍可能执行 | **已修复** | `read_client()` 在 `close_after_flush`/`overrun` 生效后立即停止解析并丢弃该连接剩余输入。测试：同文件的 `nx_test_quit_discards_trailing_commands`（单次 write `quit\nstart app\n`，只收到 quit 应答，服务保持 `STOPPED`）。 |
| B1 | consume RETRIEVE 发送失败可能永久丢 FD | **已修复** | 改为“先发送、后提交”：只有 `nx_fdh_frame_send()` 成功后才清空 entry 并关闭本地副本；发送失败保留 entry 与 FD。测试：`test_fdholder_wire/nx_test_consume_retrieve_failure_keeps_fd`（peer 已断开时返回 `EIO`，entry 仍在、FD 仍可用）。 |
| B2 | SETDUMP 批量恢复不是原子提交 | **已修复** | `nx_fdh_handle_setdump_data()` 改为两遍：第一遍完整校验帧内每个 ID、deadline、帧内重复与剩余容量，第二遍才提交；坏尾数据返回 `EPROTO`/`EBUSY`/`ENFILE`，不留下半恢复状态。测试：同文件的 `nx_test_setdump_frame_is_atomic`。 |
| C1 | Unix socket 清理仅凭路径字符串 | **已修复** | `create_unix()` 在 `bind()` 成功后记录节点 `dev/ino`；`chmod`、失败回滚 `unlink` 与 `nx_activation_close()` 都先核对路径仍指向该节点，不匹配时只放弃所有权、绝不触碰替换对象。测试：`test_path_ownership`（正常 close 删除自身 socket；路径被替换为普通文件后 close 不删除替换对象）。 |
| C2 | prepare 部分失败回滚与 close 失败语义 | **已确认，保持现有语义** | 回滚仍走 `nx_activation_close()`；任何 unlink 真正失败会保留 ownership 与 `cleanup_pending`，下一次 `nx_activation_prepare()` 明确返回 `NX_ERR_CONFLICT` 而不是重复绑定；`test_cleanup_retry` 覆盖注入 unlink 失败后的重试。 |
| D1 | spawn 握手 pipe 的 CLOEXEC 失败被忽略 | **已修复** | 改用 `pipe2(O_CLOEXEC)`（需 `_GNU_SOURCE`）；创建失败直接走现有 containment 清理，不再有“设置失败仍继续”的静默路径。 |
| D2 | cgroup containment 能力边界 | **保持诚实表述** | 源码注释与文档继续说明成员检查是 cooperative/best-effort 证据；本节不新增强制隔离承诺。 |

## §21 IPC / Unix socket 路径所有权与 FD Holder 协议边界（第三轮）

| # | 发现 | 状态 | 处理与证据 |
|---|---|---|---|
| A | bind 成功前就声明路径所有权，失败时可能删他人 socket | **已修复** | `path_owned` 只在 `bind()` 成功后置位，并同时记录 `dev/ino`；`bind()` 竞争失败/`listen`/`chmod` 失败的自清理都走 inode 身份核对，竞争失败者不会 unlink 胜者的路径。 |
| B | `create_unix()` 的 chmod/失败清理依赖 pathname | **已修复** | 同 §20 C1：`chmod` 前核对 inode，失败回滚只在身份匹配时 unlink；正常 close 同样按身份清理。 |
| C | quit 后仍处理后续命令 | **已修复** | 同 §20 A2。 |
| D | FD Holder deadline wire 解码缺范围检查 | **已修复** | `nx_fdh_decode_deadline()` 拒绝 `nano >= 1e9`、拒绝会溢出的 `sec`（含毫秒加法余量）、拒绝超出可表示区间的 delta；`UINT64_MAX` 仍是“永不过期”哨兵。decode 失败不改变 holder 状态。测试：`test_fdholder_wire/nx_test_deadline_wire_bounds`（哨兵、非法纳秒、上界、过期值与乘加上溢）。 |

## §21 Timer 持久化触发与失败恢复（第三轮）

| # | 发现 | 状态 | 处理与证据 |
|---|---|---|---|
| A | 目标启动失败前就提交持久化游标 | **已修复** | Persistent 日历改为两阶段：到期只推进内存游标并标记 `commit_pending`；`nx_manager_start()` 成功后才写 stamp。失败保留磁盘旧游标，进程重启后补发；运行期间 1 秒节流重试启动+写盘。测试：`test_timer_runtime/nx_test_persistent_failed_start_keeps_cursor`（拒绝启动不写盘、pending 保留、重试有节流）。 |
| B | stamp 写失败但内存游标仍前进且只报一条错误 | **已修复** | 写盘失败不再视为已消费：保持 `commit_pending`、置 `persistence_degraded`、由重试循环恢复，`nx_timers_error()` 暴露原因。测试：`nx_test_persistent_stamp_failure_recovers`（只读目录下 pending+degraded，恢复写权限后自动提交）。 |
| C | `rename` 不等于崩溃持久性 | **已修复（协议增强）+ 文档限定** | `write_stamp()` 现在临时文件 `fsync` → `rename` → 父目录 `fsync`；文档明确区分“原子可见”与“断电级持久”，不承诺文件系统之外的能力。 |

## 附带修复（ChatGPT 深查疑点）

| 发现 | 状态 | 处理与证据 |
|---|---|---|
| 单个 Unit 启动失败后，已成功启动的隐式依赖未被回收 | **已修复** | `nx_manager_start()` 失败分支除清 `explicit_active` 外，置 `release_pending` 并调用新增的 `nx_mgr_release_after_failed_start()`，从失败目标出发回收仍无主的依赖闭包，不必等后续 stop/poll。`nx_mgr_set_release()` 此前无调用方的问题随之有了明确路径。测试：`test_service_manager/nx_test_failed_start_releases_dependencies`。 |

## 未覆盖 / 限定说明

- FD Holder consume 的“header/SCM_RIGHTS 已送达但 payload 失败”属于协议级半送达窗口：当前语义是
  发送成功后即视为客户端持有副本（本地副本关闭），不实现确认重传；文档与代码注释都写明这一边界。
- §20 C2 未新增“close/unlink 连续失败”的动态测试，沿用 `test_cleanup_retry` 的单次失败注入。
- spawn CLOEXEC **故障注入**测试未新增（`pipe2` 失败路径只能在 OOM/FD 耗尽场景触发，测试环境
  无法稳定构造）；改为移除原先被忽略的 `fcntl` 路径，使该失败模式在源码层不可达。
- 本节所有结论均为本机静态修复 + 自动化回归；未运行 Clang/Sanitizer/发行版矩阵，不能标注为动态
  全量复现。
