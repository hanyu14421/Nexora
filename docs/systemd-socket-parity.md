# systemd Socket 能力对齐路线

Issue #8 的后续目标不是“像 systemd 就能验收”，而是把 socket activation 的运行时语义、配置面和可观测性对齐到可逐项测试的程度。本文记录已确认的架构选择、现有差距和实施顺序。

## 已确认决策（2026-12-01）

1. **不链接 libsystemd**。`sd-event` 以自建 `nx-event` 形式实现：Linux epoll + timerfd，固定 source 容量，source/priority/timer/defer/enable/disable 语义对齐 sd-event 的常用模型。
2. **目标是对齐全量 systemd socket 能力**，包括：
   - `.socket` 指令与属性；
   - 完整运行时生命周期；
   - Accept=yes 的 per-connection 语义与连接上限；
   - D-Bus 控制面与属性变更；
   - socket/service 依赖关系；
   - 停止、重载、重启、失败回滚与可观测性。
3. **不把旧 poll 路径和新事件循环并排保留成两套产品逻辑**。`nx-event` 接入 socket 后，旧 `nx_activation_wait()` 只作为独立 CLI/诊断入口保留，不能成为 runtime 的第二条主路径。
4. **固定容量仍是基线**：`NX_SOCKET_MAX`、`NX_EVENT_MAX_SOURCES` 等上限先作为安全边界；如果全量配置需要超过固定容量，再单独评估动态扩容，不为“像 systemd”而无条件堆容器。

## 事件引擎（已落地）

`include/nexora/event/event.h` + `src/event/event.c`：

- epoll IO source，支持 READ/WRITE/EDGE、错误和 HUP；
- timerfd timer source，支持单次和周期，可重新 arm；
- defer source：只由 `nx_event_trigger()` 置 pending，在 IO/timer 回调之后按 priority 执行；
- priority 范围 `-64..63`，数值小的先执行；
- source 有 generation 和固定数组索引，epoll token 同时校验 generation，回调内释放 source 不会误触新对象；
- `nx_event_enable/disable/set_timer/set_priority`；
- `nx_event_run()` / `nx_event_loop_run()` / `nx_event_quit()`；
- `nx_event_has_waitable_sources()` 供运行时判断是否还有可等待 fd，避免没有 socket/timer 时忙转。

测试 `test_nx_event` 覆盖 IO readiness、timer 重启、defer priority、disable/enable、回调内释放 source、无 fd 等待判断。

## 当前 socket 能力矩阵

| 能力 | 当前 | 目标 |
|---|---|---|
| 生命周期状态 | `CONFIGURED/BOUND/LISTENING/PAUSED/STOPPING/STOPPED/FAILED` | 保留，补齐 start-pre/stop-pre 等管理阶段 |
| 事件引擎 | endpoint 注册为 `nx-event` IO source；timer 有唤醒 source；manager/IPC 仍每轮 0-timeout 轮询 | 所有等待面统一进 `nx-event` |
| listen 类型 | TCP/Unix stream、TCP/Unix datagram、Unix sequential packet、FIFO、netlink、special | 补 socket 选项和特殊地址形式 |
| 多地址 | 每 unit 最多 4 个 endpoint，全局 16 | 对齐 systemd 的多 listen 地址与动态容量 |
| Accept=no | 同 service 的 listener `dup()` 后交付 | 保留；补齐 fd 名称、顺序和激活协议 |
| Accept=yes | 每事件 accept 一个，交 Manager 起 handler；总连接数与 per-source 上限已生效，连接带 peer identity、连接对象、来源 socket/generation 与连接级可观测性 | 独立于 instance slot 的稳定连接 id、连接级停止排空 |
| 背压 | Manager handler 计数驱动端点 `PAUSED` | 保留权威计数，增加连接对象级可观测性 |
| Socket 选项 | Backlog、SocketMode、DirectoryMode、ReusePort、KeepAlive、KeepAliveTime/Interval/Count、NoDelay、FreeBind、Broadcast、BindIPv6Only、BindToDevice、ReceiveBuffer、SendBuffer、Priority、IPTOS、IPTTL、Mark、DeferAcceptSec、SocketUser/SocketGroup、Symlinks、TriggerLimitIntervalSec/Burst、PassCredentials、PassSecurity | SELinux、`Writable`、`SocketProtocol`、USB/MQ listener |
| Exec 钩子 | `ExecStartPre/Post`、`ExecStopPre/Post`，每阶段最多 4 条，支持 `-@:+!` 前缀；`TimeoutStartSec/TimeoutStopSec` 分别约束启动/停止阶段，默认 5 秒 | 保留；继续补更多 systemd 前缀组合测试 |
| 凭据与安全 | SO_PEERCRED（FDHolder）、Unix `PassCredentials`/`PassSecurity`（SO_PASSCRED/SO_PASSSEC） | 完整 SELinux 上下文与审计传播 |
| 控制面 | 文件配置 + CLI + NXIPC/1 | D-Bus 暂缓，未来归独立 `nx-logind`；socket runtime 不内嵌控制总线 |
| 依赖图 | `.socket`/`.timer`/`.target` 的 `[Unit]` 依赖进入统一图 | 保留；继续补跨 manager 引用 |
| 优雅退出 | `nx_fdholder_drain()`；socket close | socket 的 stop-pre、lameduck、在途连接排空 |
| 故障注入 | poll/accept/flag/unlink 已有 seam | 覆盖 bind/listen/dup/事件注册/关闭等全部阶段 |

