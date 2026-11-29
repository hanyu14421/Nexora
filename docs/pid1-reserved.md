# PID 1 生命周期边界

Nexora 目前仍**不是完整的 PID 1**，但已经具备可运行的生命周期路径：身份识别、早期挂载、控制台启动日志、阶段状态机、孤儿回收、信号所有权、最终关机动作、停机进程收敛与 `init.scope` 收养。本文件说明已实现的范围和仍然预留的边界。

## 已实现

### PID 1 身份识别

`nx_pid1_identity_detect()`（`src/pid1/environment.c`）：

- 用 `getpid()` 判断当前进程是否为 PID 1；
- 用 `/proc/self/ns/pid` 的 inode 与 `PID_NS_INIT_INO`（`0xEFFFFFFC`）比较，区分：
  - `not-pid1`：普通进程；
  - `namespace-init`：隔离 PID namespace 内的 PID 1（容器场景）；
  - `host-init`：初始 PID namespace 的 PID 1；
- 判定规则由纯函数 `nx_pid1_scope_classify()` 实现，便于在非 PID 1 进程里单测：
  1. `getpid() != 1` → `not-pid1`；
  2. PID namespace inode 确认为初始 → `host-init`；
  3. inode 确认为非初始 → `namespace-init`，**即使 NSpid 只有一层**；
  4. inode 不可读时才用辅助证据（`NSpid > 1` 可支持 `namespace-init`），否则 `unknown`；
  5. `NSpid` 与 inode 冲突时记录冲突并按保守策略返回 `unknown`，不用 `NSpid` 推翻可靠 inode；
- inode/状态不可读时返回 `unknown`，并记录 `inaccessible` 证据；
- 输出 `host_pid1_observable`：处于隔离 namespace、inode 不可读或已确认容器时为 false。

### 早期挂载

`nx_pid1_mount_early()`（`src/pid1/mount.c`）在 PID 1 拿到控制权后、加载 Unit 之前挂载最小根文件系统视图：

| 目标 | source | fstype | flags | 必要性 |
| --- | --- | --- | --- | --- |
| `/proc` | `proc` | `proc` | `nosuid,noexec,nodev` | required |
| `/sys` | `sysfs` | `sysfs` | `nosuid,noexec,nodev` | required |
| `/dev` | `devtmpfs` | `devtmpfs` | `nosuid` | required |
| `/run` | `tmpfs` | `tmpfs` | `nosuid,nodev` | optional |

行为约定：

- **幂等**：先用 `statfs` 检查目标是否已经是期望的文件系统；已挂载则跳过，不替换容器或上层提供的现有挂载。`mount` 返回 `EBUSY` 时同样按已挂载处理。
- **不跟随符号链接**：挂载点必须由 `mkdir` 创建，或已存在且 `lstat` 确认是目录；符号链接、普通文件一律拒绝，避免挂载逃逸固定目标。
- **devtmpfs 降级**：内核未提供 devtmpfs，或返回 `EPERM` / `EACCES` / `ENODEV` / `EINVAL` 时，`/dev` 回退为 `tmpfs`。不会留下未挂载的空 `/dev`。
- **失败策略**：required 项失败立即终止启动并打印原因；`/run` 失败只打印 `(optional)` 后继续。可选能力失败不阻断启动。
- **不改变已有布局**：只处理上述四个固定目标，不挂载 cgroup、不 remount 根文件系统、不传播挂载到宿主机。

### 控制台启动日志

`nx_pid1_console_open()` / `nx_pid1_console_write()`（`src/pid1/console.c`）给早期启动提供不依赖日志子系统初始化的输出通道：

- 默认顺序：`/dev/console` → `/dev/tty` → `stderr`；
- 显式传入路径时只打开该路径，失败返回 `NX_ERR_IO`，不静默回退；
- 以 `O_WRONLY | O_NOCTTY | O_CLOEXEC` 打开，不安装 controlling terminal，也不把 fd 泄漏给服务进程；
- 早期启动因此不依赖 `<state>/runtime.log` 已创建，也不怕 stdout/stderr 被重定向到文件或管道。

