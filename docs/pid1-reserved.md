# PID 1 预留边界

当前阶段**不实现完整 PID 1**。本文件说明已实现什么、预留什么，以及为什么预留接口必须失败而不是“空成功”。

## 已实现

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

## 预留但未实现

| 头文件 | 入口 | 行为 |
| --- | --- | --- |
| `nexora/pid1/bootstrap.h` | `nx_pid1_bootstrap` / `nx_pid1_transition` | 返回 `NX_ERR_UNSUPPORTED`，不改变阶段 |
| `nexora/pid1/signal.h` | `nx_pid1_signal_install` / `nx_pid1_signal_forward_request` | 返回 `NX_ERR_UNSUPPORTED`，不安装 handler |
| `nexora/pid1/reaper.h` | `nx_pid1_reaper_start` / `nx_pid1_reap_orphans` | 返回 `NX_ERR_UNSUPPORTED`，`*reaped` 保持不变 |
| `nexora/pid1/shutdown.h` | `nx_pid1_shutdown_request` | 返回 `NX_ERR_UNSUPPORTED`，不做任何关机/重启 |

阶段枚举（`early` → `services` → `running` → `shutdown`）已定义，用于未来实现时对齐边界，但当前不驱动任何启动流程。

## 为什么返回失败

“看起来成功”的空实现会让调用方误以为早期启动、信号转发或僵尸回收已经生效，从而在真实 PID 1 场景中静默丢信号、留下僵尸进程。返回 `NX_ERR_UNSUPPORTED` 使调用方必须显式选择降级路径，符合 `docs/environment-detection.md` 中“未实现即未支持”的原则。

## 边界与依赖方向

- `pid1` 模块可以依赖 `environment` 与 `common`。
- Service Manager 核心与环境检测模块**不得**依赖 `pid1`，从而保证核心不假设自己永远是 PID 1。
- 未来 PID 1 模式下的 namespace / mount / cgroup 处理，必须继续走环境检测的只读 API 观察结果，而不是在核心代码里散落容器或发行版特判。
- 当前不自动 mount `proc` / `sys` / `dev`，不接管孤儿进程，不做信号转发，不执行系统关机或重启。