## 实施阶段

### Phase E1：事件引擎并入 socket 运行时（已完成基础接入）

- `nx_activation` 增加 `nx_event_loop *` 绑定、endpoint source 表和事件回调；
- 每个 LISTENING endpoint 注册一个 `nx-event` IO source；
- 事件回调复用 `nx_socket_endpoint_request()`，没有复制 accept/dup/poll 逻辑；
- 端点进入 `PAUSED/FAILED` 或 `Accept=no` 交付 listener 集时 disable source，rearm/背压恢复时 enable；
- 事件 loop 注册失败、close、stop、start rollback 均释放 source，source generation 与 endpoint generation 一致；
- `nx-runtime` 的 socket 等待改由 `nx_event_run()` 驱动；Timer 增加一个内部 timer source 负责按 `nx_timers_next_delay_ms()` 唤醒；
- 旧 `nx_activation_wait()` 仅保留给 `nx-activate` 诊断，不再是 runtime 主路径。

仍保留的同步面：Manager 输出 pipe、IPC 监听和控制连接、日志 drain 仍在每轮 `nx_runtime_poll()` 以 0-timeout 轮询。它们不构成 socket activation 的第二条 accept 路径，但尚未统一为 `nx-event` source。

验收：`test_socket_endpoint` 覆盖 event source 注册、可读请求、PAUSED 不触发、恢复后重新触发、close 注销；`test_nx_event` 覆盖 source 语义；全量 94/94、ASan/UBSan 94/94 通过。

### Phase E2：配置面全量对齐

已完成第一批 listen 类型：

- `ListenSequentialPacket=`：Unix `SOCK_SEQPACKET`，走 `listen()/accept4()`，Accept=yes 与 stream 一样受 `MaxConnections`、`Handoff` 约束；
- `ListenFIFO=`：要求绝对路径；不存在时 `mkfifo()`，已存在时只接受 FIFO 节点；`O_RDWR|O_NONBLOCK|O_CLOEXEC` 打开，按首次可读交付；
- FIFO 只记录自己创建的路径，已存在的 FIFO 不接管、不删除；close 仍按 dev/ino 身份校验；
- 解析约束：`Accept=yes` 同时拒绝 datagram/FIFO/netlink/special；FIFO、sequential packet、special 路径必须绝对；每类最多 4 个地址，每 unit 最多 8 个 endpoint。

- `ListenNetlink=`：语法 `family groups`；family 支持 `route/usersock/firewall/inet-diag/netfilter/kobject-uevent/generic/audit`。创建 `AF_NETLINK/SOCK_RAW`，`bind()` 设置 `nl_groups`；只走 Accept=no 的服务交付，不做 accept。
- `ListenSpecial=`：绝对路径，要求字符设备或块设备；`O_RDONLY|O_CLOEXEC|O_NONBLOCK|O_NOCTTY` 打开，按可读事件交付；不接管路径、不 unlink。

测试：`test_socket_config` 覆盖新指令与非法路径；`test_socket_lifecycle` 覆盖 FIFO 实际可读交付、close 删除自建节点、Unix sequential packet 的 bind/listen/connect/request、netlink bind 和 special 文件请求。

### Phase E2c：socket Exec 钩子（已完成）

