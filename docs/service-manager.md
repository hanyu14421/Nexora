# Service Manager（P0/P1）

Issue #5 的 P0 范围：服务生命周期、进程监督、依赖管理与并行启动、systemd Unit 风格配置的明确子集，
以及用真实子进程完成的集成验证。P1 已追加 Socket Activation（含 systemd `Accept=yes` 与 s6 每连接
布局）和 Timer；per-service cooperative cgroup containment 已用于进程组退出确认。本轮统一运行时升级
新增持久依赖图、共享依赖 release、结构化事件日志、服务输出采集和 IPC 控制面；cgroup 资源限制与完整
Type=notify 就绪协议仍未实现。containment 不是无条件的内核成员边界：服务与 manager 同 UID 时，它无法阻止服务把自身迁移到可写的祖先或兄弟 cgroup。

## 1. 边界与非目标

- 普通用户态进程即可运行，**不要求 PID 1**，不安装全局 `SIGCHLD` handler，不回收与本管理器无关的子进程。组长退出先用 `waitid(P_PID, ..., WEXITED|WNOHANG|WNOWAIT)` 观察，保留 zombie 钉住原 PGID；确认组内无其它成员后才 `waitpid` 回收。推荐宿主保持默认可等待的 `SIGCHLD` 处置，并不要用宽泛的 `waitpid(-1, ...)` 抢收本管理器的子进程；这不是启动前提，若宿主违反该契约，管理器会进入下面的 fail-closed 身份丢失路径。
- Manager 本身不提供 `reboot` / `poweroff` / 系统级 shutdown；`nx_manager_shutdown` 只停止本管理器加载并启动的服务。PID 1 模式下 `nx ctl shutdown` 先经 Manager 停止服务，再由 runtime 收敛可见 PID namespace 内剩余进程，最后交给 `nx_pid1_shutdown_request()` 执行最终动作。
- 不做 PID 1 专属逻辑（信号转发给所有进程、`init.scope` 孤儿收养、系统挂载）——这些在 `src/pid1/` 中实现；Manager 只接收 runtime 设置的 cgroup root，启动时不做收养。
- 单线程事件循环，不支持并发调用同一个 manager。

## 2. 配置子集

支持 `[Unit]`、`[Service]` 与 `[Lifecycle]` 三个 section。**未支持的一律解析失败**，不会静默忽略。

`[Lifecycle]` 是 Nexora 自己的生命周期语义，不是 systemd `Type=` 的别名；`Type=simple` 只作为历史写法保留为 `Kind=process` 的等价形式。

| Section | 指令 | 说明 |
| --- | --- | --- |
| `[Unit]` | `Description` | 仅描述，不参与调度 |
| | `Requires` | 强依赖，缺失即启动失败 |
| | `Wants` | 弱依赖，缺失忽略，失败不传播 |
| | `After` / `Before` | 仅排序，不隐含启动或失败传播 |
| | `Conflicts` | 同一启动计划内互斥；冲突服务必须先停止并释放全部资源，否则整个启动计划失败 |
依赖列表中的裸名按 Service 解析：`db` 与 `db.service` 等价，存为 `db`；`web.socket` / `job.timer` / `basic.target` 保留后缀，由 `nx-runtime` 注册的 prepared internal（`.target` 为 group）节点满足。`.socket`/`.timer` 的 `[Unit]` 依赖会复制到各自的 prepared 节点；`.target` 自身的 Requires/Wants 进入同一依赖闭包。独立 Manager 没有外部激活引擎，遇到这类依赖会在计划阶段报缺失。正式词法见 [Unit 语法规范](unit-syntax.md)。

| `[Lifecycle]` | `Kind=process` | 一个受监督的长驻进程；exec 握手成功即 ready |
| | `Kind=scripted` | ExecStart 是有限启动事务；退出 0 即 ready，之后无进程但保持 active，停止时执行 ExecStop（可选） |
| | `Kind=internal` | 无进程；start 立即 ready，active 到 stop；不接受 ExecStart/ExecStop/ExecReload |
| | `Kind=group` | 无进程的聚合单元；启动其依赖闭包，自身 active 到 stop；停止后按 owner 规则释放依赖 |
| | `Ready=exec\|exit\|immediate` | 可选；必须与 Kind 匹配，错误组合直接解析失败 |
| `[Service]` | `Type=simple` | 历史等价写法，等价于 `Kind=process`；不能与 `[Lifecycle] Kind=` 同时出现 |
| | `ExecStart` | 必填，仅一条；普通命令经 `/bin/sh -c` 执行，支持 `@` 直接 exec 与 `:+!` 前缀 |
| | `ExecStop` | 可选，停止前执行；与默认信号共享 `TimeoutStopSec` 预算 |
| | `ExecReload` | 可选，由 manager 异步监督；不改变生命周期状态，仅进入 `reloading` 相位 |
| | `restart` 传播 | 停止前捕获活跃 `Requires` 闭包；同步重启逐层恢复，异步重启在直接父节点 RUNNING 后恢复依赖者 |
| | `Restart` | `no` / `on-failure` / `always` |
| | `RestartSec` | 重启延迟秒数，默认 1 |
| | `TimeoutStartSec` | 限制 fork→exec 成功握手的时间，默认 10 |
| | `TimeoutStopSec` | 停止宽限，超时后 SIGKILL 进程组，默认 5；0 表示立即升级 |
| | `StartLimitBurst` / `StartLimitIntervalSec` | 重启次数限制，默认 5 次 / 10 秒；Burst=0 表示不限制 |
| | `RunInCgroup` | 可选，对齐 dinit 的有限 cgroup 放置：把进程写入**已存在**的 cgroup，不创建、不清理、不跟踪 |
| | `Environment` | 可选，可重复；每行一个 `KEY=VALUE`，最多 16 项；value 支持受控展开，未设置 `PATH` 时子进程得到 Nexora 默认 PATH |
| | `EnvironmentFile` | 可选，可重复，最多 4 个；绝对路径，支持 `-` 前缀表示文件缺失时忽略；文件为 `KEY=VALUE` 行，最多贡献 16 项，显式 `Environment=` 优先 |
| | `WorkingDirectory` | 可选，绝对路径；支持变量展开和 `-` 前缀（目录不存在时保持继承的 cwd）；其他 chdir 失败即启动失败 |
| | `Umask` | 可选，八进制 `0000..0777`；exec 前应用 |

语法约束：

- 只识别整行注释（`#`、`;`），不支持行内注释；不支持反斜杠续行。
- 普通命令原样交给 `/bin/sh -c`，因此 shell 的引号、管道、分号可用；`@` 前缀改为直接 exec，不经过 shell，只按 systemd 风格拆分 argv。不支持 systemd 的多 `ExecStart` 与 `;` 命令列表语义。
- 每个依赖列表最多 8 项，重复项报错；同名 Unit 文件报错。
- 文件必须是 `*.service`，名字限定为字母、数字、`_ - . @`；`Kind=group` 目前也放在 `*.service` 文件中，作为聚合单元。
- `Kind=scripted/internal/group` 不允许 `Restart=` 或 `RunInCgroup=`；`internal/group` 不允许任何 `Exec*`。
- `Accept=yes` 的 `@` 模板必须是 `Kind=process`，否则解析失败。

### 生命周期 Kind 与就绪语义

`Kind=process` 使用 `nx_proc_spawn` 的 CLOEXEC 管道确认 `exec` 成功：子进程 exec 失败会把 `errno` 写回管道，父进程据此判定启动失败；`TimeoutStartSec` 约束这段握手。这只证明“进程已成功 exec”，不证明应用已经可服务。它没有外部就绪协议，因此 exec 成功即进入 `running`。

`Kind=scripted` 的 `ExecStart` 是一个**启动事务**：manager 在 `STARTING` 中等待命令退出，退出 0 后进入 `RUNNING` 且不再持有进程。启动事务期间 `STARTING` 和 `nx_lifecycle_target` 是真实可查询的；失败或 `TimeoutStartSec` 到期会 SIGKILL 进程组并进入 `FAILED`。启动事务当前是单线程 manager 内的有界同步等待，因此等待期间不会处理其它服务的 stop；这是当前实现的明确边界，不是 systemd job queue。

`Kind=internal` / `Kind=group` 不运行命令，`STARTING -> RUNNING` 在同一个调用内完成；`group` 的依赖闭包由统一依赖计划启动，停止 group 后依赖按“仍有显式 lease / 实例租约 / 活跃 Requires”规则决定是否保留。

`Ready=` 只接受与 Kind 一致的组合：`process -> exec`、`scripted -> exit`、`internal/group -> immediate`。不接受 `notify`、`dbus`、`forking` 等外部/派生就绪协议；未实现的语义不会伪装成支持。

### 执行上下文

`Environment=`、`WorkingDirectory=`、`Umask=` 和 fd plan 在同一段 exec 前握手中应用：任何一项失败都会让子进程通过 handshake 报错，service 进入 `FAILED`，不会被误报为 `RUNNING`。

- `Environment=` 每行只接受一个 `KEY=VALUE`，最多 16 行；key 必须是 `[A-Za-z_][A-Za-z0-9_]*`。`EnvironmentFile=` 的条目先加载，显式 `Environment=` 后加载并覆盖同名 key；重复 key 按行序后者覆盖前者。value 在解析期做受控展开：`$NAME`、`${NAME}` 引用本 Unit 前面的已展开条目或宿主环境，`${NAME:-default}` 在未设置/为空时使用字面默认值，`$$` 表示字面 `$`；不做递归展开、命令替换或反引号求值。未定义变量直接解析失败。引号语法不支持，含引号会解析失败。重复 key 按行序后者覆盖前者。
- 子进程不会无条件继承 Manager 的 `PATH`：未写 `Environment=PATH=` 时注入 `NX_DEFAULT_PATH`（`/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin`）；显式 `Environment=PATH=` 优先，显式空值也保持为空。`${PATH}` 在解析期按同一顺序取值：先查本 Unit 前面已声明的 PATH，否则使用默认值，不读取 Manager 的 PATH；后面才声明的 PATH 不会被前向引用，保证检查与运行一致。
- `LISTEN_FDS`、`LISTEN_FDNAMES`、`LISTEN_PID` 由 activation fd plan 拥有，`Environment=` 设置这些 key 会被拒绝，避免覆盖 fd 交付语义。子进程启动前会无条件清除继承来的 `LISTEN_PID`；没有 activation fd 时也清除 `LISTEN_FDS` / `LISTEN_FDNAMES`。
- `WorkingDirectory=` 支持变量展开，展开结果必须是绝对路径，并且在 exec 前 `chdir` 成功；`-` 前缀表示目录不存在（`ENOENT`）时保持继承 cwd，其他错误仍然启动失败。
- `Umask=` 只接受八进制数字，范围 `0000..0777`，在 exec 前应用。
- 这些上下文同时适用于长驻 Service、`ExecStop`、`ExecReload` 和 `Accept=yes` 的 per-connection handler；它们都走同一个 spawn 实现。
- 所有 Exec 入口支持前缀 `@`（直接 exec + 自定义 argv[0]）、`:`（禁用 `$` 展开）、`+`/`!`/`!!`（elevated 标记）；`-` 仍只在 socket hook 中表示忽略失败。`@` 要求绝对可执行路径且 token 不含 shell 元字符；`:` 只转义单引号外未转义的 `$`，保留原有 shell 语法。
- 当前没有 `User=`、`Group=`、namespace 或 capability 降权，普通命令已经以 Manager 权限执行，因此 `+`/`!/!!` 目前不改变实际权限；实现降权路径前不得把它们描述成新的提权保证。
- 未实现 `User/Group=`、`Nice=`、`StandardOutput/StandardError`。`EnvironmentFile=` 只支持绝对值路径、无引号/无 shell 展开的 `KEY=VALUE` 行。文件值按字面量保存，不参与解析期变量展开，也不能被同一 Unit 的 `Environment=` / `WorkingDirectory=` 前向引用；需要受控展开时只能直接写入 `Environment=` / `WorkingDirectory=`。

## 3. 状态机

```
STOPPED --start--> STARTING --exec ok--> RUNNING --stop--> STOPPING --exit--> STOPPED
                                    RUNNING --clean exit (Restart=no)--> STOPPED
   |                  |                    |                    |
   |                  +--exec fail--> FAILED <--crash------------+
   +--dependency fail--> FAILED          FAILED --start--> STARTING
```

- **当前状态与目标状态分离（Dinit 参考模型）**：`nx_lifecycle` 在五值当前状态之外维护
  `nx_service_target`（`none/started/stopped`）。一个仍在 `STOPPING` 的 Unit 收到启动请求时，
  当前状态保持 `STOPPING`，目标改为 `started`，请求通过 `start_queued` 保留；停止完成后
  `poll` 的第一轮重新按完整依赖计划启动。`STARTING` 中收到停止请求时记录
  `target=stopped` 与 `stop_queued`，由 `STARTING -> RUNNING` 后的下一轮 poll 执行停止，
  不伪报提前停止，也不丢失请求。重复的同向请求合并，不产生第二套状态机。
- **激活来源可观察**：`activation_sources` 记录 `explicit/socket/timer/restart`，
  `transient_leases` 与活跃 `Requires` 数量表示实例租约和依赖激活；`explicit_active` 仍是唯一
  的 owner 决策，来源位只用于展示，不参与停止判定。`nx status` 同时输出
  `target=` 和 `active=`。
- `STARTING` 覆盖 fork->exec 握手；对 `Kind=scripted`，它覆盖整个启动事务，脚本退出 0 才进入
  `RUNNING`。这个等待不再占据启动调用线程，而是由 job 队列在 `nx_manager_poll()` 中推进。
- `RUNNING` 表示进程已成功 exec；立即崩溃会被事件循环发现并进入重启或 `FAILED`；`Restart=no` 时正常退出（exit 0）直接回到 `STOPPED`。
- `FAILED` 表示未成功启动、异常退出且不再重启，或触发启动次数限制。等待自动重启期间服务保持 `FAILED` 且 `restart_pending=true`，避免把“计划重启”伪装成运行中。
- **运行相位不是状态**：`nx_service_phase` 由当前生命周期状态与操作标志派生，只用于 status/CLI/工具展示：
  `STOPPED → inactive`（`restart_pending` 时 `activating`）、`STARTING → activating`、`RUNNING → active`、
  `STOPPING → deactivating`、`FAILED → failed`（`restart_pending` 时 `activating`）。
  只有 `RUNNING` 且 `reload_active` 时才是 `reloading`；`STOPPING` 且 ExecStop helper 或
  进程/Reload containment 尚待清理时是 `cleanup`。`FAILED`、`STOPPED` 等主服务状态优先，
  操作相位不会掩盖主服务崩溃或停止。相位不参与迁移、不写入 `nx_lifecycle`，也不存在
  `nx_service_state` 的 activating/reloading/cleanup 成员。每次合法迁移都会发布
  `NX_EVENT_STATE`，其中同时携带旧状态、新状态和派生相位。
