# Nexora

Nexora 是一个用 C11 编写的 Service Manager 项目。第一阶段以独立 Service Manager 为核心，同时为未来的 PID 1 模式预留清晰的架构边界。

当前仓库实现了 **环境检测 + PID 1 预留（Issue #1/#3/#4）**，以及 **Service Manager P0/P1（Issue #5）**：生命周期状态机、进程监督、依赖与并行启动、systemd Unit 风格配置子集，**Socket Activation**（TCP/UDP/Unix、IPv4/IPv6、统一的 activation packet/fd plan、多个 socket 关联同一 service、systemd fd3 与 s6 stdin 两种 fd 布局、s6 fdholder 跨进程 store/retrieve、getdump/setdump 状态迁移、单帧多 fd store、s6 access-rules 身份校验（rules 目录与 `-x` CDB 文件）、早期 bind、模板实例与每实例日志），以及 **Timer**（相对触发、完整 OnCalendar 表达式、随机延迟、时钟/时区变化、Persistent、AccuracySec）。P1 其余部分（日志、cgroup 资源限制/统计）尚未实现；进程监督使用 per-service cooperative cgroup containment（见 `docs/service-manager.md`，它不宣称无条件成员边界）。

## 核心原则

- **只读检测**：不挂载文件系统、不修改系统配置、不改变进程权限。
- **不把“没看到”当作“不存在”**：任何结论都必须有证据；证据不足时返回 `Unknown`，而不是猜成 Host。
- **单点失败不影响整体**：每个探针独立，失败只影响对应字段的状态，其余信息照常返回。
- **不区分虚拟化类型**：物理机与 VM 都归入 `Host / Non-container`，不识别 VMware / KVM / QEMU 等。
- **容器内的 PID 1 不是宿主机 PID 1**：两者在模型与 API 上明确分离。
- **未实现即未支持**：PID 1 预留接口返回 `NX_ERR_UNSUPPORTED`，不存在“看起来成功”的空实现。

## 构建与运行

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --parallel
./build/nx-envinfo            # 人类可读的环境报告
./build/nx-envinfo --evidence # 附上每条判断的证据链
./build/nx-core-view          # Service Manager 核心视角：快照、运行模式、能力决策
./build/nx-manager units list  # 列出 Unit；start/run 以前台监督方式运行
./build/nx-activate units     # 先监听 .socket，事件到达后经管理器启动服务
./build/nx-timer units state  # 按 .timer 到期时间经管理器启动服务
ctest --test-dir build --output-on-failure
```

依赖：CMake ≥ 3.16、支持 C11 的编译器（已在 GCC 11 上验证）。无第三方运行时依赖。

## 目录结构

```
include/nexora/common/        status / error / io / evidence 公共层
include/nexora/environment/   detect, host-type, container, runtime, namespace,
                              cgroup, distro, architecture, libc, kernel,
                              init, capabilities, mountinfo, types
include/nexora/pid1/          environment（身份检测）与 bootstrap/signal/
                              reaper/shutdown（预留接口）
include/nexora/core/          核心环境视图与策略（不依赖检测实现）
include/nexora/service/       状态机、进程监督、依赖规划、管理器 API
include/nexora/config/        systemd Unit 风格配置结构
src/service/                  生命周期、监督、调度与停止实现
src/config/                   Unit 文件解析
src/                         对应实现，CLI 在 src/cli/env-report.c、core-view.c、service-manager.c
src/core/                    核心门面：只依赖 common 层
src/adapters/                检测实现 → 核心视图的唯一桥接层
tests/unit/                  纯 parser 与分类逻辑的 fixture 单元测试
tests/integration/           真实环境行为测试 + 缺失证据必须 Unknown 的行为测试
tests/fixtures/              固定证据树（仅用于单元测试，不冒充真实环境）
docs/                        检测策略、证据与限制说明
tools/check-file-size.sh     600 行上限检查
```

## 环境模型

```c
nx_environment env;
nx_environment_detect(&env, NULL); /* NULL = 真实根文件系统 */