### 阶段状态机

`nx_pid1_bootstrap()`（`src/pid1/bootstrap.c`）：

- 仅在 `getpid() == 1` 时执行；普通进程返回 `NX_ERR_UNSUPPORTED`，阶段保持不变；
- 打印 `Nexora PID 1 boot: early stage`，按计划执行早期挂载，再打印 PID namespace scope 与 `early stage complete`；
- 成功后阶段置为 `NX_PID1_STAGE_EARLY`；重复调用且仍处于 `EARLY` 时幂等；
- 任一 required 挂载失败时返回对应错误，调用方必须终止启动。

`nx_pid1_transition()` 只接受以下顺序：

```text
NONE → EARLY → SERVICES → RUNNING → SHUTDOWN
```

- `EARLY` / `SERVICES` / `RUNNING` 均可直接进入 `SHUTDOWN`；
- 同阶段重复转换（`NONE` 除外）幂等；
- 跳阶段、回退阶段、以 `NONE` 为目标一律返回 `NX_ERR_CONFLICT`，不静默接受。

阶段含义：

- `EARLY`：PID 1 已获得控制权，最小挂载可用，尚未加载 Unit；
- `SERVICES`：正在加载并启动服务；
- `RUNNING`：控制面可用，服务进入监督循环；
- `SHUTDOWN`：停止服务、释放资源，不再接受新的启动请求。

### `nx-init` 二进制

默认安装新增专用 PID 1 入口 `nx-init`：

- `nx-init` 强制要求自身 PID 为 1；否则打印 `PID 1 entry point requires pid 1` 并以退出码 2 拒绝启动。它不会在普通监督进程里静默变成守护进程。
- `nx-init -h` 在 PID 检查之前处理，便于在普通环境查看参数。
- 参数与 `nx-runtime` 一致，启动后先执行早期挂载，再加载 Unit 并进入事件循环。
- `nx-runtime` 保留历史兼容行为：自身为 PID 1 时仍自动执行早期启动；不作为 PID 1 时行为不变。
- 两者共用同一个 runtime 入口实现，不维护第二套启动逻辑。

PID 1 模式启动时按阶段打印：
  - `[services] loading units from <dir>`
  - `[services] loaded N unit(s)`
  - `[running] services=N control=<path>`
  - `[shutdown] stopping services`
- 若不是 PID 1，行为与普通 Service Manager 完全一致：不挂载、不主动切换 `pid1` 阶段，也不向控制台额外打印。
- 启动失败会同时写控制台和 stderr；控制台写入失败不会掩盖原始错误码。

### 孤儿回收

`nx_pid1_reaper_start()` / `nx_pid1_reap_orphans()`（`src/pid1/reaper.c`）负责回收 PID 1 收养但没有被 Service Manager 跟踪的子进程：

- 仅 PID 1 可启用；普通进程返回 `NX_ERR_UNSUPPORTED`，未启用就回收返回 `NX_ERR_CONFLICT`。
- 必须提供 ownership filter；filter 返回 true 的 pid 属于 Service Manager，reaper 不碰它，避免 manager 后续 `waitpid()` 得到 `ECHILD`。
- 先用 `waitid(P_ALL, WNOHANG|WNOWAIT)` **观察**队首 child，再按 filter 决定是否 `waitpid()`；一次只回收确认无主的 child。
- 队首是 manager 管理的僵尸时，不 `waitpid()` 它，而是扫描 `/proc/1/task/1/children`，跳过所有 manager-owned pid 后回收队列中的无主僵尸；避免一个队首僵尸永久遮住后面的孤儿。
- `/proc` 扫描失败返回 `NX_ERR_IO`，由调用方进入有序停机，不静默把失败当作“没有孤儿”。
- `nx-runtime` 在 PID 1 下用 `nx_manager_owns_pid()` 作为 filter，覆盖 service、ExecStop/ExecReload helper 和 Accept=yes instance；每轮 `nx_runtime_step()` 后回收无主 child，并在控制台打印 `[reaper] reaped N orphan(s)`。
- 回收失败会打印 `[reaper] reap failed: ...` 并进入有序停机，不静默吞掉错误。