- **事件驱动 Job 队列**：启动计划与停止闭包都编码为 `nx_job`，由 `nx_manager_poll()` 每次推进
  一小步，不在 manager 线程里 sleep 等待。启动 job 按依赖层级推进：只有低层 Unit 全部 `RUNNING`
  才启动下一层；`scripted` 处于 `STARTING` 时依赖方保持 `STOPPED`，脚本退出 0 后由同一事件循环
  继续。停止 job 按反向依赖顺序推进，`SIGTERM`、`ExecStop` helper、超时 `SIGKILL`、进程组
  quiescence 都由 poll 驱动，`STOPPING` 不再阻塞调用线程。同一目标的重复启动会合并到已有 job，
  停止中启动/启动中停止仍通过 `start_queued` / `stop_queued` 保留请求。
- `nx_manager_start_async()` / `nx_manager_stop_async()` / `nx_manager_restart_async()` 只入队并
  立即返回；restart 先排队 stop，再通过 `start_queued` 在停止结算后启动。
  `nx_manager_start()` / `nx_manager_stop()` 保留同步兼容语义，内部只等待覆盖该 target 的
  job 完成；无关的慢启动/停止仍由 poll 推进，但不会延长本次同步操作的预算。
  `nx_manager_start_all()` 和计划级调用才使用 `nx_mgr_wait_jobs()` 等待全部活跃 job。
  等待预算由本次 job 覆盖 Unit 的 `TimeoutStartSec` / `TimeoutStopSec` 推导，不再使用
  固定 120 秒；只有预算耗尽才返回超时，超时本身不取消仍在推进的 job。
  job 队列上限 `NX_JOB_MAX`，同一 manager 同时活跃的转换超过上限时返回
  `NX_ERR_CONFLICT`，不会静默丢弃请求。
- **唯一状态所有者**：`nx_service` 和 `nx_instance` 都只嵌入一个 `nx_lifecycle` 记录。
  `nx_lifecycle` 对外是不透明存储，结构体布局只在 `src/service/state.c` 内定义；读取必须使用
  `nx_lifecycle_state()` / `nx_lifecycle_since()` / `nx_lifecycle_reason()`，写入只能经过
  `nx_lifecycle_init()` / `nx_lifecycle_transition()` / `nx_lifecycle_note()`。因此
  `svc->life.state = ...` 这类直接赋值是编译错误，而不是代码约定。非法迁移会被拒绝并保持原状态、
  时间与原因不变。

## 4. 进程监督

- 每个服务在独立进程组中启动（`setpgid`），停止与超时升级都针对整个进程组。
- **组长（shell）退出不等于服务树退出**：组长退出后不立即 reap，而是用 `WNOWAIT` 保留其 zombie，继续钉住原进程组 ID（Linux 在组内仍有任一进程，包括 zombie 时不会释放该 PGID）。管理器用 cooperative containment 的 `cgroup.procs` / `cgroup.events`（可用时）或 `/proc/*/stat` 的 `pgrp`（fallback）判断组内是否还有其它成员；组长先退出时继续等待，超时后 SIGKILL。组 SIGKILL 连续失败 3 次后停止重复投递，保留 `has_proc`/containment 并记录 `retry budget exhausted`，避免永久失败路径每轮打满事件循环。
- 只有确认组内没有其它成员后才调用 `waitpid` 回收组长。回收后 `reaped=true`、`identity_lost=false`，`nx_proc_signal()` 直接拒绝，绝不会再把数字 PGID/PID 当成原进程身份；这避免 PGID 被无关进程组复用后出现假存活或误杀。若回收时仍有 retained containment，`nx_proc_group_state()` 不再直接返回 `EMPTY_KERNEL`，而是继续检查该 containment 子树，避免“组长已回收”被误当成“整棵服务树已清空”。
- **外部 reap / 自动 reap 是独立的 fail-closed 状态**：宿主设置 `SIGCHLD=SIG_IGN` / `SA_NOCLDWAIT`，或其它组件用宽泛 `waitpid` 收走组长时，`waitid(WNOWAIT)` 会返回 `ECHILD`。这不等于进程组已经退出：管理器设置 `reaped=true` 与 `identity_lost=true`，保留 `has_proc` 和生命周期状态，使用 cooperative containment 的子树状态（若可用）或 `/proc` 扫描原 `pgrp` 判断是否还有成员；因为组长身份已丢失，后续 `nx_proc_signal()` 默认返回 `NX_ERR_IO`，绝不向可能复用的 PGID 发信号；只有存在 containment 且请求 SIGKILL 时，才通过 `cgroup.kill` 安全终止仍留在该子树内的成员。若组内仍有后代，Service/Instance 保持 `FAILED` 与资源所有权，错误原因记录 `identity lost; not signaling`，不会迁移 `STOPPED`、释放槽位或关闭连接 fd；只有组扫描确认无成员后才结算。该路径宁可卡在失败关闭，也不伪报已停止。
- **per-service cooperative cgroup containment（可用时）**：`spawn_internal()` 在 fork 前创建私有 `nx-<pid>-<seq>` 子目录；子进程在 exec 前把自己的 PID 写入 `cgroup.procs`，因此 shell 及其后代从第一条指令起就被包含，不存在“先 fork、后迁移”的初始逃逸窗口。`nx_proc_group_state()` 读取该 cgroup 的**整个子树**：先校验 `cgroup.events`，`populated 1` 直接返回 `UNKNOWN`，即使直接 `cgroup.procs` 为空也绝不继续走向空结果；只有 `populated 0` 才允许继续。随后检查直接 `cgroup.procs`/`cgroup.threads` 中任何非组长成员（得到 `LIVE`），并递归要求所有子 cgroup 也都 `populated 0` 且直接成员为空；`cgroup.threads` 用于防止“组长 TGID 已退出/被 reap，但同线程组仍有线程存活”被 `cgroup.procs` 的进程视图隐藏。`populated` 缺失、不可读、格式错误或非 0/1 值一律 `UNKNOWN`。内核的 `populated` 统计不包含 zombie，`cgroup.procs` 也不列出 zombie，因此 `WNOWAIT` 钉住的组长不会让 `populated` 保持 1，也不会阻塞“0 + 空列表”的判定。只有 `populated 0`、直接列表为空或仅剩 `WNOWAIT` 钉住的 zombie 组长、且所有子 cgroup 同样为空时，才返回 `EMPTY_BEST_EFFORT`。这里刻意不返回 `EMPTY_KERNEL`：服务和 manager 继承同一 UID，私有目录的 `mkdir(0755)` 只建立目录，不建立成员控制；当服务能写祖先或兄弟 cgroup 的 `cgroup.procs` 时，它可以把自身和后代迁出该子树。因此空子树是 cooperative 证据，而不是“服务树已消失”的无条件证明。identity-lost 路径仍拒绝向数字 PGID 发信号；只要 containment 存在，所有 SIGKILL 都通过 `cgroup.kill` 发送，仍留在子树内、即使 `setpgid()`/`setsid()` 脱离原进程组的后代也会被终止；已迁移到子树外的任务不在此保证内，fallback `/proc` 扫描只能在同一 PGID 仍保留时发现它们。cgroup 清空且递归删除成功后，才回收并释放 containment。
- **PID 1 的 manager root**：PID 1 启动时若成功建立 `init.scope`，会把自身和 root cgroup 中未受管进程迁入该 scope，再通过 `nx_manager_set_cgroup_root()` 把 manager 的 cgroup base 指回 scope 的父目录；因此服务 cgroup 是 `init.scope` 的兄弟，而不是嵌套在 scope 内。cgroup v2 不可写时保持默认发现路径，不伪造 scope。`init.scope` 只用于收养/归属，不是资源限制或不可逃逸边界。
- **containment 清理失败必须可观察、可重试**：`nx_proc_containment_destroy()` 递归删除空的子 cgroup，再 `rmdir()` 私有目录；任何 `opendir`/`stat`/`rmdir` 失败都返回 `NX_ERR_IO` 并**保留** containment 对象与路径，绝不先 `free()` 再丢路径。`nx_proc_reap()` 只在删除成功时清空 `proc.containment`；`nx_mgr_handle_exit()`、Service stop 与 Instance shutdown 看到残留 containment 会保留 `has_proc`/槽位/fd，记录 `containment cleanup failed; retaining supervision` 并返回错误，由下一次 poll 重试。spawn 的 poll error、timeout、handshake error 与 fork/pipe 失败也走同一所有权规则：先分类 `cgroup.kill` 与进程组/直接子 PID 的 kill 结果，再用**有界** `WNOHANG` 等待回收，绝不先进入无界 `waitpid(..., 0)`。`cgroup.kill` 失败但进程组 kill 成功时仍按确认回收与空子树清理；进程组 kill 失败时仅在 PID 仍是本管理器未回收子进程的情况下回退直接子 PID，`ESRCH` 视为组已消失；两者都失败、回收未在窗口内确认，或子进程尚未建立 containment 时，把 PID 挂入 pending 清理链（无 containment 时使用空路径 orphan 记录），由 `nx_manager_poll()` 每轮调用 `nx_proc_pending_cleanup_step()` 重试，绝不在销毁失败后丢掉唯一指针。子进程在 exec 前自行校验 `setpgid(0,0)`；失败会让握手带错误返回，而不是假设父进程的 `setpgid()` 已成功。pending 记录仍未清空或清理返回错误时，manager 用独立的 `cleanup_error` 写 `pending containment cleanup failed; retaining supervision`，不再覆盖服务启动超时、SIGKILL 失败等 `last_error`；`SIGKILL` 投递的 `EINTR` 重试，`ESRCH` 视为对应组/子进程已消失，`EPERM` 等真实失败保留记录。
- **cgroup2 挂载解析**：containment 不再硬编码 `/sys/fs/cgroup`。它从 `/proc/self/mountinfo`
  选择 `cgroup2` 行，按 mount root + mountpoint 解码 `\040` 等转义，再与 `/proc/self/cgroup`
  的 unified path 组合。mount root 必须是 self path 的祖先（按路径组件判断，`/x` 不是 `/xy` 的祖先），
  否则该候选被拒绝。最多收集 16 个候选；每个候选先要求 `<base>/cgroup.controllers` 与
  `<base>/cgroup.procs` 可读，再实际尝试 `mkdir` 私有子目录，失败就继续下一个候选。只有 `0::`
  自报 unified 层级时才探测 v2，不会拿 v1 self path 伪造 v2 capability。mountinfo 超容量、字段
  超长、截断或非法转义都置 incomplete 标志，`nx_cgroup_detect()` 返回 `ERROR` 且不探测 v2。
  非默认 mountpoint、mount root、容器 namespace 路径与不匹配 root 都有独立测试；无 `cgroup2` 或
  字段非法时不启用 v2 containment。自动 containment 仍只支持 v2；v1/hybrid 没有自动 backend，本仓库也没有资源控制器实现。
- **dinit 式 `RunInCgroup=` 有限放置（v1/v2 均可）**：显式设置后，`spawn_internal()` 不再创建自动 v2 containment，而是在 exec 前把 shell 自身 PID 写入目标目录的 `cgroup.procs`。目标目录必须已存在；本仓库不创建、不删除、不读 `cgroup.events`、不通过 `cgroup.kill` 终止子树，也不把它登记为 containment。路径不再硬编码 `/sys/fs/cgroup`，而是经 `nx_cgroup_detect()` 的共享 mountinfo/mount-root 映射：绝对路径是 cgroup membership path（v1 第一段可用 controller 集合、mountpoint 基名或 controller 别名，hybrid 下只要第一段命中 `/proc/self/cgroup` 的 v1 controller 命名空间（含可见或不可见 v1 mount）就只按 v1 解析，mount root 不匹配或没有可映射 v1 mount 时直接失败、绝不回落到同形 v2 路径）；相对路径先拼到 manager 自身 cgroup，再只使用该 hierarchy 已关联的 v1 mount（不使用同一 namespace 中无关 mount 兜底）。映射到多个 mount、mount root 外路径、incomplete discovery 都显式失败，不猜候选。相对路径仅在 `/proc/self/cgroup` 只有单一 hierarchy 时允许。配置解析和运行时都拒绝空组件、`.`、`..`、尾随 `/` 和控制字符；逐组件 `openat(O_NOFOLLOW|O_DIRECTORY)`，`cgroup.procs` 也用 `O_NOFOLLOW`。写入失败会让 spawn 失败，不会回退为自动 v2 或 `/proc`。这提供 v1 单 hierarchy 的 dinit 式放置能力，但不是 v1 containment backend。
- **无 cgroup fallback 的契约**：只有在 backend 尚未建立时（cgroup2 挂载不可解析/不可写、所有
  候选目录创建失败，或 containment 的 `cgroup.procs`/`cgroup.events` 从未可读），管理器才退回
  `/proc` 双扫描。一旦 containment 已成功建立，随后 `cgroup.events`/`cgroup.procs` 不可读就是
  fail-closed `UNKNOWN`：不会回退 `/proc` 猜测空组，也不会释放组长锚点、槽位或 fd。该路径与 cgroup 路径一样只承诺 cooperative-service best-effort，明确不防并发 fork，也不宣称 race-safe；`EMPTY_BEST_EFFORT` 会让 manager 在停止原因里写 `best-effort group quiescence; cooperative containment`。只要出现成员或未读完条目就是 `UNKNOWN`，不会释放组长锚点、生命周期所有权、槽位或连接 fd。需要更强保证的部署必须先提供服务凭据隔离（例如服务使用不同 UID，且不可写祖先/兄弟 cgroup），本仓库当前没有实现该前置条件。