env.host.environment;       /* host/non-container | container | unknown */
env.container.type;         /* docker | podman | lxc | lxd | nspawn | other | none | unknown */
env.container.suspected;    /* 有弱证据但不足以定论 */
env.nesting.status;         /* 嵌套只是容器的附加 metadata */
env.runtime.runtime;        /* 运行时；与 orchestration 分开 */
env.runtime.orchestration;  /* kubernetes 不作为运行时 */
env.namespaces;             /* 各 namespace inode、NSpid 层级 */
env.cgroup;                 /* v1 / v2 / hybrid、控制器、作用域深度 */
env.distro / architecture / libc / kernel / init / capabilities;
env.summary;                /* 逐模块结论汇总 */
env.partial;                /* 有探针被拒绝或失败 */
```

每个子模块都带 `status`、`confidence` 与 `evidence`。状态语义：`detected` / `not-detected` / `unknown` / `inaccessible` / `error`。

## 核心环境接口

Service Manager 核心不直接读 `/proc`，也不包含检测头文件：

```c
nx_core_env env;
nx_core_env_init(&env);
nx_core_env_build(&env, nx_core_env_provider_default());  /* 适配层 */

nx_core_execution execution = nx_core_env_execution(&env);   /* host / container / unknown */
nx_core_pid_scope scope = nx_core_env_pid_scope(&env);       /* not-pid1 / namespace-init / host-init */
nx_core_run_mode mode = nx_core_policy_run_mode(&env);       /* host / container / degraded */
nx_core_decision cgroup = nx_core_policy_decide(&env, NX_CORE_CAPABILITY_CGROUP_CONTROL);
```

- 自包含快照（内联缓冲，无指针、无动态内存），构造函数 `nx_core_env_init`，`build` / `refresh` 重采样。
- `UNKNOWN / INACCESSIBLE / ERROR` 原样保留；`stale` 快照与失败采样都不会被判成 HOST。
- 策略只表达能力可用性，不改变任何服务生命周期语义；PID 1 语义恒为 `deny`。
- 依赖方向：`nexora_smcore` 只链接 `nexora_common`；适配层（`src/adapters`）是唯一 import 检测实现的地方，由 `tools/check-core-boundary.sh` 在 CTest 中强制检查。

详细设计见 `docs/core-environment-api.md`。

## Service Manager（P0/P1）

```c
nx_manager mgr;
nx_unit_diag diag;
nx_manager_init(&mgr);
nx_manager_load_dir(&mgr, "units", &diag);
nx_manager_start(&mgr, "web");   /* 含 Requires 闭包，失败不假装成功 */
nx_manager_poll(&mgr, 100);      /* 退出、停止超时、重启定时器 */
nx_manager_stop(&mgr, "web");    /* 先停依赖它的服务 */
```

- 状态机：`stopped → starting → running → stopping → stopped`，异常路径进入 `failed`；长驻服务与 connection handler 共用 `nx_lifecycle` 引擎，状态记录对外不透明，只有 `src/service/state.c` 能写状态。
- 子进程独立进程组；停止先 SIGTERM，超过 `TimeoutStopSec` 后 SIGKILL 整个进程组；未确认退出时保持 `STOPPING` 并保留监督/连接资源，不伪报 `STOPPED`。
- 异步 `nx_manager_poll()` 同样以进程组消失为确认条件：组长退出但组内仍有进程时只发 SIGKILL 并保留监督，后续 poll 确认后才重启或释放实例槽位。
- 支持 `Requires/Wants/After/Before/Conflicts`、环检测、同层并行启动、强依赖失败传播。
- Unit 只支持明确子集，未支持指令直接报错。详细语义与未实现清单见 `docs/service-manager.md`。

Socket Activation：

```ini
# units/web.socket
[Socket]
ListenStream=127.0.0.1:8080
Service=web
```

```bash
./build/nx-activate units
```

监听先建立；连接到达后通过 `nx_manager_start_activation()` 把同一个 packet 交给服务，生命周期仍由
Service Manager 管理。支持 IPv4 TCP/UDP、Unix stream/datagram、同一 service 的多个 socket；
`Accept=yes` 每连接 handler、IPv6、`Handoff=systemd|s6` 与 `MaxConnections` 背压由同一套
`.socket` 实现；`LISTEN_PID` 仍不设置，原因见文档。

- `FdHolder=` + `FdHolderId=`：把 s6 fdholder 早期 bind 的 listener 作为同一 endpoint 集合中的 fd 来源；可与本地 `ListenStream/ListenDatagram` 共存。
- `nx-fdholder serve /run/nexora/fdholder` 运行 fdholder daemon；`nx-fdholder bind ...` 在独立
  进程 bind 后存入 fdholder，实现 s6 风格早期 bind。
- `Accept=yes` + `Service=foo@`：生成受管 `foo@<seq>.service` 实例，支持 `%i`、实例状态、
  per-instance `Restart=`、统一依赖闭包与拓扑调度。
- `LogDirectory=/var/log/nexora/conn`：每个 handler 的 stdout/stderr 写入独立日志文件。

Timer：

```ini
# units/nightly.timer
[Timer]
OnCalendar=daily
Persistent=yes
Unit=backup.service
```

```bash
./build/nx-timer units ./state
```

Timer 只计算到期时间并调用 `nx_manager_start()`；支持 OnBootSec/OnStartupSec/OnActiveSec/
OnUnitActiveSec/OnUnitInactiveSec、多个 OnCalendar、日历范围/列表/步长与星期集合、
RandomizedDelaySec/FixedRandomDelay、OnClockChange/OnTimezoneChange、Persistent stamp 与
AccuracySec。仅支持 `UTC` 命名时区；`WakeSystem=yes` 明确报 unsupported。

## 测试

- 单元测试使用 fixture 树验证解析与分类逻辑（mountinfo、cgroup、os-release、status、environ）。
- `test_real_environment` 对真实机器运行，验证不变量并受 `NX_EXPECTED_ENV` 控制断言：
  - CI 的普通 job 在 runner 上运行；
  - CI 的 `container-behaviour` job 在 runner 上构建，再用 `docker run ubuntu:24.04` 挂载工作区运行，设置 `NX_EXPECTED_ENV=container`。
- `test_missing_evidence` 验证“证据缺失不会被报告成宿主机”。
- `test_core_environment` / `test_core_policy` 只链接核心库，用假 provider 覆盖 host、container、矛盾状态、采样失败与陈旧快照。
- `test_core_adapter` 用默认适配器在真实机器上校验核心视图的跨环境不变量。
- `test_service_state` / `test_unit_config` / `test_dependency` / `test_process` 覆盖状态机、配置子集、依赖图与进程原语。
- `test_service_manager` 用真实 `/bin/sh` 子进程验证启动、停止、崩溃自动重启、启动次数限制、依赖顺序与失败传播、停止超时升级和 `ExecStop`。
- `core_boundary` 检查核心目录没有 import 检测层、没有直接文件系统调用。

## 代码规范

- C11，`-Wall -Wextra -Wpedantic -Wshadow -Wstrict-prototypes -Wmissing-prototypes`，CI 下 `-Werror`。
- **任何手写源文件（.c/.h/测试）不得超过 600 物理行**；`tools/check-file-size.sh` 在 CI 中强制执行，建议控制在 300–450 行。

## 文档

- `docs/environment-detection.md`：检测策略、证据来源、可信度、未知状态与检测限制。
- `docs/core-environment-api.md`：核心接口、数据所有权、初始化顺序、错误处理、策略边界。
- `docs/pid1-reserved.md`：PID 1 边界与未实现接口清单。
- `docs/service-manager.md`：Service Manager P0/P1 状态机、监督、依赖语义、Socket Activation、Timer、配置子集与未实现清单。