`nx_manager_owns_pid()` 只按精确 pid 判断 manager 是否仍持有 child 记录；它不把进程组里的孙进程当成已管理，因为 manager 只 wait 自己的直接子进程。

### 信号所有权与转发

`nx_pid1_signal_install()` / `nx_pid1_signal_take()` / `nx_pid1_signal_forward_request()`（`src/pid1/signal.c`）：

- 仅 PID 1 可安装；普通进程返回 `NX_ERR_UNSUPPORTED`，重复安装幂等。
- 为 SIGTERM、SIGINT、SIGPWR 安装只记录信号的 handler；`sigfillset` 后放行 SIGCHLD 与这三个终止信号，其余信号阻塞，避免 PID 1 被默认动作意外杀死。
- 不安装 SIGCHLD handler，保持 child waitable，Service Manager 仍按精确 pid 回收。
- 主循环用 `nx_pid1_signal_take()` 读取并清除待处理信号，再进入 `SHUTDOWN`。
- 转发支持精确 `SERVICE` pid；`ALL` 使用 `kill(-1)`，仅 PID 1 可用，且不作为默认停机路径。

### `init.scope` 收养

`nx_pid1_cgroup_scope_setup()`（`src/pid1/cgroup.c`）在 PID 1 启动、服务尚未 spawn 前执行，吸收 systemd 的 `init.scope` 行为：

- 从统一 cgroup v2 的 self path 与 mountinfo 发现 manager root；若 self 已在 `init.scope`，先剥掉该层。
- 创建 `<root>/init.scope`，把 PID 1 自身写入该 scope 的 `cgroup.procs`。
- 把仍直接位于 `<root>` 的其它进程逐个迁移到 `init.scope`；子 cgroup 中的进程不会被递归拉入，符合 systemd `cg_migrate(root, scope)` 的“只收养 root 直接成员”边界。
- 内核线程、迁移过程中已退出或写失败的进程只跳过，不阻断启动。
- 返回 manager root，runtime 调用 `nx_manager_set_cgroup_root()`，让 Service Manager 的服务 cgroup 继续作为 `init.scope` 的**兄弟**创建，而不是嵌套在 `init.scope` 内。
- cgroup v2 缺失、只读、发现不完整或无法创建 scope 时返回 `NX_ERR_UNSUPPORTED`，runtime 打印 `[cgroup] init.scope unavailable` 并继续使用无 cgroup 的 cooperative 路径；不伪造“已收养”。
- `init.scope` 是所有权/停机边界，不是安全边界：不改变 uid、不启用控制器、不做资源限制，也不宣称不可逃逸。

### 停机进程收敛

`nx_pid1_shutdown_converge()`（`src/pid1/converge.c`）只由 runtime 在**服务全部停止后**调用，把命名空间内仍存活的进程收进停机域：