- `nx_proc_reap()` 对 `waitpid()` 的 `EINTR` 重试；只有返回 `pid` 才标记“本管理器成功回收”，只有 `ECHILD` 才标记身份被外部收走；其它错误不伪装成成功回收。`nx_mgr_handle_exit()`、Service stop 与 Instance shutdown 都检查 `reaped` 和残留 `containment`：非 `ECHILD` 的 `waitpid` 失败会保留 `has_proc`、containment 和资源，并记录 `reap failed; retaining supervision`；`rmdir`/子树清理失败会保留同一 ownership，记录 `containment cleanup failed; retaining supervision`，下一次 poll 重试。
- PID fallback（进程组尚未建立时直接信号组长）只在 `active && !exited` 的已跟踪、未回收组长上使用；组长退出但尚未 reap 时仍由原 zombie 钉住 PGID，不需要也不允许回退到数字 PID。
- 崩溃检测不依赖全局 `SIGCHLD`；退出码 / 信号由 `waitid` 的 `siginfo_t` 记录，`waitpid` 只在确认组消失后执行。
- `ExecReload=` 走与 `ExecStop` 相同的进程组/containment 监督，但只作为运行中辅助进程：
  服务保持 `RUNNING`、原 PID 不变，`nx_manager_phase()` 返回 `reloading`；helper 超时先 SIGKILL，
  失败只记录原因并回到 `active`，不会因 reload 失败把主服务置为 `FAILED`。停止服务会先中止
  reload helper；若 helper 或 containment 清理未确认，stop 返回 `NX_ERR_IO` 并保持
  `STOPPING`，不会在 `reload_active` 仍为真时结算成 `STOPPED`。reload helper 必须同时满足
  `reaped` 与 containment 已清空才算释放监督；abort 路径也遵守同一条件。
  CLI 没有连接运行中 Manager 的控制通道，`nx-manager ... reload` 明确返回不可用；
  `nx_manager_reload()` 只在拥有该 Manager 的进程内调用。
- `ExecStop=` 的 spawn 失败不再被当成“已执行”：记录 `ExecStop spawn failed; continuing without
  cleanup`，继续 SIGTERM/进程组监督，但把本次 stop 标记为降级，最终进入 `FAILED` 而不是伪报
  `STOPPED`。正常路径先按自然退出等待，只有到达 `TimeoutStopSec` 才 SIGKILL helper，并在额外清理窗口内
  继续 poll/reap。helper 的 `nx_proc` 记录属于 Service，不再放在 `run_exec_stop()` 栈上；窗口到期
  仍未 reaped 或 containment 未清时返回 `NX_ERR_IO` 并保留 PID/进程组/containment，后续
  `nx_manager_poll()` 继续推进。恢复路径是增量 step：每个 poll 只做一次非阻塞 poll/reap、检查
  deadline 或发一次 SIGKILL，不在全局 poll 内等待；清理完成后对原服务发 SIGTERM 并交给同一条
  异步停止/超时 SIGKILL/退出确认路径。
  step 只在确有进展时向 Manager 返回“已变化”（发 SIGKILL、reap 后清理完成），helper 仍存活且
  deadline 未到时返回“无变化”，`nx_manager_poll()` 因此正常按 timeout 睡眠，不会在 ExecStop
  等待期间忙转。SIGKILL 发送失败时不设置 `exec_stop_kill_sent`，保留待重试状态并记录
  `ExecStop SIGKILL failed; will retry`，后续 poll 重新尝试；只有确认 helper 退出并完成
  reap/containment 清理后才释放监督并进入原服务异步停止。清理失败路径的测试在无可用
  cgroup 的环境明确返回 `SKIP`（CTest `SKIP_RETURN_CODE 77`），不把未执行分支计为 PASS；
  该用例单独成 test target，不遮蔽其他 ExecStop 用例的正常通过结果。cleanup hook 与
  其 context 由同一把 `atomic_flag` 保护后成对读取，避免并发 setter 下 hook/context 配对
  不一致；该 setter 仍只存在于私有测试接口。
- 长驻服务与 connection handler 共用同一个重启策略判断（`Restart=no|on-failure|always`）和
  `StartLimitBurst/StartLimitIntervalSec` 额度计算；实例不再使用独立的硬编码次数/窗口。
- 两者也共用同一个停止执行器 `nx_mgr_stop_process()`：SIGTERM、按 `TimeoutStopSec` 等待、
  组长退出后继续监督进程组、超时 SIGKILL 进程组的规则完全一致。长驻服务额外执行 `ExecStop=`。
- 停止结果明确区分 `NO_PROCESS`、`EXITED`、`STILL_ALIVE`。只有 `NO_PROCESS` / `EXITED` 才能
  迁移到 `STOPPED`；SIGKILL 后仍未确认退出时，超过 `TimeoutStopSec + 3s` 会把生命周期收敛为
  `FAILED`（原因 `stop did not quiesce; process unkillable`），保留 `has_proc`、PID/PGID 和
  Instance 的连接 fd/槽位，并向调用方返回 `NX_ERR_IO`。进程若随后被内核释放，仍由正常 poll 回收，
  不再永久卡在 `STOPPING`。已置 `fail_after_stop` 的停止最终退出时直接按 `FAILED` 结算，
  不会进入 `Restart=` 策略。
- **异步 poll 使用同一确认规则**：`nx_manager_poll()` 发现组长退出后，若进程组仍存活，只发送一次
  SIGKILL，把长驻服务标为 `FAILED`（原因 `leader exited, group still alive`），保留 PID/PGID 和
  `has_proc`；Handler 保持槽位与连接 fd。后续 poll 在进程组真正消失后才结算退出码、执行重启策略或
  关闭 Instance。异步路径和同步 stop 都不把“已发 SIGKILL”当作退出证明；确认退出前
  `nx_manager_start()` 也拒绝为同一 Unit 创建新进程，避免旧组被覆盖后失去监督。
- SIGKILL 只有在 `nx_proc_signal()` 成功后才会标记为已发送；权限或其它投递失败会保留
  `has_proc`、PID/PGID 与槽位，记录 `SIGKILL failed`，按每次 stop 最多 3 次重试；耗尽后停止
  重复投递并记录 `retry budget exhausted`，由 shutdown/状态查询暴露卡住的组。
- 子进程继承管理器的 stdout/stderr；P0 不做日志收集或重定向（P1）。

## 5. 依赖与并行启动

加载完成后，`nx_service_graph_build()` 从 Unit 表建立一次持久拓扑（节点、Requires/Wants 邻接、
反向 dependents）。`nx_manager_start()`/`start_all()`/自动重启都通过
`nx_service_graph_plan()` 查询这张图，不再每次请求都复制整张 Unit 表。
`nx_dependency_plan_from_index` 仍是索引版入口，用于把 transient instance 单元追加在已加载
单元之后，又不被同名模板干扰。闭包和层级规则不变：

1. `Requires` 递归加入闭包，缺失 Unit 直接报错；`Wants` 存在则加入，缺失跳过。
2. 建边：`Requires/Wants` 的提供者 → 使用者；`After` 指向的服务 → 当前服务；`Before` 反向。
3. DFS 检测环，诊断输出完整环路径（`a -> b -> a`）。
4. 检查闭包内 `Conflicts`；启动前还会停止仍持有资源的冲突服务。停止必须真正到达
   `STOPPED`（进程、containment、ExecStop/ExecReload 辅助进程全部回收）才允许继续；
   `RUNNING`、`STARTING`、`STOPPING`、以及仍持有进程或待重启的 `FAILED` 都算“占用中”，
   不能当作“未运行”跳过。停止失败时 `nx_manager_start()` /
   `nx_manager_start_all()` / 自动重启 / 依赖闭包路径一律 fail closed，不会先拉起新服务。
5. Kahn 拓扑排序得到**层级**：同一层没有排序约束，管理器在同一轮并行 spawn。

失败传播：

- 启动阶段，强依赖未处于运行态时，依赖者直接 `FAILED`，不会先 spawn 再假装成功。
- 运行阶段，强依赖异常退出且不再重启时，正在运行的依赖者进入 `STOPPING`，退出后标记 `FAILED`（原因 `required service failed`），并继续向更上层传播。
- 自动重启同样重新构建依赖闭包、执行 `Conflicts=` 并经过 `nx_mgr_required_dep_unavailable()`；不再直接调用 `nx_mgr_start_unit()` 绕过调度。
- **依赖自身的重启调度优先**：若必需依赖处于 `FAILED + restart_pending`，依赖者的到期自动重启不提前拉起它，而是保持自己的 `restart_pending`，原因记为 `restart waiting for required service '<name>'`，每隔 500ms 重新评估。依赖按自己的 `RestartSec`/budget 恢复为 `RUNNING` 后，依赖者才真正执行重启计划；这不会丢弃或重复消耗依赖的 deadline/额度，也不会留下二次重启。
- 依赖等待期间若依赖耗尽 budget 或进入终态失败，失败传播会取消依赖者的 `restart_pending` 并继续向上传播；若依赖被显式停止，普通 `nx_manager_stop()` 的依赖者停止路径同样会取消等待。`Wants=` 不参与等待与传播。
- 依赖失败时，`FAILED + restart_pending` 的依赖者会取消挂起的重启（原因 `restart canceled: required service failed`），并继续向它的依赖者传播。
- `Wants` 失败不阻塞依赖者启动，也不触发传播。

`After/Before` 只对同一次启动计划内的服务生效；未加入闭包的服务不产生排序边。

**共享依赖 lease/release：**

- 直接通过 CLI、IPC、Socket 或 Timer 启动的 Unit 标记 `explicit_active=true`，这是调用方持有的
  lease；只有自动依赖闭包带进来的 Unit 才是 `explicit_active=false`。
- 停止一个 Unit 后，调度器只释放它自己的 `Requires/Wants` 依赖。一个依赖仍被任一
  `STARTING/RUNNING` Unit 强依赖、仍被任一活动 `Accept=yes` 实例租用，或仍有显式 lease 时
  不会被停止。
- 两个服务 A、B 都 `Requires=shared` 时，停止 A 不会停止 `shared`；停止 B 后
  `shared` 没有活跃强依赖且没有显式 lease，才会被释放。显式启动过 `shared` 时，它是调用方的
  lease，A/B 都停止后 `shared` 仍保持运行。
- 释放沿 `Requires/Wants` 递归进行，但使用 visited 集防止环；仍在活跃强依赖中的中间节点会截断
  该条释放链。`Wants=` 是弱激活提示，不阻止释放，也不参与失败传播。
- 释放失败不会伪报成功：被释放依赖进入 `STOPPING` 但未确认退出时保持监督，`release_pending`
  保留；不会覆盖或删除旧 PID/PGID/containment。释放责任保存在 Manager 级 `release_pending`
  标记，而不是即将清空的实例 lease 数组。即使并行分支中某个停止失败，其他已经无 owner 的
  `RUNNING` 分支也会由后续 poll 主动停止；失败节点按 500ms 退避重试，不会忙转或丢责任。
  目标自身的 stop job 失败后，即使停在 `STOPPING` 也保留 `release_pending`：只有被活动 job
  覆盖时才让位，否则会重新入队 stop；依赖先失败时仍只重试失败依赖，不越序停目标。
- 每个 `STARTING/RUNNING` Unit 的 stdout/stderr 由 `nx_output_drain()` 按行采集；实例退出
  关闭输出读端前执行 `nx_output_flush()`，持续非阻塞读取到 EOF/EAGAIN，而不是只排空一个
  64 KiB poll 预算，因此退出瞬间积压的尾部日志不会随槽位关闭而丢失。
- 反向停止强依赖时同样 fail closed：任一 `Requires` 依赖方未达到 `STOPPED` 且释放全部资源，
  `nx_manager_stop()` 返回错误并保持被依赖目标运行；不允许出现“依赖服务已停、依赖方仍受监督”
  的顺序。嵌套链按 C→A→B 从最深依赖方开始，失败即截断后续停止。

## 6. API

```c
nx_manager mgr;
nx_unit_diag diag;
nx_manager_init(&mgr);
nx_manager_load_dir(&mgr, "/etc/nexora", &diag);

nx_manager_start(&mgr, "web");        /* 入队并驱动到完成；含依赖闭包 */
nx_manager_start_async(&mgr, "web", NX_ACTIVATION_EXPLICIT); /* 只入队 */
nx_manager_state(&mgr, "web");
nx_manager_poll(&mgr, 100);           /* 推进 job、退出、超时、重启定时器 */
nx_manager_stop(&mgr, "web");         /* 入队并驱动到完成；先停 Requires 它的服务 */
nx_manager_stop_async(&mgr, "web");   /* 只入队，STOPPING 由 poll 推进 */
nx_manager_job_count(&mgr);
nx_manager_restart(&mgr, "web");
nx_manager_shutdown(&mgr);
```

`nx_manager_start` 只在目标最终处于 `running` 时返回 `NX_OK`；循环依赖返回 `NX_ERR_CYCLE`，冲突返回 `NX_ERR_CONFLICT`，缺失强依赖返回 `NX_ERR_NOT_FOUND`，启动失败返回 `NX_ERR_IO`（超时原因保留在 `last_error` / 服务 `reason` 中）。诊断文本在 `nx_manager_error_message()`。

`nx_manager_stop` / `nx_manager_shutdown` 只有在进程（及进程组）确认退出后才报告成功。若
`TimeoutStopSec` 到期、SIGKILL 后仍无法确认退出，返回 `NX_ERR_IO`；超过额外 3 秒宽限后服务收敛为
`FAILED` 并保留进程/containment，而不是永久保持 `STOPPING`，
handler 保持 active 槽位和连接 fd，不做“伪停止”。

CLI（前台监督，收到 SIGINT/SIGTERM 后停止全部服务）：

```bash
./build/tools/nx-manager /path/to/units list
./build/tools/nx-manager /path/to/units plan web
./build/tools/nx-manager /path/to/units start web
./build/tools/nx-manager /path/to/units run
```

## 7. Socket Activation（P1）

Socket 单元只负责“先监听、后触发”，不拥有服务进程。监听事件到达后，activation 生成一个
`nx_activation_packet`，`nx-activate` 只调用 `nx_manager_start_activation()`；service 与每连接
handler 仍是同一个 packet 的两种生命周期类别，fd 交付则由同一个 `nx_fd_plan` 解析。不存在绕过
状态机的第二条启动路径。

### 支持的 `.socket` 子集

```ini
[Unit]
Description=Example socket

[Socket]
ListenStream=127.0.0.1:8080
ListenDatagram=127.0.0.1:8080
Backlog=128
SocketMode=0660
Service=web
Accept=no
# 同一个 unit 也可以同时包含 fdholder 早期 bind endpoint
# FdHolder=/run/nexora/fdholder
# FdHolderId=web
# Accept=yes 时每个 handler 的独立日志目录
# LogDirectory=/var/log/nexora/connections
```

- `[Unit]` 支持 `Description`、`Requires`、`Wants`、`After`、`Before`、`Conflicts`；依赖随
  prepared `.socket` 节点进入 Manager 依赖图。
- `ListenStream`：TCP（IPv4/IPv6）或 Unix stream；`ListenDatagram`：UDP（IPv4/IPv6）或 Unix datagram。
- IPv4 地址形式：`host:port`、`*:port`、裸端口（`INADDR_ANY`）、`localhost:port`；IPv6 必须写成
  `[address]:port`（例如 `[::1]:0`、`[::]:8080`），裸 `::1:80` 会被拒绝并提示需要方括号。