- `.socket` 支持 `ExecStartPre/ExecStartPost/ExecStopPre/ExecStopPost`，每阶段最多 4 条，单条上限 512 字节；
- `-` 前缀表示忽略非零退出；其余失败向上返回 `NX_ERR_IO`；
- 阶段顺序：`StartPre` 在 activation prepare 之前；`StartPost` 在 IPC/manager 启动后、runtime 标记 started 前；`StopPre` 在 manager shutdown 后、activation close 前；`StopPost` 在 activation close 后；
- 普通命令经 `sh -c` 执行；`@` 命令改为直接 `execv()`，要求绝对路径、可执行文件 token 与 argv[0] 分离；`:` 在 shell 路径上转义未转义的 `$`，禁用参数/命令替换；`+`、`!`、`!!` 已解析并保存在执行上下文；当前没有降权限制，因此不会改变实际权限；
- 单项超时由 `TimeoutStartSec`（StartPre/StartPost）或 `TimeoutStopSec`（StopPre/StopPost）控制，默认 5 秒，超时 SIGKILL 后再等 2 秒；运行时同步等待，不阻塞事件线程以外的新增并发面；
- runtime 启动失败会将 `ExecStartPre/Post` 的错误写入 rollback summary；停止阶段的错误写入 cleanup summary；
- 为实现 600 行约束，parser 的 endpoint/exec helper 拆到 `socket-config-endpoint.c`、`socket-config-exec.c`、`socket-config-internal.h`；runtime 的事件发射/hook 拆到 `runtime-event.c`。

测试：`test_socket_config` 覆盖四阶段解析、重复上限、`-` 前缀保留；`test_socket_exec` 覆盖执行顺序、四个 marker 落盘、失败时 `StartPost` 不执行并返回 `NX_ERR_IO`，并验证 `@` 自定义 argv[0] 与 `:` 的 `$` 不展开。

Exec 前缀实现补充：

- `@`：解析为直接 exec 向量，必须提供绝对可执行路径和 argv[0]；可执行 token 中出现 shell 元字符、相对路径、缺少 argv[0] 一律拒绝。该路径不经过 `/bin/sh`，因此不会把参数再解释成 shell 语法；
- `:`：保留原有 `sh -c` 路径，只把单引号外未转义的 `$` 转义为 `\$`；单引号内和已经 `\$` 转义的美元符不变，因此环境变量、`${...}`、`$(...)` 都不会被展开；
- `+` / `!` / `!!`：parser 接受并记录 elevated 语义；当前 Manager 尚无 `User=`/`Group=`/namespace/capability 降权路径，普通命令本来就以 Manager 权限运行，所以这三种前缀暂时不产生额外的权限变化。若未来实现降权，`+` 必须绕过全部权限限制，`!` 只绕过 user/group 凭据切换；在此之前不声称它们提供了新的提权保证；
- 前缀可以任意顺序组合；重复 `@`、重复 `:`、`+`/`!`/`!!` 同时出现会在解析期拒绝；
- 前缀解析覆盖 Service `ExecStart/Stop/Reload`、socket 四阶段 hook 和 `Accept=yes` handler，因为都经过同一个 spawn 入口。

### Phase E2d：公共 socket 选项（已完成）

- 新增 `BindToDevice`、`ReceiveBuffer`、`SendBuffer`、`Priority`、`IPTOS`、`IPTTL`、`Mark`、`KeepAliveTimeSec/IntervalSec/Count`、`DeferAcceptSec`、`SocketUser/SocketGroup`；
- 所有选项在 `bind()` 前通过 `nx_socket_apply_options()` 落到 fd；Unix、TCP/UDP、netlink 共用同一路径，不保留“只解析不生效”的装饰性字段；
- `SocketUser/SocketGroup` 在 Unix socket/FIFO 路径创建并记录 dev/ino 身份后执行 `chown()`，仍先校验路径没有被替换；
- 约束：keep-alive 调优要求 `KeepAlive=yes`；`DeferAcceptSec` 要求 `Accept=yes` 且为 TCP stream；`SocketUser/Group` 要求 Unix 路径 endpoint；网络类选项要求至少一个 fd endpoint；
- 解析器拆分 `socket-config-options.c`，运行时选项统一到 `socket-options.c`，避免 `socket.c` / `socket-config.c` 超 600 行。

