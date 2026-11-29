# PID 1 早期启动边界

Nexora 目前仍**不是完整的 PID 1**，但已经具备可运行的早期启动路径：身份识别、早期挂载、控制台启动日志和阶段状态机。本文件说明已实现的范围、预留的边界，以及为什么未实现的接口必须失败而不是“空成功”。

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
- 队首是 manager 管理的僵尸时，本轮停止但不改变它；后续轮次继续尝试，不会偷走管理权。
- `nx-runtime` 在 PID 1 下用 `nx_manager_owns_pid()` 作为 filter，覆盖 service、ExecStop/ExecReload helper 和 Accept=yes instance；每轮 `nx_runtime_step()` 后回收无主 child，并在控制台打印 `[reaper] reaped N orphan(s)`。
- 回收失败会打印 `[reaper] reap failed: ...` 并进入有序停机，不静默吞掉错误。

`nx_manager_owns_pid()` 只按精确 pid 判断 manager 是否仍持有 child 记录；它不把进程组里的孙进程当成已管理，因为 manager 只 wait 自己的直接子进程。

## 预留但未实现

| 头文件 | 入口 | 行为 |
| --- | --- | --- |
| `nexora/pid1/signal.h` | `nx_pid1_signal_install` / `nx_pid1_signal_forward_request` | 返回 `NX_ERR_UNSUPPORTED`，不安装 handler |
| `nexora/pid1/shutdown.h` | `nx_pid1_shutdown_request` | 返回 `NX_ERR_UNSUPPORTED`，不做任何关机/重启 |

仍未实现：

- 信号安装、信号转发与孤儿进程**收养**（回收已实现，收养仍未实现）；
- 关机 / 重启协调器、`reboot(2)` 调用与跨服务停机顺序；
- cgroup 委派、`/dev` 设备节点管理与 console 所有权移交；
- 完整 PID 1 生命周期与 host init 场景的生产级验证。

## 为什么未实现接口返回失败

“看起来成功”的空实现会让调用方误以为信号转发、僵尸回收或关机协调已经生效，从而在真实 PID 1 场景中静默丢信号、留下僵尸进程或卡住关机。返回 `NX_ERR_UNSUPPORTED` 使调用方必须显式选择降级路径，符合 `docs/environment-detection.md` 中“未实现即未支持”的原则。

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
- 真实挂载与 `/dev/console` 行为需要在 PID 1 / 特权容器中验证；普通 CI 只验证计划、错误路径和状态机，不伪造挂载成功。