- Unix 绝对路径用于 stream/datagram；端口 `0` 由内核分配，测试可用
  `nx_activation_bound_port()` 读取。
- 每条 Listen 指令最多 4 个地址；一个 Socket Unit 最多 8 个 endpoint，运行时监听器总数最多 16。
- **FdHolder Lease 契约**：Lease 只保证 Holder 进程运行期间的交付一致性；ACK 丢失、客户端在
  确认前崩溃、连接断开或 lease 超时都会让条目回滚为可见。`leased/lease_token/lease_ms/lease_seq`
  只保存在内存，不承诺 Holder 崩溃后的跨进程恢复；需要跨重启事务语义时必须另设持久化协议，
  不能把当前 lease 当成磁盘事务日志。
- **统一 endpoint 模型**：一个 `.socket` unit 持有一组 endpoint，每个 endpoint 由
  `source`（`bind` 或 `fdholder`）、`kind`（stream、datagram 或 any）和定位信息组成。
  `ListenStream/ListenDatagram` 产生 `bind` endpoint，`FdHolder/FdHolderId` 在解析末尾产生一个
  `fdholder` endpoint；`nx_activation_import_fd()` 导入的 fd 在运行时产生 `imported` endpoint。
  来源只决定 fd 从哪里取得；取得后统一经过 `nx_socket_attach()` 完成类型校验、`FD_CLOEXEC`、
  `Accept=yes` 非阻塞、监听状态检查与地址信息记录，后续 readiness、accept、fd 交付、连接上限、
  每连接日志和关闭清理走同一条路径。
- `Backlog` 默认 128；`SocketMode` 默认 0660，仅对 Unix socket 生效。
- `Service` 默认取 socket 文件名；一个 socket unit 只能关联一个 service。
- `Accept=no`（默认）把监听 fd 交给长驻 service；`Accept=yes` 每个连接启动一个受管 handler。
- `Handoff=systemd|s6` 指定 packet 的 fd 布局，只影响 `nx_fd_plan` 生成，不是另一条执行路径：
  systemd 布局把 connected socket 放到 fd 3 并设置 `LISTEN_FDS=1`、`LISTEN_FDNAMES`；s6 布局把
  connected socket 放到 **fd 0（stdin）**，并清除 `LISTEN_FDS/LISTEN_FDNAMES`，对应
  `s6-ipcserver`/`s6-tcpserver` 的连接程序约定。`Accept=no` 的 listener 集合固定使用 fd 3 起的
  systemd 布局。
- `MaxConnections` 默认 8，范围 1..8；这是每个 socket unit 的并发 handler 上限，也是 manager
  的硬上限。
- `FileDescriptorName` 默认取 socket unit 名；用于 `LISTEN_FDNAMES`。s6 布局不导出该变量。
- socket 选项：`ReusePort=yes`（`SO_REUSEPORT`）、`KeepAlive=yes`（`SO_KEEPALIVE`）、
  `NoDelay=yes`（TCP `TCP_NODELAY`）、`FreeBind=yes`（`IP_FREEBIND`，允许 bind 非本机地址）、
  `Broadcast=yes`（仅 datagram，`SO_BROADCAST`）、`BindIPv6Only=both|ipv6-only`
  （默认 `both`，映射到 `IPV6_V6ONLY`）。
- `FdHolder` + `FdHolderId` 是早期 bind 模型的 endpoint 来源：从 s6 fdholder 取回一个已经
  bind/listen 的 fd，而不是在本地新建 listener；两个字段必须成对出现。它不再与本地 Listen 互斥，
  同一 unit 可以同时有本地 bind endpoint 与 fdholder endpoint，二者按配置顺序进入同一个运行时
  listener 列表（本地 endpoint 在前，fdholder endpoint 在末尾），因此 fd 交付顺序是确定的。
- `LogDirectory` 必须是已存在的绝对路径；设置后每个 `Accept=yes` handler 的 stdout/stderr 追加到
  `<LogDirectory>/<instance>.log`，文件模式 0640；目录不可写会导致 handler 启动失败。无论是否设置
  `LogDirectory`，handler 输出同时按行进入 manager 的结构化 sink（若已启用）。未启用 sink 且未设置
  `LogDirectory` 时继承 manager 的 stdout/stderr。
- `Broadcast` 与 datagram-only 组合、`Handoff` 与 `Accept=no` 组合、`Accept=yes` 搭配任何
  datagram endpoint 都会在解析阶段报错；`FdHolder` endpoint 的 `kind` 在 attach 时才由实际 fd
  解析，若与 `Accept=yes` 冲突会在准备阶段失败并回滚全部已创建 listener，不做静默忽略。

### 同一个 packet 上的两种 fd 布局

systemd 与 s6 对“每连接程序”的 fd 约定不同，但两者只是同一个 packet 的 `layout` 字段。activation
产出 packet，`nx_fd_plan_from_packet()` 把它解析成 source fd -> child target fd 的绑定表；manager
和 process 层都不再按来源分支：

| 来源 | 连接程序收到的 fd | 环境变量 |
| --- | --- | --- |
| systemd `Accept=yes` | connected socket 在 fd 3 | `LISTEN_FDS=1`、`LISTEN_FDNAMES=<FileDescriptorName>` |
| s6 `s6-ipcserver` / `s6-tcpserver` | connected socket 在 fd 0 | 不设置 `LISTEN_FDS`/`LISTEN_FDNAMES` |

### s6 fdholder 与早期 bind 进程模型

实现了一个 **s6-fdholder 线协议子集**，可跨进程 store/retrieve/list/delete 监听 fd：

- Unix socket 上使用 s6 的 `unixmessage` 帧：6 字节头（4 字节 payload 长度、2 字节 fd 数，
  big endian）+ payload；fd 通过 `SCM_RIGHTS` 传递。
- 命令字节与 payload 布局与 `s6-fdholderd` 对齐：`S` + 12 字节 tain deadline + idlen + id + NUL；
  deadline 解码会拒绝超过 24h 的未来 TTL，避免 wall clock 回拨把 lease 无限延长；
  `SETDUMP` 握手后若后续帧截断/损坏，会补一个 `EIO` 回复而不是静默断开
  （store）、`R` + delete 标志 + idlen + id + NUL（retrieve）、`D` + idlen + id + NUL（delete）、
  `L`（list）、`?`（getdump）、`!` + 4 字节总数（setdump 开始）、`.` + 多条目（setdump data）。
- `S` 在单帧内可携带多个 fd 和对应条目（最多 16），这是本实现的扩展；原生 `s6-fdholderd`
  的 store 只接受恰好 1 个 fd。单 fd 时两者互通。
- 发送方对 6 字节头和 payload 都循环处理短写/EINTR，`SCM_RIGHTS` 只在首个成功数据段携带一次；
  接收方先登记内核已安装的 fd，再补齐半截头或 payload，任何失败出口都关闭已收 fd。头内 fd 数量
  必须与实际收到数量一致，`MSG_CTRUNC`/超限/不符都会 fail-closed。`SCM_RIGHTS` 的 `cmsg_len`
  必须至少容纳 `cmsghdr` 本体；空控制消息不能冒充携带 fd 的帧，超出一个 fd 的尾随描述符会被
  关闭而不是静默截断。
- fdholder entry id 上限为 95 字节（不含结尾 NUL）。写入 helper 自己校验长度、嵌入 NUL 和
  越界读取，并按显式长度复制；不会把超长或未终止的标识符静默截断成另一个 ID。
- Socket 导入路径对 stream fd 强制 `SO_ACCEPTCONN`，非 listener 返回
  `NX_ERR_INVALID_ARGUMENT` 并关闭传入 fd；已关闭的 listener 由 poll 报告 `POLLNVAL`，
  activation 返回 `NX_ERR_IO` 而不是忽略。CLOEXEC 或 `Accept=yes` 的非阻塞设置失败时
  attach 返回 `NX_ERR_IO`，导入入口关闭 fd 且不增加 `socket_count`。测试通过私有的
  `nx_socket_set_flag_hook()` 在 CLOEXEC / NONBLOCK helper 层注入失败，验证 fd 所有权
  回滚；没有分别注入 `F_GETFD`、`F_SETFD`、`F_GETFL`、`F_SETFL` 四个系统调用。该 hook
  只在 `src/activation/socket-internal.h` 中声明，不属于公开 activation API，且以 C11
  atomic 存取；生产调用者无法关闭 CLOEXEC/非阻塞不变量。
- pathname 安全性依赖可信父目录：打开时用 `open(O_NOFOLLOW)` 打开父目录并 `fstat` 验证
  真实目录、owner 为当前 euid、group/other 不可写；不满足直接 `NX_ERR_PERMISSION`。basename
  单独保存在 Holder 对象中，cleanup 阶段不再从原始路径反推（裸相对路径 `holder.sock` 因此也能
  正确清理）。所有身份核对与 unlink 都使用同一 dirfd + basename（`fstatat` / `unlinkat`）。
- Linux 没有 `bindat()` / “inode 仍匹配才 unlink”的原子操作：bind 与 stale 探活通过
  `/proc/self/fd/<dirfd>/<basename>` 进行；该拼接路径按 `snprintf()` 返回值检查是否超出
  `sun_path`（截断会被拒绝，绝不 bind 到缩短的 basename），使创建/探测绑定到打开时验证过的目录对象，祖先
  目录被重命名也不会把 socket 创建到别的目录；unlink 仍依赖目录写权限边界，dev/ino 复核是
  一致性检查。运行环境需要挂载 `/proc`。bind 后若目录项已不是 socket，关闭 listener 并失败。
- pathname 所有权按 inode 绑定：`bind()` 成功后立即记录 socket 节点的 `dev/ino`，正常 close
  只在路径仍指向该 inode 时 unlink；启动时清理 stale socket 会在探测“已死”后重新 `lstat`
  核对同一 inode 才 unlink，若 `bind()` 输掉竞争（`EADDRINUSE`）只允许对新的死 socket 再试一次。
  路径在 bind 之后被替换为普通文件或别的 socket 时，close 不会删除替换对象。
- consume retrieve 的可靠交付：`R` 的 delete 标志为 2 时启用确认模式——holder 发送 FD 时附带
  4 字节 lease token，条目进入 60 秒 lease，期间对 list/getdump/其它 retrieve 都不可见，也不可
  delete/store 覆盖；客户端 `recvmsg` 拿到 FD 后发送 `A` + token，holder 收到 ACK 才关闭本地副本
  并删除条目。ACK 丢失或客户端在确认前崩溃时 lease 到期自动回滚为可见条目，FD 不会丢失
  （代价是可能重复交付，语义为 at-least-once）。客户端已通过 `recvmsg` 取得 FD 后，即使 ACK
  响应帧丢失也不会关闭该 FD：Holder 可能已提交 token，返回失败会同时丢失两端唯一的 FD；此时
  客户端仍把 FD 交给调用者。delete 标志 0/1 保持 s6 原生语义，即 consume
  的点是“帧已排入对端 socket 队列”，不等于对端已经 `recvmsg`；该窗口写在这里而不是承诺可靠交付。
- 每个 accepted client 使用单调时钟绝对 deadline（2 秒）覆盖整帧读取和响应写入：读/写都先
  `poll()` 再以 `MSG_DONTWAIT` 收发，逐字节 trickle 或对端不读大响应都不能刷新预算；
  写路径的 deadline 由 socketpair + 小接收缓冲 + 8 MiB payload 的背压测试覆盖，无 deadline
  的内部客户端仍保持阻塞语义；
  已存在路径会先 `connect()` 探活，活动 daemon 返回 `NX_ERR_CONFLICT` 且不 unlink 原 socket。
- `nx-fdholder serve PATH [-i DIR | -x FILE]` 是 daemon；`--rules PATH` 为兼容别名，按路径类型自动识别；`store/retrieve/list/delete/bind/getdump/
  setdump/store-many/transferdump` 是客户端命令。`transferdump` 用 getdump + setdump 把整个
  状态迁移到另一个 daemon。
  `nx-fdholder bind PATH ID unix:/tmp/app.sock` 在独立进程中完成 bind/listen，把 fd 存入
  fdholder 后退出；activation 稍后通过 `.socket` 的 `FdHolder/FdHolderId` 取回同一个 listener，
  这就是早期 bind 的独立进程模型。
- `nx_fdholder_store()` 直接接受任意已有的 **listening socket** fd（stream/dgram、Unix/INET），
  不要求它来自 `.socket` 配置；`nx_activation_import_fd()` 可把这样的 fd 直接交给 activation。
- getdump 返回 9 字节计数头（chunk 数 + fd 总数）再跟数据帧；setdump 先协商总数，再按
  `.` 数据帧接收，允许多帧直到 `EAGAIN` 归零。受存储上限约束，单次 dump 最多 16 个 fd。
- `-i DIR` 使用文件系统 rules 目录，`-x FILE` 使用 s6 access-rules CDB 文件；两者都按
  `uid/self`、`uid/<uid>`、`gid/self`、`gid/<gid>`、`uid/default` 顺序匹配。
- 文件系统形态用 `allow`/`deny` 文件决定连接，`env/S6_FDHOLDER_STORE_REGEX`、
  `RETRIEVE_REGEX` 用 POSIX ERE 限制 id，`env/S6_FDHOLDER_LIST/GETDUMP/SETDUMP` 控制批量操作。
- CDB 形态使用同一套 key（`uid/...`、`gid/...`），记录值以 `D` 表示 deny，以 `A` 携带
  s6 的 `uint16 envlen + NUL 分隔 env + uint16 execlen + exec` 载荷；`envlen` 中的
  `S6_FDHOLDER_*` 变量映射到与目录形态相同的 rights。CDB 文件按原始 s6 CDB 格式读取，
  包括 2048 字节哈希表头、记录和线性探测槽位；转换可直接使用
  `s6-accessrules-cdb-from-fs`。
- 客户端身份来自 `SO_PEERCRED`，因此校验不依赖 Unix socket 文件权限。未启用 rules 时保持
  本地 socket 权限模型；启用后默认拒绝，连 root 也需要显式 `allow`。
- rules 在每次客户端连接时读取，CDB 文件替换后新连接立即生效，不需要额外信号。

`Accept=yes` 的 handler 是 **manager-owned template instance**：

- base unit `foo@.service` 通过 `Service=foo@` 关联；每次连接生成
  `foo@<seq>.service`（内部序号），把 `%i` / `%I` 替换为实例 id 后再启动。