测试：`test_socket_config` 覆盖选项解析、重复检测、keep-alive/defer/user 约束；新增 `test_socket_options` 在真实 fd 上读取 `SO_RCVBUF/SO_SNDBUF/SO_REUSEPORT/SO_KEEPALIVE/SO_PRIORITY/IP_TOS/IP_TTL/TCP_NODELAY/TCP_KEEPIDLE/TCP_KEEPINTVL/TCP_KEEPCNT/TCP_DEFER_ACCEPT`，并校验 Unix socket 的 uid/gid。全量 96/96、ASan 96/96 通过。

### Phase E2e：Unix 凭据传播与 Symlinks（已完成）

- `PassCredentials=yes` 在 Unix socket 上设置 `SO_PASSCRED`；`PassSecurity=yes` 设置 `SO_PASSSEC`（SELinux 可用时），两者要求 Unix 路径 endpoint；
- `Symlinks=` 支持空格分隔的多个绝对路径，最多 4 条；socket/FIFO 路径创建成功后建立 symlink，停止时只删除仍指向本 manager 路径的链接，不碰被替换的节点；
- symlink 创建失败会回滚当前 endpoint 的 socket 路径；close 在 unlink 主路径前先清理链接；
- 解析 helper 移到 `socket-config-options.c` / `socket-config-endpoint.c`；运行时 symlink 逻辑独立为 `socket-symlinks.c`，`socket-config.c` 回到 600 行内。

测试：`test_socket_config` 覆盖 PassCredentials/PassSecurity 的 Unix 约束、Symlinks 多路径/重复/相对路径；`test_socket_options` 在 Unix socket 上读取 `SO_PASSCRED`，校验两个 symlink 创建并在 close 后消失。全量 96/96、ASan 96/96 通过。

补充完成：

- `DirectoryMode=`：Unix stream/datagram/FIFO 的父目录按给定八进制模式递归创建；只对新建目录执行 `chmod`，已存在目录不改权限；FIFO 与 Unix 路径共用同一校验；
- netlink family 表扩展到 `sock-diag/nf-log/xfrm/selnl/ip6-fw/dnrtmsg/scsi-transport/ecmd/rdma/crypto/smc/nft`，均按内核头文件条件编译；
- `TriggerLimitIntervalSec=/TriggerLimitBurst=`：默认 10 秒 / 200 次；runtime 用单调时钟滑动窗口计数，请求入口超限即把 socket 置 `FAILED` 并返回 `NX_ERR_IO`，错误文本带 unit、burst 和 interval。

测试：`test_socket_config` 覆盖 DirectoryMode/TriggerLimit/Exec 超时解析与非法值；`test_socket_lifecycle` 覆盖嵌套父目录创建和权限；`test_socket_accept_source` 覆盖 burst=2 时第三个连接被 trigger limit 拒绝；`test_socket_exec` 覆盖钩子超时终止。

尚未完成：special 的更多设备类型、SELinux 上下文、完整 socket 选项。继续按下面原清单推进。

- 扩展 `.socket` parser：listen 类型、地址、选项、Exec 钩子、凭据、权限、资源字段；
- 每个指令必须有范围校验、重复检测、冲突检测和错误行号；
- 配置值进入 runtime/endpoint，不允许 parser 认识但运行时不生效的“装饰性指令”；
- 增加指令矩阵测试：合法/非法/边界/组合冲突。

### Phase E3a：per-source 连接上限（已完成）

- accept 后采集连接来源：Unix 使用 `SO_PEERCRED`（pid/uid/gid），TCP/IPv4/IPv6 使用对端地址（不含端口）；
- 来源 identity 随 `nx_activation_packet` 传入 Manager，并保存在 handler 的 connection packet 中，handler 重启后仍保留；
- `.socket` 新增 `MaxConnectionsPerSource=`（1..1024，要求 `Accept=yes`）；
- Manager 在起 handler 前同时检查总 `MaxConnections` 与 per-source 计数；超限返回 `NX_ERR_CONFLICT` 并关闭已 accept 的 fd；
- 计数逻辑拆到 `manager-connection-limit.c`，`manager-instance.c` 保持 600 行内。

测试：`test_socket_config` 覆盖解析与 `Accept=yes` 约束；新增 `test_socket_accept_source` 用两个同源 TCP 连接和 `/bin/sleep` handler 验证第二个 handler 被 per-source 上限拒绝。全量 97/97、ASan 97/97 通过。

### Phase E3：Accept=yes 连接对象与连接级可观测性（基础已落地）

- 连接对象直接复用 Manager 的 active service instance：`nx_connection_info` 暴露
  connection id、service、来源 socket、socket generation、peer、状态、pid、启动时间、
  最后退出码/信号和 handler 上限；查询接口为 `nx_manager_connection_at()` 及按
  service/socket 的计数函数；