- 仅 PID 1 可调用；普通进程返回 `NX_ERR_UNSUPPORTED`。
- 先 `kill(-1, SIGSTOP)` 冻结命名空间，再按 systemd `killall` 方式枚举 `/proc`：跳过 PID 1、空 cmdline 的内核线程/僵尸，只对可验证身份的进程发 `SIGTERM`，随后 `SIGCONT` 恢复；只有 `/proc` 不属于当前 PID namespace 时才退回 `kill(-1)`。
- 窗口结束仍有存活进程时按同样方式升级 `SIGSTOP` + `/proc` 枚举 + `SIGKILL` + `SIGCONT`，再用最多 1 秒回收。
- 用 `/proc/1/task/1/children` 判断直接 child 是否清空；只有 `/proc/self/ns/pid` 与 `/proc/1/ns/pid` 是同一 inode 时才信任这份列表，避免嵌套 PID namespace 误读宿主 `/proc/1`。
- `/proc` 不属于当前 PID namespace 时退回有界等待加 `kill(-1, 0)` 存活探测，不据此做信号决策。
- 收敛失败打印 `[shutdown] convergence failed: ...`，但仍继续最终 `sync()` / `reboot()`；`poweroff` 最终由内核清理不可杀进程。
- 这不是 `cgroup.kill`：`init.scope` 可能包含 PID 1 自身，直接 `cgroup.kill` 会连 PID 1 一起杀；停机信号仍走系统级 `killall`，cgroup 负责收养和归属，不负责最终信号目标选择。
- 可见 PID namespace 之外的进程、以及内核线程不在发送范围。

### 启动失败 recovery

`nx_runtime_recovery_step()`（`src/runtime/recovery.c`）按 Dinit 的 boot-failure 语义处理：

- PID 1 下存在 `boot` Unit 时默认启动，`--boot=UNIT` / `--boot=none` 可覆盖；
- boot 在到达 `RUNNING` 前失败、启动请求被拒绝、启动预算内仍为 `STOPPED`，或曾经运行后
  进入 `FAILED`，进入 recovery；
- 进入 recovery 前先 `nx_manager_shutdown()` 取消失败启动留下的全部 Unit，再单独启动
  `recovery` Unit；期间暂停 socket/timer 激活；
- `recovery` 默认取同名 Unit，`--recovery=none` 关闭；没有 recovery 或 recovery 启动失败时
  请求 `poweroff`，不留下 PID 1 空转；
- recovery Unit 退出后不自动重启 boot，也不自动 reboot，操作者通过控制面决定下一步；
- `--recovery-mode=prompt` 可在 host 控制台显示 `e/r/p/h` 菜单，`nx ctl recovery` 提供手动
  入口；两者都只提交请求，实际停/启由 runtime 完成；
- namespace init 不启用自动 recovery，服务停止后仍按容器语义退出。

更完整的配置、状态机和与 Dinit/OpenRC/systemd 的取舍见
[PID 1 启动失败 recovery](pid1-recovery.md)。

### 最终关机动作

`nx_pid1_shutdown_request()`（`src/pid1/shutdown.c`）：

- 仅 PID 1 可调用；普通进程返回 `NX_ERR_UNSUPPORTED`。
- 支持 `poweroff` / `reboot` / `halt`，分别映射 `RB_POWER_OFF` / `RB_AUTOBOOT` / `RB_HALT_SYSTEM`。
- 调用前 runtime 已停止服务、完成命名空间内进程收敛并关闭控制面；该函数只做带超时的 `sync()` 和最终 `reboot()`。
- PID namespace init 不是宿主机 init：即使嵌套 user namespace 给了 `CAP_SYS_BOOT`，也不调用 `reboot()`，只做有界 `sync()` 后返回 `NX_OK`，让 runtime 退出、容器结束；host init 失败时打印原因并 `pause()`，绝不从 PID 1 返回。
- `nx-init` / `nx-runtime` 增加 `--shutdown=poweroff|reboot|halt`；默认 `poweroff`，PID 1 下 SIGINT 在未显式配置时映射为 `reboot`。
- NXIPC/1 增加 `shutdown [poweroff|reboot|halt]`，`nx ctl shutdown` 只提交待停机动作；服务停止与最终动作仍由 runtime/PID 1 完成，不引入第二个关机执行者。

更完整的 systemd / OpenRC 行为对照与取舍见 [PID 1 信号与关机设计](pid1-shutdown.md)。

## 仍未实现