- 每个实例有独立的 `nx_lifecycle` 状态、退出码、信号、启动时间、重启计数，可用
  `nx_manager_instance_state()` / `nx_manager_instance_name()` 查询；实例重启等待期同样保持
  `FAILED` 并置 `restart_pending`，与长驻服务使用同一套迁移规则。
- 实例启动前，把实例单元作为计划目标，与已加载服务一起构建**同一个依赖闭包和拓扑层级**，
  再由统一计划执行器启动各层依赖；`Requires` 失败即拒绝连接，`Wants` 尽力而为。依赖进程仍由
  全局 manager 管理，不复制每实例独立的进程状态；但每个实例持有本次闭包的 **transient lease**
  记录，按依赖表索引计数，不靠重新扫描 `Requires=` 名称猜引用。
- 多个并发 handler 共享同一依赖时按实例 lease 计数：第一个退出只释放自己的引用，依赖继续
  运行；最后一个释放且没有显式/其它强依赖时才停止。实例显式启动过的依赖由调用方 lease
  保护，handler 全部退出也不会停。
- 依赖闭包部分失败、handler 日志打开或 spawn 失败、正常退出、`Restart=` 等待与
  `nx_manager_shutdown()` 都走同一 release 路径：实例槽关闭时恰好释放一次；重启等待期间
  租约持续持有，不会出现依赖无主。
- 释放按依赖拓扑的**反向顺序**执行：先释放依赖方、再检查其依赖项。依赖方以
  `release=true` 停止，停止成功后递归回收自己的 Requires 闭包；任一依赖方未完成停止与资源
  释放就截断释放链，保留 `release_pending`，避免越过未完成的上游顺序停止下游。
- 停止 handler 与停止长驻服务共用同一个进程组终止器，实例只保留连接 fd 与日志资源的所有权差异。
- 实例计划同样执行 `Conflicts=` 的“先停已运行冲突服务”；实例自身不进入长驻服务表。
- 模板的 `Restart=no|on-failure|always`、`RestartSec=` 与
  `StartLimitBurst/StartLimitIntervalSec`（默认 5 次 / 10 秒）作用于 handler：退出后 manager
  保留连接 fd 的副本，按统一策略和额度重启同一连接；达到启动限制或不再重启时关闭连接并释放实例槽。
- `LogDirectory` 设置后每个实例保留独立原始日志镜像，便于按连接排障；结构化 sink 记录同时带
  `module="instance"`、`unit="<instance>"`、`stream` 与 `pid`。日志只采集 stdout/stderr，不含
  fd 级审计或每连接网络元数据。

这不是完整 systemd unit 模板：没有持久化的实例 unit 文件、`systemctl` 级实例查询、
per-instance `ExecStartPre/Post`、实例级冲突解析或独立的依赖生命周期。

### 激活与 FD handoff

1. `nx_activation_prepare()` 按配置创建全部监听器；任一失败会关闭并回滚本次创建的全部 listener，
   不留下“半套监听”。`Accept=yes` 的 listener 设为非阻塞，避免 poll 与 accept 之间丢失连接时
   卡住。
2. `nx_activation_wait()` 用 `poll()` 等待可读事件。`Accept=no` 时**不 accept、不消费连接**，
   连接留在内核队列；`Accept=yes` 时只 accept **一个**连接，放入 packet 的 `fds[0]`，设置
   `kind=NX_ACTIVATION_CONNECTION`，并带上 `layout`、`max_handlers`。listener 保持 armed，下一次
   poll 继续接收新连接。
3. `Accept=no`：事件命中的 service 若关联多个 socket unit 或多个 Listen 地址，会复制该 service
   的**全部** listener fd 到一个 `kind=NX_ACTIVATION_SERVICE` 的 packet，并按本次加载的 listener
   顺序命名。`Accept=yes`：packet 只包含一个 connected socket，不会混入 listener。
4. `nx_manager_start_activation()` 是唯一公开入口：`kind=SERVICE` 走长驻服务生命周期，
   `kind=CONNECTION` 走受管 transient handler 生命周期。差异只在生命周期类别，fd 交付模型完全
   相同；依赖服务不会拿到目标 service 的 socket fd。长驻 service 已在运行时新 fd 会被关闭；
   `STOPPING` 或已有 pending fd 返回 `NX_ERR_CONFLICT`。参数类型是
   `nx_activation_packet *` 而不是 const：入口即转移 FD 所有权，拒绝路径也会 close 并清空
   `fd_count`，调用方不能传只读或静态 packet。
5. process 层只有一个 `nx_proc_spawn_plan()`：`nx_fd_plan_from_packet()` 先把所有 source fd
   `F_DUPFD` 到目标区间之外，再统一 `dup2()` 到 target。SERVICE 的 listener 依次到 `3..3+N-1`，
   导出 `LISTEN_FDS` 与冒号分隔的 `LISTEN_FDNAMES`；CONNECTION+SYSTEMD 到 fd 3，导出
   `LISTEN_FDS=1`；CONNECTION+S6 到 fd 0，不导出 `LISTEN_*`。
6. 监听 fd 始终留在 activation 模块；handler 退出、长驻 service 退出后 socket 继续监听，下一次
   事件再次触发，不重建监听器。

`nx_activation_wait()` 对 `Accept=no` 发出一次请求后会把该 service 的 listener 置为 disarmed，
避免“连接尚未被服务 accept、监听器持续可读”导致调用方忙循环。服务退出（或任何希望重新接纳激活
的时点）后调用 `nx_activation_rearm(act, service)`；`nx-activate` 会对 `stopped/failed` 的服务
自动执行。`Accept=yes` 不依赖 rearm：每次 poll 都可以继续接受连接。若只是等待超时且没有新的可读
事件，activation 也会自动重新 arm。

Runtime 把“等待重新 arm”的 service 存成一个集合，而不是单个全局标记：只有仍在 STARTING 或
仍有活动 job 的目标 listener 保持暂停，其他 service 的 listener 继续参与 `poll()`。因此一个
慢启动不会对无关 Socket 形成队头阻塞，也不会重复消费同一目标已排队的连接。

**不设置 `LISTEN_PID`**：普通 `ExecStart` 经 `/bin/sh -c` 执行，真正读取 fd 的可能是 shell 的子进程；`@` 直接 exec 也不设置，保持统一语义；
按 systemd 的 PID 校验会拒绝合法的 handoff。本实现的约定是“服务必须直接使用 fd 3 起的环境”，
需要 PID 级校验的客户端应自行比较而不是依赖 `LISTEN_PID`。

Unix socket 只删除本管理器成功 bind 的路径；bind 失败时不会误删用户已有文件。所有 listener 均带
`FD_CLOEXEC`，activation 侧复制出的 fd 也带 `FD_CLOEXEC`；connected socket 同样设置
`FD_CLOEXEC`，再交给 handler。

**连接上限与背压**：`Accept=no` 依赖 `Backlog` 和内核队列；`Accept=yes` 由 `MaxConnections`
限制并发 handler。`nx-activate` 在每轮 poll 前比较活跃 handler 数与上限，达到上限就调用
`nx_activation_set_backpressure(act, socket_name, true)`；此时该 listener 不参与 poll（fd 设为
-1），新连接继续留在内核队列，handler 退出后清除标记并恢复 accept。直接调用 API 的宿主也必须
执行同样的背压；若绕过背压仍把连接交给 `nx_manager_start_activation()`，manager 会以
`NX_ERR_CONFLICT` 拒绝并关闭 fd，作为防御性上限。manager 的硬上限是 8 个 transient handler。

### API

```c
nx_activation act;
nx_activation_init(&act);
nx_activation_load_dir(&act, "units", &diag);
nx_activation_prepare(&act);
nx_activation_wait(&act, 100, &req, &ready);   /* req 的 fd 所有权交给调用者 */
nx_manager_start_activation(&mgr, &req);       /* SERVICE 与 CONNECTION 同一入口 */
/* 服务退出后重新允许该 service 触发下一次激活 */
nx_activation_rearm(&act, req.service);
nx_activation_close(&act);

/* 任意已有 listening fd 的导入；成功后 activation 拥有 fd。 */
nx_activation_import_fd(&act, &holder_unit, listen_fd);
/* 或从 s6 fdholder 取回早期 bind 的 listener。 */
nx_activation_import_from_fdholder(&act, &holder_unit, "/run/nexora/fdholder", "web");
```

fdholder 客户端新增：

```c
nx_fdholder_open_rules(&holder, path, "rules");      /* 启用 access-rules */
nx_fdholder_store_many(path, ids, fds, count, ttl);  /* 单帧多 fd */
nx_fdholder_getdump(path, ids, fds, cap, &count);    /* 取回全量状态 */
nx_fdholder_setdump(path, ids, fds, count);          /* 批量写入，按 id 替换 */
```

`Accept=yes` 与 `Accept=no` 使用完全相同的调用；不再需要按 `req.connection` 分支：

```c
nx_manager_start_activation(&mgr, &req);
/* 无论成功失败，packet 内 fd 的所有权都已转给 manager；不要再 close(req.fds[0])。 */
printf("active handlers: %zu\n", nx_manager_instance_count_service(&mgr, "web"));
/* 达到上限时抑制该 listener 的 accept，handler 退出后恢复。 */
nx_activation_set_backpressure(&act, "web", true);
```

`nx-activate <unit-dir>` 是前台演示入口：加载 Unit、先监听、打印监听地址，事件到达后通过
Service Manager 启动服务或受管连接 handler，退出时关闭 listener 并停止全部服务与 handler。

## 8. Timer（P1）

Timer 只计算触发时刻并提交 `nx_manager_start()`，不创建、不监督、不停止服务进程；服务的状态迁移仍只由
Service Manager 生命周期引擎完成。`nx-timer` 提供前台演示入口。

### `.timer` 配置

```ini
[Unit]
Description=Nightly backup

[Timer]
OnBootSec=5min
OnStartupSec=30s
OnActiveSec=10s
OnUnitActiveSec=1h
OnUnitInactiveSec=5min
OnCalendar=Mon..Fri 02:30
OnCalendar=*-*-* 12:00:00 UTC
OnClockChange=yes
OnTimezoneChange=yes
RandomizedDelaySec=30s
FixedRandomDelay=yes
AccuracySec=1min
Persistent=yes
RemainAfterElapse=yes
Unit=backup.service
```

- 至少配置一个 `On*` 触发项；没有触发项的 Timer 报错。同一项可重复出现，每次追加一个独立
  trigger，最多 `NX_TIMER_TRIGGER_MAX=16` 个；`OnCalendar` 另受 `NX_TIMER_CALENDAR_MAX=8`
  限制。
- 相对时长支持整数 + `us/ms/s/sec/m/min/h/hr/d/w`；裸整数按秒解释，拒绝负数、小数和未知后缀。
- `OnBootSec` 基于 `CLOCK_BOOTTIME`；`OnStartupSec` / `OnActiveSec` 基于本次 Timer 启动；
  `OnUnitActiveSec` 以 manager 记录的服务进入 `running` 的真实单调时刻为基准，`OnUnitInactiveSec`
  同理使用进入 `stopped/failed` 的时刻；Timer 启动时若服务已经在目标状态，会按已经过去的时长
  计算，而不是从 Timer 启动重新计时。`OnUnitActiveSec` 只在服务状态迁移到 `running` 时布防一次，
  触发后不会因为服务仍在运行而反复重排，也不会被其它 trigger 重置。
- Manager 为每个服务保留最近 16 条带单调序号的状态迁移；每个 Timer 用自己的游标消费，同一条
  迁移不会被重复处理。服务在两次 poll 之间完成 `starting → running → stopped/failed` 时，
  `OnUnitActiveSec` 仍按真实 `running` 时刻布防，`OnUnitInactiveSec` 也按真实 inactive 时刻布防。
  只有观察到真实的 `running` 迁移后，后续 inactive 才会被视为“运行后退出”；`starting → failed`
  不会误布防 inactive。环形记录溢出时 Timer 回退到 manager 保存的最近 active/inactive 时刻，
  不静默假定没有变化。
- `OnClockChange=yes` 在 wall clock 与 monotonic clock 的偏差超过 2 秒时触发；
  `OnTimezoneChange=yes` 在本地 UTC offset 变化，或 `/etc/localtime` 目标/身份、`/etc/timezone`
  内容变化时触发；因此两个 offset 相同的时区切换也不会漏报。runtime 测试还通过注入
  offset 变化驱动真实的 timer poll，确认 `OnTimezoneChange` 会提交服务激活请求，而不只是
  helper 返回正确 offset。`nx_timer_timezone_identity_at()`
  接受显式路径，单测覆盖 `/etc/localtime` 的 symlink 形态（hash 链接目标，并 stat 跟随目标后的
  dev/ino/mtime/size，并 hash 文件内容；同一 inode/同尺寸且保留 mtime 的替换也会触发）
  与普通文件形态。identity 现在返回显式成功/失败：`/etc/localtime` 或 `/etc/timezone`
  缺失视为合法的 UTC 形态，但存在却无法 stat/读取时返回失败，不再把半截内容 hash 当正常
  身份；runtime 保留上一次有效 identity，失败轮不参与变更比较，避免错误触发。DST offset 按本地时间实时计算，`EST5EDT` 的夏季 -4h / 冬季 -5h 有
  行为测试，不做启动期缓存。
- Persistent 的日历游标是 timer-wide：一次 catch-up 后会重新评估该 timer 的全部 `OnCalendar`
  trigger，避免第二个 trigger 仍带着同一个 missed occurrence 在下一轮立即重复触发；多个 trigger
  的过期 occurrence 在一次 catch-up 窗口内合并。
- `RandomizedDelaySec` 给每次到期加 `[0, delay]` 的随机偏移；`FixedRandomDelay=yes` 改为按
  timer 名 hash 生成稳定的固定偏移，适合多台机器避免同时唤醒。解析阶段拒绝超过 10 年的
  随机延迟，运行时也对 `delay + 1` 做溢出保护；`UINT64_MAX` 不再导致除零。最终触发时间再按 `AccuracySec`
  向上对齐；`AccuracySec=0` 表示不合并。
- `Persistent=yes` 必须同时有 `OnCalendar`，且必须通过 `nx_timers_set_state_dir()` / `nx-timer`
  第二个参数提供可写状态目录；否则启动失败。
- `RemainAfterElapse` 记录“日历已经耗尽”的 runtime 标记；Timer 不拥有 unit 状态，因此不会像
  完整 systemd 那样把已耗尽的 timer unit 保持为 active。`WakeSystem=yes` 明确报 unsupported，
  不做假实现。

### OnCalendar 表达式