- activation packet 携带来源 `socket_name` 与 `socket_generation`，runtime 在 handler
  启动成功/失败后把结果记账到对应 endpoint；stale generation 的结果会被忽略；
- 每个 socket endpoint 维护 `connections_accepted`、`connections_rejected`、
  `last_connection_error` 和 `pause_reason`；per-source 拒绝、重复激活抑制和
  spawn 失败都会进入拒绝计数与最后错误；
- runtime 在每次 poll 后按权威 handler 数量刷新 Accept=yes 背压：达到
  `MaxConnections` 时 listener 进入 `PAUSED` 并写入暂停原因，handler 退出后恢复
  `LISTENING` 并清空原因；EMFILE/ENFILE 的暂停原因继续沿用同一字段；
- `nx ctl list` 输出 `CONN` 行；`status <socket>` 输出 `connections/accepted/rejected/
  pause/last_connection_error`，`status <service>` 输出当前 `connections`；
- 新增 `test_socket_connection_object` 覆盖总连接上限暂停/恢复与 per-source 拒绝的
  可观测性；`test_socket_accept_source` 增加连接对象快照断言。全量 99/99、ASan 99/99、
  UBSan 99/99 通过。

仍待补齐：连接对象独立于 instance slot 的稳定 id/generation 命名空间；同一 service
下多个同名 endpoint 的精确归属；停止时“先停 accept、再排空或终止在途 handler”的
独立连接级排空策略。当前停止仍走既有 service instance 停止路径。

### Phase E4：D-Bus 控制面（暂缓）

D-Bus bridge 已从 main 移除，不进入 socket runtime。后续把 D-Bus 作为独立 `nx-logind`
组件的接口层，由 logind 统一会话、seat、电源策略与总线对象；`nx-runtime` 继续只持有
Unit/Socket/Timer 生命周期，不链接 libdbus，也不把总线 watch 塞进 `nx-event`。

### Phase E5：依赖图、重载与故障矩阵（已落地）

- `.socket` 的 `[Unit]` 支持 Description/Requires/Wants/After/Before/Conflicts，
  依赖随 prepared `.socket` 节点进入同一张 Service Manager 图；
- `.target` 作为 `Kind=group/Ready=immediate` 的 prepared 节点加载，可被
  service `Requires=`/`After=`，启动 target 即启动其依赖闭包；
- `restart` 传播：同步 restart 在停止前捕获活跃 Requires 闭包并逐层重启；
  异步 restart 给依赖者打 `restart_after`，直接父节点 RUNNING 后再启动；
- `reload` 分两条路径：`reload UNIT` 仍是 service `ExecReload` helper；
  `nx ctl reload-sockets` / IPC `reload-sockets` 重新读取 `.socket` 快照：
  按 endpoint identity 逐个保留，未变化的 listener 保留 fd 与 generation；
  同一 unit 只增删一个地址时，未触及的 listener 继续服务，只绑定新地址。
  可在线应用的交付策略（Service、Accept、Backlog、MaxConnections、
  MaxConnectionsPerSource、TriggerLimit、FileDescriptorName、LogDirectory、
  Description、Exec 超时）直接刷新到保留的 fd；路径、权限、凭据、协议选项等
  结构性变更仍 fail closed 并提示 restart。
- 解析、bind 或 event 注册失败时旧 listener 继续服务；提交后才关闭被移除的旧
  listener。故障矩阵仍以现有 seam 覆盖 bind/listen/dup/accept/event add/close；
  reload 测试覆盖保留、替换、逐 endpoint 复用、bind 失败回滚和删除。
- 重复激活不再立即 rearm：服务处于 STARTING/RUNNING 时 listener 保持 disarmed，
  由 STOPPED/FAILED 状态统一 rearm，避免同一排队连接反复触发并耗尽 TriggerLimit；
  Accept=no 的 dup 中途失败也会恢复已 disarm 的 listener。

## 验收原则

- 不以“代码里有 systemd 同名选项”作为完成标准；每个选项必须有运行时效果和测试。
- 不保留两套主循环；poll 只作为独立诊断路径。
- 不用动态容器掩盖固定容量的安全边界；扩容必须先有压力数据。
- 每个阶段独立可构建、可测试、可回滚，避免把全量能力压成一个不可审查的大补丁。