- 孤儿**session 收养**（`init.scope` 成员收养已实现；没有为孤儿建立新的 session ID/控制终端语义）；
- systemd 式 re-exec、SIGRTMIN 特殊目标映射与 watchdog；
- cgroup 控制器委派（`cgroup.subtree_control`）、资源限制/统计；`init.scope` 收养与停机收敛已实现，但不以 `cgroup.kill` 作为最终信号选择；
- `/dev` 设备节点管理与 console 所有权移交；
- boot 尝试次数持久化与连续失败升级策略；
- host init 真实 `reboot()` 路径的生产级验证；普通 CI 不触发真实关机。

## 为什么未实现接口返回失败

“看起来成功”的空实现会让调用方误以为信号转发、僵尸回收或关机协调已经生效，从而在真实 PID 1 场景中静默丢信号、留下僵尸进程或卡住关机。对于仍未实现的能力，入口继续返回 `NX_ERR_UNSUPPORTED`；已实现的能力则在非 PID 1 场景明确拒绝，符合 `docs/environment-detection.md` 中“未实现即未支持”的原则。

## 边界与依赖方向

- 环境检测本身仍然**只读**：检测代码不挂载、不写 `/proc/sys`、不改权限；早期挂载只属于显式的 PID 1 启动路径。
- `pid1` 模块可以依赖 `environment` 与 `common`。
- Service Manager 核心与环境检测模块**不得**依赖 `pid1`，从而保证核心不假设自己永远是 PID 1。
- PID 1 模式下的 namespace / mount / cgroup 处理必须继续走环境检测的只读 API 观察结果，而不是在核心代码里散落容器或发行版特判。

## 测试

- `tests/unit/test_pid1_bootstrap.c` 覆盖挂载计划、显式控制台文件写入、非 PID 1 拒绝 bootstrap、合法与非法阶段转换。
- `tests/unit/test_manager_pid_ownership.c` 覆盖 service、ExecStop、ExecReload 与 instance 的精确 pid 所有权判断。
- `tests/integration/test_real_environment.c` 在真实 PID 1 下 fork 两个子进程：先验证 filter 为 true 的 child 不会被 reaper 偷走，再验证无主 child 被回收且计数为 1；普通进程则验证 reaper 入口返回 `NX_ERR_UNSUPPORTED`。
- `tests/unit/test_nx_init.c` 校验 `nx-init -h` 可用，并验证普通进程启动 `nx-init` 以退出码 2 拒绝、输出明确原因。
- `tests/integration/test_real_environment.c` 校验真实环境下的 PID 1 身份：PID 1 下 bootstrap 进入 `EARLY`（测试显式跳过挂载，避免改变容器挂载表），普通进程下返回 `NX_ERR_UNSUPPORTED` 且阶段不变。
- `tests/integration/test_real_environment.c` 在真实 namespace PID 1 下安装信号所有权，并验证向精确 child 转发 SIGUSR1 后被信号终止；向 PID 1 自身转发被拒绝。
- `tests/integration/test_real_environment.c` 在真实 PID 1 下 fork 一个忽略关闭流程的 child，调用 `nx_pid1_shutdown_converge()` 验证其被终止并回收。
- `tests/unit/test_pid1_control.c` 验证非 PID 1 调用 `nx_pid1_cgroup_scope_setup()` 返回 `NX_ERR_UNSUPPORTED`；真实 cgroup 创建/迁移路径由仓库外宿主机验收覆盖。
- `tests/unit/test_pid1_control.c` 覆盖 shutdown 模式解析、非 PID 1 拒绝、停机收敛非 PID 1 拒绝、信号转发参数校验与精确 pid 转发。
- `tests/integration/test_runtime_recovery.c` 覆盖 Dinit 式 boot failure：失败后停 boot、启动
  recovery、无 recovery 时 fail-closed 到 poweroff、显式 shutdown 不误触发、手动 recovery。
- 真实挂载与 `/dev/console` 行为需要在 PID 1 / 特权容器中验证；普通 CI 只验证计划、错误路径和状态机，不伪造挂载成功。