支持的简写：`minutely`、`hourly`、`daily`、`weekly`（周一 00:00）、`monthly`（每月 1 日
00:00）、`quarterly`、`semiannually`、`yearly` / `annually`。

通用形式为：

```text
[Mon[,Tue..]][ YYYY-MM-DD] HH:MM[:SS][ UTC]
```

- 星期前缀可选：`Mon`、`Mon..Fri`、`Mon,Wed,Fri`、`*`。
- 年/月/日字段支持 `*`、范围 `a..b`、列表 `a,b,c`、步长 `start..end/step` 或
  `start/step`；`last` / `~` 表示当月最后一天。日期必须真实存在，例如 `2023-02-30` 和
  `2023-02-29` 会被拒绝，`2024-02-29` 可接受。
- 时间字段为 `HH:MM[:SS]`，三个字段都可使用 `*`、范围、列表和步长，例如
  `*-*-* *:0/15:00`、`*-*-* 09..17:00:00`。
- 支持 `UTC` 后缀；其他命名时区（如 `Europe/Berlin`）当前明确报错。本地时间计算通过
  `localtime_r` / `mktime` 并做 DST 归一化校验；UTC 使用纯整数日历算法，不依赖进程时区。

### 持久化与触发

- 状态文件为 `<state-dir>/<timer-name>.stamp`，内容为最近一次 **已被管理器接受** 的
  calendar 触发的 Unix 秒。写入顺序为临时文件 → `fsync` → `rename` → 目录 `fsync`；
  成功写盘才代表游标提交，`rename` 成功本身只保证可见性，不等于断电级持久化。
- 启动时若 `OnCalendar` 在最后一次触发之后已经错过，Timer 立即到期并触发一次；若没有 stamp，
  不把历史日历当作错过。
- 每次 poll 只触发一个最早到期 trigger，并只调用 `nx_manager_start()`；Timer 不创建、不监督、
  不停止服务进程。`OnBootSec/OnStartupSec/OnActiveSec` 为一次性；`OnUnitActiveSec/
  OnUnitInactiveSec` 由下一次服务状态迁移重新计时；`OnCalendar` 触发后计算下一次未来时刻。
- 触发时即使服务已经 `running`，也仍会提交一次 `nx_manager_start()`（管理器幂等返回），但不会
  因此重置 `OnUnitActiveSec` 的布防时间；Timer
  事件不会伪造新的进程生命周期。
- 启动失败通过 `nx_timer_event.error` 和 `nx_timers_error()` 报告；依赖失败、配置错误不会被
  掩盖为成功。
- Persistent 游标采用两阶段提交：触发到期时只推进内存游标并记录 pending，只有当
  `nx_manager_start()` 返回成功后才发现并写 stamp。启动失败时磁盘游标保持不动，该 occurrence
  记为 pending，进程重启后会重新补发（at-least-once）；运行期间按 1 秒节流重试启动与写盘，
  不会把失败触发永久吞掉。
- state directory 是运行时前置条件而不是隐含假设：`nx_timers_start()` 用
  `open(O_NOFOLLOW)` + `fstat` 验证它是真实目录、owner 为当前 euid、且 group/other 不可写；
  符号链接、权限过宽或属主不符会拒绝启动。所有 stamp 读写都通过目录 FD 相对路径完成。
- 临时文件不再使用固定的 `<name>.stamp.tmp`：每次写入使用 `.<name>.<pid>.<seq>.tmp`、
  `O_CREAT|O_EXCL|O_NOFOLLOW`、0600，避免预置符号链接把写入重定向到受害者文件，也避免两个
  写入者互相覆盖。提交前还会 `fstatat(..., AT_SYMLINK_NOFOLLOW)` 检查目标 stamp 是普通文件且
  属主为本进程 euid；预置的 `.stamp` 符号链接会让提交失败而不是跟随。
- stamp 写失败（目录只读、磁盘满、`rename` 失败、`fsync` 失败）不会被当成“已消费”：
  运行时保持 `commit_pending` 并置 `persistence_degraded`，内存游标继续用于调度，磁盘游标
  落后，重试成功后自动恢复；`nx_timers_error()` 给出可观察原因。
- 语义边界：`nx_manager_start()` 返回成功表示启动请求已被接受，不代表服务最终 `RUNNING`
  （异步失败由 Manager 生命周期负责）。本实现按“目标服务已成功接受”作为提交点。

### API

```c
nx_activation act;
nx_activation_init(&act);
nx_activation_load_dir(&act, "units", &diag);
nx_activation_prepare(&act);
nx_activation_wait(&act, 100, &req, &ready);   /* req 的 fd 所有权交给调用者 */
nx_manager_start_activation(&mgr, &req);       /* SERVICE 与 CONNECTION 同一入口 */
/* 服务退出后重新允许该 service 触发下一次激活 */
nx_activation_rearm(&act, req.service);
nx_activation_close(&act);

/* 任意已有 listening fd 的导入；成功后 activation 拥有 fd。 */
nx_activation_import_fd(&act, &holder_unit, listen_fd);
/* 或从 s6 fdholder 取回早期 bind 的 listener。 */
nx_activation_import_from_fdholder(&act, &holder_unit, "/run/nexora/fdholder", "web");
```

fdholder 客户端新增：

```c
nx_fdholder_open_rules(&holder, path, "rules");      /* 启用 access-rules */
nx_fdholder_store_many(path, ids, fds, count, ttl);  /* 单帧多 fd */
nx_fdholder_getdump(path, ids, fds, cap, &count);    /* 取回全量状态 */
nx_fdholder_setdump(path, ids, fds, count);          /* 批量写入，按 id 替换 */
```

`Accept=yes` 与 `Accept=no` 使用完全相同的调用；不再需要按 `req.connection` 分支：

```c
nx_manager_start_activation(&mgr, &req);
/* 无论成功失败，packet 内 fd 的所有权都已转给 manager；不要再 close(req.fds[0])。 */
printf("active handlers: %zu\n", nx_manager_instance_count_service(&mgr, "web"));
/* 达到上限时抑制该 listener 的 accept，handler 退出后恢复。 */
nx_activation_set_backpressure(&act, "web", true);
```

`nx-activate <unit-dir>` 是前台演示入口：加载 Unit、先监听、打印监听地址，事件到达后通过
Service Manager 启动服务或受管连接 handler，退出时关闭 listener 并停止全部服务与 handler。

## 9. 测试覆盖

- `test_service_state`：合法/非法迁移、状态名。
- `test_cgroup_mount`：直接验证 environment 与 containment 共用的
  `nx_cgroup_discover_v2_bases()`：默认/非默认 mountpoint、mount root、`\040` 转义、多候选顺序、
  混合 v1 行只选 cgroup2，以及非法转义/无 cgroup2 时返回零候选。
- `test_process`：退出码、信号、进程组存活与非法参数；`test_process_cleanup` 另覆盖 spawn timeout 真实 abort 路径、`cgroup.kill` 失败后进程组 kill、进程组 `ESRCH`/`EPERM` 回退直接子 PID、两种 kill 都 EPERM 时 pending 重试、orphan 记录回收，以及 kill 成功但回收窗口耗尽时保留监督。
- `test_unit_config`：完整合法 Unit、未知指令拒绝、重复键、缺失 `ExecStart`、非 simple 类型、非法 section、目录加载错误定位；`EnvironmentFile` 注释/空行/重复 key/显式覆盖、可选缺失、非法行和 `WorkingDirectory=-` 解析；`RunInCgroup` 的空组件、`.`、`..`、尾随 `/` 和控制字符在解析期拒绝；`/` 作为显式 cgroup 根保留，是否唯一可映射由运行时 discovery 决定；`Environment` 的 KEY/VALUE、保留 `LISTEN_*`、大于 63 字节的变量名、PATH 的默认值/显式空值/禁止前向引用、`WorkingDirectory` 绝对路径和 `Umask` 八进制校验。
- `test_exec_context`（真实子进程）：在 exec 前注入 `FOO/BAR`、切换 `WorkingDirectory`、设置 `Umask=0027`，由子 shell 回读环境、`PWD` 和 `umask`；不存在的 cwd 和保留变量在 handshake 阶段失败且不产生 `RUNNING`；`WorkingDirectory=-` 的可缺失目录保持继承 cwd；显式空 `PATH` 原样到达子进程；父进程伪造的 `LISTEN_PID` 在有/无 activation fd 时都不会泄漏；NULL options 保持旧的纯继承行为。
- `test_exec_prefix`（真实子进程与 manager）：parser 覆盖普通命令、`:` 的 `$` 转义/单引号保留、`@` 自定义 argv[0]、拒绝相对路径/缺少 argv0/元字符、`+`/`!`/`!!` 冲突；直接 spawn 验证 argv0 落盘、`:` 不展开环境变量、`+`/`!!` 可执行；manager 级验证 `ExecStart=@...` 与 `ExecStop=:...` 都经过同一入口；socket hook 同样覆盖 `@` 与 `:`。
- `test_run_in_cgroup`（共享 mountinfo fixture）：v2 绝对路径与相对 single hierarchy 的真实 PID 写入、v1 controller-prefixed 与 controller-alias 绝对路径、关联 mount 相对路径、hybrid 绝对路径优先 v1 namespace 且 v1 mount-root 不匹配或无 v1 mount 时 fail-closed、非默认 mountpoint/mount root、mount root 外路径拒绝、多 hierarchy 相对路径拒绝、截断 self 拒绝、目标缺失、`..`/`.`/目录及 `cgroup.procs` symlink 逃逸拒绝、真实 handshake abort 且初始 kill 未确认时保留 orphan 并由 pending 链回收；所有 fixture 都是合成 cgroup 目录，不声明真实 cgroup 设备验证。
- `test_dependency`：`Requires` 闭包与层级、`Wants` 缺失忽略、缺失强依赖、环、冲突、`Before/After` 层级。
- `test_graph`：持久节点/Requires/反向 dependents、图查询 plan、同名 Unit 拒绝、环仍拒绝。
- `test_event`：有界事件环丢最旧与 seq/oldest 查询；结构化日志字段、Unit 过滤、消息转义；
  `cleanup` 相位；完整非阻塞 pipe 上的日志背压（返回 false 且 `dropped` 增加，不阻塞）。
- `test_shared_dependency`：A/B 共享 `Requires=shared`，停 A 保留 shared，停 B 释放；
  显式启动 shared 作为 lease 时，A/B 都停止后仍保持运行。
- `test_ipc_credentials`：注入 peer credential 读取失败、外部 UID、当前 UID 和正常
  `SO_PEERCRED` 路径，断言失败/外部 UID 被拒且 `accepted` 不增加，后续合法连接仍可接入。
- `test_runtime_faults`：control 路径被普通文件占用导致 IPC 启动失败时回滚 activation/timer/IPC，
  修复路径后同一对象重试成功；Persistent timer 缺少 state dir 导致 timer start 失败时回滚
  listener，补齐目录后重试成功；停止后 listener/timer/IPC 全部释放，同一对象可再次启动。
- `test_ipc_protocol`：空命令、缺 unit、未知命令、未知 unit 均返回对应 `ERR` 且请求号递增；
  超长行返回 `ERR line-too-long` 并断开；并发连接超过 8 个时多出的连接被拒绝。
- `test_runtime`（真实 Manager/Socket/Timer/IPC，100 checks）：NXIPC/1 welcome/hello/list/
  status/start/subscribe/restart/stop/quit，以及 `shutdown reboot` 只记录待停机动作、重复请求返回冲突；start/stop/restart 先返回异步受理，测试轮询
  `status` 的 `busy`/终态后再断言；事件序列包含 app；订阅后断连不破坏下一客户端；
  Unix socket 首次连接触发服务、第二次连接在 RUNNING 时去重且 listener 继续；OnActiveSec
  到期时已运行服务 PID 不变；`tmpl@` 模板 Socket 的交叉校验。
- `test_scenario_runtime_dependency_restart`（L5，真实 runtime + `nx ctl` + IPC + Manager）：
  `root.service` 通过 `Requires=dep.service` 拉起真实进程；断言 `restart root` 改变 root PID 但保留 dep PID，
  显式 `stop root` 后不再被需要的 dep 被释放，最后 `shutdown` 让 runtime 退出并删除 control socket。
- `test_scenario_client_disconnect`（L5，真实 runtime + IPC + Manager）：
  `nx ctl start slow` 在 scripted 服务启动期间被 `SIGKILL`，断言 runtime 仍响应 `ping`、
  start job 继续完成并收敛到 `RUNNING`，随后 stop/shutdown 正常收尾。
- `test_scenario_start_failure`（L5，真实 runtime + IPC + Manager + 依赖激活）：
  `root` Requires 的 scripted `dep` 启动即退出 1；断言 `nx ctl start root` 在 5 秒内以退出码 1 返回并带有对应错误文本、
  root 从未写入 PID，依赖失败后 runtime 仍响应 `ping`。该场景捕获并固化了“start 失败后
  `busy=0` 但状态停在 stopped 时，客户端不应继续等满 wait_ms”的行为。
- `test_scenario_socket_reload`（L5，真实 runtime + IPC + Socket Activation + Manager）：
  - 有效重载：在线增加第二个 Unix listener；重载后先连接旧 `a.sock`，确认旧 listener 仍能
    触发服务；停止服务后再连接新 `b.sock`，确认新地址触发一次全新的启动并进入 `RUNNING`。
  - 失败回滚：把新地址的父路径改成普通文件，使 bind 失败；断言 `reload-sockets` 返回
    `ERR reload-sockets`，旧 `a.sock` 仍可连接并正常触发服务。
  四个场景共用 `tests/scenario/scenario_runtime.h`：`nx ctl` 等待有 15 秒上限，CTest 为 scenario
  标签设置 60 秒超时；所有 runtime 启动后的失败路径统一执行有序 shutdown、强制回收和临时目录删除。
- `test_process`：真实子进程的退出码、进程组信号、组长 zombie 钉住 PGID、确认组消失后才 reap、reaped 后拒绝信号，以及“存活检查与信号投递之间身份丢失”的确定性 kill-hook seam；cgroup 文件契约（空/仅组长/额外成员/不可读/`cgroup.kill`/`cgroup.events`/`cgroup.threads`）、组长已回收但 retained containment 仍有成员时不返回空、`populated 1` 即使直接列表为空也返回 `UNKNOWN`、populated nested child cgroup 不会被误判为空、cgroup 被迁移出后仍用原 PGID 交叉检查、清理失败保留 containment 路径并可重试，以及 containment 下所有 SIGKILL（包括普通退出与 identity-lost）都走 `cgroup.kill`；并用 scan observer 在第一次真实 `/proc` 遍历之后 fork 一个真实组员、第二次真实遍历看到它，验证不会在首次空结果后 reap。
- `test_restart_dependencies`：依赖失败取消、依赖健康时计划重启、依赖 deadline 晚于依赖者时的等待、依赖 budget 耗尽时取消，以及 `app -> b -> dep` 链逐级等待。
- `test_process_identity`：显式关闭 cgroup，真实 Service 在 `SIGCHLD=SIG_IGN`、`SA_NOCLDWAIT` 与外部 `waitpid` 抢先回收组长时，验证 fallback 下 `identity_lost`、组内后代仍存活、拒绝信号、保持 `has_proc`/非 `STOPPED`，并在后代退出后才释放监督。另用扫描 hook 注入“首次扫描为空、二次扫描出现成员”和“条目不可读”，验证 manager 不在首次空扫描后 reap 或 `STOPPED`。`test_connection_template` 同样在 fallback 下对真实 Handler 做外部抢收和“首次空、二次出现成员”验证，确保实例槽位与连接 fd 不被提前释放；`test_process` 覆盖 `waitpid(EINTR)` 重试、外部回收身份丢失、cgroup 文件契约、真实 fork/`/proc` 二次遍历，以及两次扫描/UNKNOWN 保守判定。
- `test_socket_config`：`.socket` 合法子集、默认值、`[Unit]` 依赖、`Accept`/`Handoff`/
  `MaxConnections`/`FileDescriptorName`/socket 选项、`FdHolder`/`FdHolderId`/`LogDirectory`、
  未知指令/section、重复键、非法模式、缺失 Listen、`Accept=yes` 与 datagram/`Handoff` 的冲突。
- `test_socket_activation`（真实监听器/子进程）：TCP 临时端口、UDP、Unix stream、Unix datagram、
  同 service 多 listener、两个 socket unit 关联同一 service、服务退出后重新 arm 并再次激活、
  bind 失败回滚、未知 service 关闭 fd。
- `test_socket_accept`（真实监听器/子进程）：IPv6 `[::1]` 监听、`Accept=yes` 的 systemd fd3 布局、
  s6 fd0 布局、`MaxConnections=1` 的背压（第二个连接保持排队）与 handler 退出后再次接收连接。
- `test_socket_template`（真实 socket + manager）：`Service=tmpl@`、`%i` 实例名、每实例日志目录。
- `test_fdholder`（真实 daemon 子进程）：s6 帧 store/retrieve/list/delete、TTL 过期、
  `nx-fdholder bind` 早期 bind 后取回 listener、`.socket FdHolder` 的 activation 加载。
- `test_fdholder_dump`（两个真实 daemon）：单帧多 fd store、getdump 全量取回、setdump 迁移、
  id 冲突替换、清空。
- `test_fdholder_access`（真实 daemon + rules 目录、`-x` CDB 文件）：无 `allow` 拒绝连接、
  `SO_PEERCRED` uid 规则、STORE/RETRIEVE 正则、LIST/GETDUMP/SETDUMP 开关的允许与拒绝；
  CDB allow/deny 记录和 CLI `-x` 路径。
- `test_connection_template`（真实 manager）：`foo@.service` 的实例状态、`Requires` 依赖闭包、
  `Restart=always` 的同一连接重启、每实例 stdout 日志，以及 `Environment=` 传到 handler。
- `test_instance_leases`（真实 handler）：共享依赖逐个释放、显式依赖存活、闭包成功后日志打开失败
  回滚、活动实例阻止提前停止、`Restart=` 等待保持租约，以及 `handler -> middle -> helper`
  传递链在单实例/共享实例/显式尾节点下的反向释放顺序。
- `test_service_output`（真实子进程）：stdout/stderr 分行成 `service-output` 记录、跨 `write()`
  半行拼接、退出前无换行尾巴 flush、超长行整行丢弃后恢复、`Accept=yes` 原始镜像兼容，以及
  `nx_runtime_load()` 的 sink 接线。
- `test_service_reload`：除 reload 相位/超时/重入外，验证 `ExecReload` 和 `ExecStop` 同样获得
  `Environment=`、`WorkingDirectory=`、`Umask=`，并检查输出文件内容。
- `test_cleanup_retry`：对 IPC control path 和 activation Unix path 注入首次 `unlink` 失败，
  验证 stop 返回错误、`stopping=true`、path/`owns_path` 所有权保留；再次 stop/step 重试成功，
  path 删除、所有权清空，且 pending 清理期间 start 返回 `NX_ERR_CONFLICT`。
- `test_timer_config`：`.timer` 合法子集、默认值、时长/日历校验、未知指令、重复键、缺失触发项、Persistent 约束、非法日期、目录加载。
- `test_timer_runtime`（真实管理器/子进程）：OnActiveSec、OnStartupSec + OnBootSec、OnUnitActiveSec 重复触发、OnUnitInactiveSec 退出后再次触发、Persistent 错过 calendar、缺少状态目录拒绝、AccuracySec 合并上界。
- `test_timer_transitions`：迁移记录顺序/容量/丢失标记；`starting → failed` 不布防 inactive；`running → failed` 在两次 poll 之间仍布防 active/inactive；定时器真实触发后服务启动失败不会误布防 inactive。
- `test_service_manager`（真实子进程）：
  - 启动、状态、重启、停止；
  - 依赖先启动、依赖者后启动，两个无关服务同时存活；
  - 强依赖崩溃后依赖者被停止并标记失败；
  - `Restart=on-failure` 的真实崩溃恢复；
  - 启动次数限制停止重启；
  - 忽略 SIGTERM 的服务在 `TimeoutStopSec` 后被 SIGKILL，且记录超时；
  - `ExecStop` 实际执行；
  - `Environment`/`WorkingDirectory`/`Umask` 真正传到子进程，且不改变未配置时的默认行为；
  - 管理器层循环依赖报错。
- `test_service_reload`（真实子进程）：
  - `ExecReload` 执行期间状态保持 `RUNNING`、相位为 `reloading`，完成后回到 `active`，主 PID 不变；
  - 相位投影覆盖 inactive/activating/active/deactivating/reloading/failed，且 `restart_pending`
    只影响相位、不伪造 `RUNNING`；
  - helper 失败不把主服务置为 `FAILED`；超时 helper 被 SIGKILL 且有界；
  - reload 进行中停止会先中止 helper，再走正常 stop 结算；重复 reload 返回冲突；
  - 3 个服务并行连续 3 轮 reload，主 PID 不变、相位回到 active，fd 增长不超过 2；
  - reload 等待期间同一 poll 仍能推进另一个服务的退出；
  - 注入 reload reap 失败时 stop 返回错误并保持 `STOPPING`，恢复后下一次 stop 完成回收；
  - 主服务在 reload 期间崩溃时相位立即显示 `failed`，不被 `reloading` 掩盖，helper 仍受监督；
  - 独立 CLI `reload` 明确返回不可用，不伪装成已控制运行中的 Manager。
- `test_job_queue`（真实子进程）：
  - `start_async` 对 `scripted` 启动事务立即返回，状态经 poll 进入 `STARTING`，脚本退出后到 `RUNNING`；
  - 依赖方在 scripted 就绪前保持 `STOPPED`，不会提前 launch；
  - `stop_async` 立即返回，`STOPPING` 由后续 poll 推进到 `STOPPED`；
  - 同一目标的重复 start 合并为一个 job；scripted 启动中 stop 会排队并在就绪后执行；
  - STOPPING 中 start 会排队，停止完成后重新启动；
  - 同步等待预算按 `TimeoutStartSec=300` 推导到 300 秒以上，不受固定 120 秒提前截断。
- `test_restart_stress`（真实子进程）：
  - 5 轮运行中 restart：`RUNNING -> restart -> 旧 PID 消失、新 PID 建立 -> RUNNING`，
    每轮断言 PID 变化且旧 PID `kill(pid, 0)` 返回 ESRCH；
  - 5 轮 stop/start，确认 `stopped`、`has_proc == false` 后重新 `running`；
  - 结束后 `/proc/self/fd` 数量不得比基线增长超过 1，覆盖频繁重启下的 fd 泄漏与状态残留。

## 10. 明确未实现（P1 及以后）

- `Type=exec/forking/oneshot/notify/dbus`，`RemainAfterExit`，`PIDFile`。
- systemd 式 job id、generation、事务 merge/replace/isolate/整体回滚；当前只合并同一目标的
  重复 start，并有有界 FIFO job 队列，不提供 `systemctl` 级 job 查询。
- systemd 的 SELinux socket 标签、`Writable`、`SocketProtocol`、USB/message queue/POSIX MQ listener；
  `MaxConnectionsPerSource`、`PassCredentials/PassSecurity`、`SocketUser/SocketGroup`、
  `DirectoryMode`、`BindToDevice` 和结构化文件轮转已实现，见支持矩阵。
- getdump/setdump 受 16 个 fd
  的存储上限约束，不实现原生 daemon 的 1000 fd 规模与多 chunk 大 dump。
- systemd 完整 unit 模板：持久化的 `foo@<id>.service` unit 文件、`systemctl` 级实例查询、
  per-instance `ExecStartPre/ExecStartPost/ExecStopPost`、实例级 `Conflicts=`、独立的依赖生命周期、
  `%i/%I` 之外的 systemd specifier（`%n/%N/%p/%P` 等）与完整转义规则。当前实例的 `Restart=`
  只重启同一连接，最多 5 次。
- 每连接日志轮转、fd 级审计、连接网络元数据；当前 handler 原始文件仍由外部轮转，结构化记录
  走全局 sink；未实现完整 `StandardOutput/StandardError` 指令。
- Timer 的 `WakeSystem=yes`、命名时区（仅 `UTC`）、完整 unit remain-active 状态。
- cgroup 创建、资源限制、`KillMode` 变体。

## 11. 统一运行时、IPC 与事件日志（本轮新架构）

这一节描述本轮新增的真实实现，而不是目标声明。`nx-runtime` 是唯一把 Service、Socket、Timer、
日志和 IPC 放进一个事件循环的进程；`nx-manager`、`nx-activate`、`nx-timer` 保留为 `make dev` 构建的独立兼容入口。

```bash
./build/bin/nx-runtime ./units
./build/bin/nx-runtime --unit-dir=./units --state-dir=./run --control=./run/control.sock \
  --log=./run/runtime.log --log-level=info --log-unit=web --log-module=service
```

默认 state 目录是 `<unit-dir>/.nexora-state`，控制 socket 是 `<state>/control.sock`；日志默认写
`<state>/runtime.log`，`--log=-` 写 stdout，`--log=none` 关闭结构化日志。`SIGINT`/`SIGTERM`
会调用 `nx_runtime_stop()` 再关闭 listener。

### 11.1 运行时结构

```
nx-runtime <unit-dir> [control-socket]
  ├── nx_manager       唯一生命周期/进程/依赖所有者
  ├── nx_activation    listener + socket 激活请求
  ├── nx_timers        due 计算 + 触发请求
  ├── nx_event_bus     有界事件环（IPC 保留最近 128 条）
  ├── nx_log_sink      结构化文本日志（每轮最多 drain 64 条）
  └── nx_ipc_server    Unix stream 控制面（NXIPC/1）
```

加载阶段分别使用既有的 `.service`、`.socket`、`.timer` 解析器，然后交叉校验：
每个 `Socket.Service=` 和 `Timer.Unit=` 必须指向已加载的 Service（接受带 `.service` 后缀的写法）。
未知 Unit 在启动前返回 `NX_ERR_NOT_FOUND`，不会等到触发时才失败。未知 section/指令仍由各自
解析器立即拒绝，不存在静默忽略。

事件循环每轮依次推进：manager poll → socket 就绪 → timer due → 重新 arm 已退出的 socket 服务 →
IPC 读写/事件下推 → 日志 drain → 有界睡眠。Socket 和 Timer 最终都调用
`nx_manager_start_activation()` / `nx_manager_start()`，不会直接 fork 或直接改状态。

### 11.2 Unit 类型支持矩阵

| Unit 类型 | 支持级别 | 实际支持 |
| --- | --- | --- |
| Service | SUPPORTED | `[Lifecycle] Kind=process/scripted/internal/group`、Ready 匹配校验、ExecStart/Stop/Reload、Restart、超时、RunInCgroup、启动限额、Environment/WorkingDirectory/Umask |
| Service | UNSUPPORTED | `Type=notify/forking/oneshot/exec/dbus`、`PIDFile`、`RemainAfterExit`、外部 readiness 协议 |
| Socket | SUPPORTED | Stream/Datagram/seqpacket/FIFO/netlink/special、TCP IPv4/IPv6、Unix、Accept=no/yes、连接上限/per-source 上限、systemd/s6 fd 布局、FdHolder、SocketUser/Group、DirectoryMode、PassCredentials/PassSecurity、网络 socket 选项、TriggerLimit、Symlinks |
| Socket | UNSUPPORTED | SELinux 标签、`Writable`、`SocketProtocol`、USB/message queue/POSIX MQ listener、原生大 dump |
| Timer | SUPPORTED | monotonic/realtime 子集、OnBoot/Startup/Active/UnitActive/UnitInactive、Calendar 子集、Persistent、Accuracy、RandomizedDelay、时钟/时区变化、`[Unit]` 依赖 |
| Timer | UNSUPPORTED | `WakeSystem=yes`、命名时区（仅 UTC）、完整 unit remain-active |
| 依赖 | SUPPORTED | Requires/Wants/After/Before/Conflicts、环检测、层级、失败传播、自动重启、共享依赖 lease/release、prepared Socket/Timer/Target 节点 |
| 依赖 | UNSUPPORTED | isolate、跨 manager 引用、动态新增 Unit |
| IPC | SUPPORTED | 状态查询、start/stop/restart/reload、事件订阅/重放、SO_PEERCRED、版本、Request ID、长度上限、断连、背压丢弃 |
| IPC | PARTIAL | 取消只覆盖“尚未执行的客户端请求”；同步 fork/exec 握手期间不能从同一事件循环中断 |
| 日志 | SUPPORTED | 时间/级别/模块/Unit/PID/事件/结果/Request ID、级别/Unit/模块过滤、实时 drain、丢弃计数、按大小轮转与保留份数 |
| 日志 | PARTIAL | 外部查询 API、跨进程日志聚合未实现 |

### 11.3 结构化事件与日志

`nx_event` 的字段固定为：

```
seq, timestamp_ms, request_id, type, module, unit,
old_state, new_state, phase, result, pid, message
```

事件类型：`state`、`operation`、`activation`、`timer`、`ipc`、`log`。状态事件由
`nx_mgr_set_state()` 在合法迁移后发布；操作事件由 start/stop/restart/reload 的请求边界发布；
Socket/Timer 事件由运行时在请求进入 manager 前后发布。`nx_manager_set_event_hook()` 只接收
已填充的记录，hook 必须复制后立即返回。

日志是文本 key=value，一行一条，便于 grep/awk：

```
ts=2026-11-28T12:00:00.123Z level=info module=service unit=web type=state old=starting
new=running phase=active result=ok pid=4242 req=17 msg="running"
```

- `nx_log_event()` 只做一次有界 `write()`；`O_NONBLOCK` 写入失败或部分写入时增加 `dropped` 并
  返回 false，不在 lifecycle 路径上重试或阻塞。
- 事件环满时丢最旧记录并增加 `nx_event_bus_dropped()`；IPC 订阅者落后时收到 `EVENT gap`。
- 过滤器支持最低级别、Unit、模块；日志 sink 自身有 `written`/`dropped` 统计。

### 11.4 IPC 协议（NXIPC/1）

控制 socket 是 Unix stream，默认权限 `0600`，启动时只删除同路径的旧 **socket**；普通文件会
返回 `NX_ERR_CONFLICT`，不会误删。`SO_PEERCRED` 必须读取成功且返回完整的 `struct ucred`，
UID 为当前 euid 或 root 才接纳；读取失败、长度不符、PID 非正或 UID 无法验证一律 fail-closed，
直接 `ERR unauthorized` 并计入 `rejected`。非 Linux 环境没有 `SO_PEERCRED` 时同样拒绝，不会把
“无法验证”当成可信。socket 绑定后必须成功 `chmod 0600`，否则启动失败并清理已绑定的路径，
不把权限收紧失败留给运行期。协议是 UTF-8/ASCII 行协议，单行上限 511 字节，最多 8 个客户端。

命令：

```
hello
list
status <unit>
start <unit>
stop <unit>
restart <unit>
reload <unit>
subscribe [since=<seq>]
unsubscribe
shutdown [poweroff|reboot|halt]
recovery
ping
quit
```

响应统一以 `OK` 或 `ERR` 开头，并携带服务端生成的 `req=<n>`；无法解析到命令的协议级错误
（未授权连接、超长行）使用 `req=0`，不伪造请求号：

```
OK start req=7 unit=web state=starting phase=starting async=1 busy=1 wait_ms=12000
OK status req=9 kind=service unit=web state=running phase=active explicit=1 busy=0 pid=1234 reason="ready"
ERR start req=8 unit=web result=io msg="unit 'web' is not running"
```

`start` / `stop` / `restart` 在 IPC 层是异步提交：响应只表示 job 已入队，不等待 Unit 到达最终
状态。`busy=1` 表示该 Unit 仍被活跃 job、待执行 start 或冲突停止后的排队启动覆盖；`wait_ms`
是由 Unit 超时推导的等待预算，供客户端轮询 `status` 使用。`nx ctl` 会持续查询
`status <unit>`，直到 `busy=0` 且到达请求的终态（start/restart 为 `running`，stop 为
`stopped`）；start/restart 在 `busy=0` 后停在 `stopped` 会立即按失败返回，不再等满
`wait_ms`。因此慢启动不会冻结 runtime 的 socket/timer/IPC 循环。

在 Runtime poll 内启动一个与运行中 Unit 存在 `Conflicts=` 关系的目标时，同样不会同步等待：
冲突停止先异步入队，目标标记为 `conflict_start_pending`，由后续正常 poll 在冲突释放后继续
启动。外部同步 API 仍保留“等待到终态”的语义。

Socket Activation 和 Timer 到期也走运行时异步入口：FD/packet 所有权先移交给目标 Service，
`nx_runtime_poll()` 立即返回，由正常 Manager poll 推进 start job。Socket 监听在目标进入
`running`（或启动失败结算）前保持暂停，避免慢启动期间把新连接当成重复激活关闭；Timer 的
持久化游标在“启动请求已被接受”后提交，不再等待进程真正 ready。

`list` 返回 `OK list ...`、若干 `SVC`/`SOCKET`/`TIMER` 行和 `END`。`subscribe` 后服务端按
`EVENT seq=... type=... unit=... old=... new=... phase=... result=... pid=... req=... msg="..."`
推送；`since=` 可重放环内记录，环外记录以 `EVENT gap` 声明，不伪造完整历史。

- **IPC 只提交请求**：`start/stop/restart` 只调用异步 manager API 并入队，立即返回；
  `reload` 启动 helper 后返回。IPC 不直接写 `nx_lifecycle`、不 fork、不 `kill`，也不在
  `nx_ipc_poll()` 内等待 job 完成。`shutdown` 只设置 runtime 的待停机动作，真正的
  `nx_runtime_stop()` 与 PID 1 最终 `reboot()` 由运行循环完成。
- 每个客户端输出上限 8192 字节。慢订阅者写满后不再追加，事件留在环里等待下一轮；超过环保留
  窗口的记录以 gap 告知。输出溢出只影响该客户端，不阻塞 manager。
- 客户端断连、`quit`、读错误、行超长或响应溢出都会关闭该客户端槽位；其它客户端和生命周期
  继续运行。`nx_ipc_poll()` 当前始终非阻塞，`timeout_ms` 会被忽略；等待由 runtime 的
  `nx_runtime_poll()`/CLI 负责，这是有意避免 IPC 阻塞生命周期。
- `nx_runtime_stop()` 汇总 Manager、IPC、Timer、Activation 的清理结果：只有全部成功才把
  `stopping=false`、`started=false` 并报告 stopped；任一子系统失败则返回该错误、保留
  `stopping=true`，并在 `last_error` 写出 `ipc:/manager:/timers:/activation:` 汇总。此时
  `started=false` 表示运行循环已停止，`stopping=true` 表示仍有资源所有权需要重试清理。
- IPC 的 listener fd 关闭后不会盲目重试 `close()`；Unix control path 只有在 `unlink()` 成功或
  返回 `ENOENT` 后才清除 `path_owned/path`。activation 的 Unix socket path 同理：`unlink()`
  失败时保留 `owns_path` 和 `unix_path`，置 `cleanup_pending=true`，不提前清空
  `socket_count`；pending 期间 `nx_activation_prepare()` 拒绝追加新 listener。失败后再次
  `nx_runtime_stop()` 或 `nx_runtime_step()` 会重试完整清理事务，成功后清除所有权并返回 OK。
- `nx_runtime_start()` 在 `stopping=true`（存在未完成的清理所有权）时返回 `NX_ERR_CONFLICT`，
  不会重新初始化并覆盖失败路径；必须先成功重试 stop。全部清理完成后同一对象可以再次
  `nx_runtime_start()`。`nx_runtime_close()` 只做最终日志/资源收尾，不会隐式 `shutdown`
  服务；调用方仍应先调用 `nx_runtime_stop()`，否则可能遗留服务进程。
- `nx_runtime_start()` 是事务式初始化：activation prepare → timer start → IPC start，任一步
  失败都按逆序关闭 IPC、清空 timer 运行态、关闭 listener，并保持 `started=false`。清理失败会
  写入 `last_error` 的 `rollback:` 部分，设置 `stopping=true`，不静默丢弃资源；必须先重试
  `nx_runtime_stop()`，再重新 start。
- Request ID 由 manager 单调分配，mutating 命令使用同一个 ID 穿过 start/stop/restart/reload
  和事件，便于关联。Socket/Timer 等内部触发不是客户端请求，相关事件使用 `req=0`；客户端
  提交的 ID 回显不在本轮范围内。

### 11.5 端到端场景与验证状态

| 场景 | 状态 | 证据 |
| --- | --- | --- |
| IPC restart 全链路 | PASS | `test_runtime`：connect → start → subscribe → restart → stop，断言 OK 行和事件 |
| Socket 激活 + FD handoff + listener 继续 | PASS | `test_runtime`：Unix listener 首次连接触发，第二次连接在 RUNNING 时被去重；既有 `test_socket_activation` 覆盖真实 fd 交付 |
| Timer 到期 + 与已运行服务不重复启动 | PASS | `test_runtime`：OnActiveSec 到期后 PID 不变、timer_fires≥1 |
| 模板 Socket 指向 `tmpl@` 基础服务 | PASS | `test_runtime`：`Accept=yes Service=tmpl@` 与 `tmpl@.service` 交叉校验通过 |
| 共享依赖停止不误停 | PASS | `test_shared_dependency`：A/B Requires shared，停 A 保留 shared，停 B 后释放；显式 lease 保留 |
| 依赖异常退出按类型传播 | PASS | 既有 `test_service_manager`、`test_restart_dependencies` |
| IPC 断连 | PASS | `test_runtime`：订阅后不读即断开，重连 status 仍成功 |
| `nx ctl` 驱动真实 runtime | PASS | `test_nx_ctl`：真实 `nx-runtime` 上完成 ping/list/start/status/stop，未知 Unit 返回 1 |
| 日志背压 | PASS | `test_event`：完整非阻塞 pipe 上 `nx_log_event()` 返回 false、`dropped=1`，不阻塞 |
| IPC 断连取消未执行请求 | PARTIAL | 命令是同步提交；断连不会回滚已经进入 manager 的操作 |
| 同步 fork/exec 期间取消 | UNSUPPORTED | manager start 是单线程同步握手；只能等超时或后续 stop |
| 真实 delegated cgroup v1/v2 内核 placement | NOT_RUN | 仍是合成 fixture + 容器矩阵，不宣称内核 placement 已验证 |

### 11.6 `nx ctl` 控制面客户端

`nx ctl` 是 NXIPC/1 的客户端，不是第二个生命周期所有者。它不加载 Unit、不创建 listener、
不向进程发信号；`start`/`stop`/`restart`/`reload` 全部转发给 `nx-runtime`，由 Manager 统一
提交和记录：

```bash
./build/bin/nx ctl --control=./units/.nexora-state/control.sock ping
./build/bin/nx ctl --control=./units/.nexora-state/control.sock list
./build/bin/nx ctl --control=./units/.nexora-state/control.sock status web
./build/bin/nx ctl --control=./units/.nexora-state/control.sock start web
./build/bin/nx ctl --state-dir=./units/.nexora-state stop web
./build/bin/nx ctl --state-dir=./units/.nexora-state subscribe since=0
./build/bin/nx ctl --state-dir=./units/.nexora-state --once subscribe since=0
```

默认控制路径是当前目录下的 `./.nexora-state/control.sock`；`--unit-dir=DIR` 使用
`DIR/.nexora-state/control.sock`（与 `nx-runtime` 的默认 state 目录一致），`--state-dir=DIR`
使用 `DIR/control.sock`。`--control`、`--unit-dir`、`--state-dir` 三选一。选项必须写在命令前。客户端会先消费连接建立时的 `OK welcome ...`，
再输出本次请求的 `OK`/`ERR` 行；对 start/stop/restart 会继续轮询 `status`，最终再输出一行
到达终态的 status。`list` 会持续读到 `END`。`ERR`、超时与服务端断连均返回 1，
用法错误返回 2。连接和收发各有 2 秒超时。

已支持：`ping`、`list`、`status`、`start`、`stop`、`restart`、`reload`、`shutdown`、`recovery`、`subscribe`。
`shutdown [poweroff|reboot|halt]` 请求有序停机；普通 `nx-runtime` 只停止服务并退出，PID 1
入口在服务停止后收敛可见 PID namespace 内剩余进程，再按动作执行最终 `sync()` 与 `reboot()`。

构建出的 `poweroff`、`reboot`、`halt`、`shutdown` 不是独立 ELF，而是指向 `nx` 的符号链接；`nx`
按 `argv[0]` 等价转发到 `nx ctl shutdown ...`（`shutdown` 默认 `poweroff`，`-p`/`-r`/`-h` 选择动作），
不绕过 runtime 直接 `kill` 或调用 `reboot(2)`。安装别名默认关闭，需显式
`--enable-install-shutdown-aliases`；目标路径已有非 Nexora 文件或链接时拒绝覆盖。

`subscribe [since=N]` 持续输出 `EVENT ...`（以及 `EVENT gap`），Ctrl-C/SIGTERM 结束并返回 0；
`--once` 只输出下一条事件后退出，适合脚本。`since=N` 可重放事件环内的记录，`since=0` 从环中
最旧一条开始。客户端只消费欢迎帧和事件行，不把事件写回 Manager。

### 11.7 `nx logs` 与 runtime 默认日志

`nx-runtime` 默认把结构化日志写到 `<state>/runtime.log`，所以 `nx logs` 不需要再手写
`--file`：

```bash
./build/bin/nx logs --unit-dir=./units -n 20
./build/bin/nx logs --state-dir=./units/.nexora-state --follow
./build/bin/nx logs --unit-dir=./units --json -n 5
```

- `--unit-dir=DIR` 解析为 `DIR/.nexora-state/runtime.log`；
- `--state-dir=DIR` 解析为 `DIR/runtime.log`；
- 两者都不给时读取 `./.nexora-state/runtime.log`；
- 显式 `-f/--file` 优先，仍使用 `nx_log_cli` 的完整过滤、跟随和 JSON 输出；
- 自定义 `--log=FILE` 的 runtime 用 `nx logs --file FILE`；

`nx logs` 复用 `nx_log_cli`，只补默认路径，不复制查询语法；日志查询仍保持只读，不接触
Manager 或控制面。

### 11.8 启动事务与 recovery

`nx-runtime` 的 boot/recovery 是 runtime 层状态机，不是 Manager 的 Unit 类型，也不进入
NXIPC/1 的 `start/stop` 语义：

- `nx-runtime` / `nx-init` 接受 `--boot=UNIT|none` 与 `--recovery=UNIT|none`；
- PID 1 模式存在 `boot` Unit 时默认启动，`boot` 与 `recovery` 必须是已加载的不同 Unit；
- boot 启动请求失败、到 `RUNNING` 前 `FAILED`、`STOPPED` 且 manager 不忙、或运行后
  `FAILED`，runtime 先 `nx_manager_shutdown()` 再异步启动 recovery；
- recovery 期间 socket/timer 激活暂停，避免普通 Unit 被重新拉起；recovery 退出不自动重启
  boot，操作者通过控制面选择下一步；
- `--recovery-mode=prompt` 在 host 控制台提供 `e/r/p/h` 菜单；`nx ctl recovery` 提供手动
  入口；两者都只提交请求，不直接停/启 Unit；
- 没有 recovery 或 recovery 启动失败时 fail-closed 为 `poweroff`；namespace init 不自动进入
  recovery。

完整状态机与测试见 [PID 1 启动失败 recovery](pid1-recovery.md)。
