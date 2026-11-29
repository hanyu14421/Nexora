# 参考实现对照：dinit / OpenRC / systemd 与 NEXORA Issue #1

对照对象：

- systemd 262.2：`src/basic/virt.c`（`detect_container`）、`src/basic/namespace-util.c`（`namespace_is_init`）、`src/basic/process-util.c`（`getenv_for_pid`）、`src/core/manager.c`（信号与回收）、`src/core/main.c`（启动阶段）
- dinit 0.23：`src/dinit.cc`（`am_system_mgr` / `--container`）、`src/shutdown.cc`
- OpenRC master：`src/librc/librc.c`（`rc_sys` / `detect_container`）、`src/openrc-init/openrc-init.c`（PID 1 信号、回收、关机）

对照基准是 Issue #1 的验收条目，以及 Issue #2 已登记的首轮审查缺陷。结论按“已达成 / 需修正 / 建议补强 / 刻意不照搬”四类给出。

## 1. 顶层三态：Host / Container / Unknown

参考实现的处理：

- systemd 的 `detect_container()` 返回 `VIRTUALIZATION_NONE` 或某个容器类型，没有 UNKNOWN 这一档；无法判定时它退化为 “不是容器”。
- OpenRC 的 `rc_sys()` 返回容器类型或 `NULL`，`NULL` 同时表示“非容器”和“无法判断”，调用方无法区分。
- dinit 完全不做检测：`am_system_mgr = (getpid() == 1)`，再用显式 `--container` 关闭系统管理行为。

我们的实现：`nx_host_type_classify()` 在容器证据为负时，还要求 PID 1 的 `comm`/`environ`、`NSpid` 层级、cgroup 作用域、根挂载全部可正面观察，才给 `NX_EXECUTION_HOST`；任一不可读即 `UNKNOWN`。

结论：**这项我们比三家参考实现都严格，符合 Issue #1 “不得仅凭缺少标记就报宿主机”的要求，保留。** 三家参考实现都不能直接照搬它们的二态结论。

## 2. 容器证据顺序与强度

systemd 的顺序（`detect_container`，从强到弱）：

1. `/proc/vz` + `/proc/bc`（OpenVZ）
2. `/proc/sys/kernel/osrelease` 含 Microsoft/WSL
3. `TracerPid` 指向 `proot`
4. `/run/host/container-manager`（容器管理方主动注入，无需特权）
5. 自己是 PID 1 时读自身 `container=` 环境变量；**空值表示明确的“非容器”**
6. `/run/systemd/container`
7. `getenv_for_pid(1, "container")`，失败（多半缺 `CAP_SYS_PTRACE`）只记日志
8. 标记文件 `/run/.containerenv`、`/.dockerenv`（仅在此前全部无结论时才看）
9. PID namespace 的 inode 不等于初始 inode `0xEFFFFFFC` → `VIRTUALIZATION_CONTAINER_OTHER`
10. 全都没有 → `NONE`

OpenRC 的顺序：显式配置 `rc_sys` 优先（可强制指定），然后 `/proc/cpuinfo`（UML）、`/proc/self/status`（vserver/openvz）、`/proc/1/environ` 的 `container=lxc|rkt|systemd-nspawn|docker`、`/run/.containerenv`、`/.dockerenv`、WSL 特征。

dinit：无。

我们的实现（`nx_container_signals_collect` + `nx_container_classify`）：

1. `/proc/1/environ` 的 `container=`
2. `/run/systemd/container`
3. `/.dockerenv`、`/run/.containerenv`
4. 根挂载 overlay / lowerdir 指向容器存储
5. cgroup 作用域深度
6. `NSpid` 深度

结论与差距：

- **顺序应在 `/run/systemd/container` 之前先看 `/run/host/container-manager`**（systemd 把它放在最高优先级，且它不依赖特权）。我们完全没有这项，属可直接补强的证据源。
- **`/proc/1/environ` 在 systemd 里排在 `/run/systemd/container` 之后**，理由是不需要 `CAP_SYS_PTRACE`。我们目前把它排第一。结论不受影响，但证据优先级与“低成本证据优先”原则不一致，建议调整。
- **空 `container=` 的语义**：systemd 只有在“自己就是 PID 1”时才把空值当作权威的“非容器”；我们连 PID 1 自己都无法区分“缺失”和“空值”。在非 PID 1 场景影响不大，但应当在证据里显式记录 empty，而不是当作 `NOT_FOUND`。
- **标记文件单独成结论**：我们把 `/.dockerenv`、`/run/.containerenv` 计入 `strong`，单个标记即可 `DETECTED`。systemd 也允许单标记判定，但那是在其余证据全部无法给出结论之后的兜底；Issue #2 明确要求“单独的标记文件不得单独确认 Container”。**两者冲突时应服从 Issue #2，把标记降级为类型线索（medium），容器结论需要强证据或两条互证。**
- `container=oci`：systemd 会回退到标记文件检测，仍无则给 `CONTAINER_OTHER`；我们映射到 `NX_CONTAINER_UNKNOWN`，语义上可接受，但会丢掉“确认是容器、只是类型未知”这一层，建议区分 `UNKNOWN` 与 `CONTAINER_OTHER` 的置信度。

## 3. PID namespace 与 PID 1 身份

systemd：`namespace_is_init(NAMESPACE_PID)` 直接 `stat("/proc/self/ns/pid")`，与内核固定常量 `PID_NS_INIT_INO = 0xEFFFFFFC` 比较。`/proc/ns/*` 不存在且 proc 未挂载时返回错误，由调用方按“未知”处理，绝不猜测。`running_in_pidns()` 只是把该结果取反。

OpenRC：`main()` 里 `getpid() != 1` 直接退出；容器内 PID 1 会被当成正常 init 运行，没有 namespace 区分。

dinit：`getpid() == 1` 即 `am_system_mgr`，另有 `--container` 手动关闭系统管理；不检查 namespace。

我们的实现：

- `nx_pid1_identity_detect()`：`getpid() == 1` 且 `NSpid` 深度为 1 → `HOST_INIT`。
- `nx_namespace_detect()`：从 `/proc/self/ns/*` 读出 inode，但与 `/proc/1/ns/*` 比较，未与初始 inode 比较。
- `nx_host_type_classify()`：要求 `self_nspid_depth == 1` 才能判 Host。

结论：**这是最明确的技术差距。** `NSpid` 深度为 1 不能证明处于初始 PID namespace：内核在部分受限/旧版本场景下该字段可能缺失或只反映可见层，Issue #2 也把它列为缺陷。应当引入等价于 `namespace_is_init` 的判断：

- 新增 `nx_namespace_is_init(kind, *result)`：`stat("/proc/self/ns/pid")` 的 inode 与 `0xEFFFFFFC` 比较；
- `getpid()==1` 且 pid ns 为初始 → `HOST_INIT`；否则 `NAMESPACE_INIT`；inode 不可读 → `UNKNOWN`；
- `NSpid` 深度降为辅助证据，只用于嵌套层级和交叉校验；
- Host 判定改成“pid ns 明确为初始命名空间”，不再依赖 `nspid_depth == 1`。

初始 inode 常量是内核 ABI（`PID_NS_INIT_INO`），不是 systemd 私有约定，可以直接采用。缺少 `/proc/self/ns/pid` 时要区分 `ENOENT`（可能是内核未启用 namespace / proc 未挂载 → UNKNOWN）与 `EACCES`（→ INACCESSIBLE）。

## 4. 标记文件不可读的处理

systemd 的 `detect_container_files()` 用 `access(F_OK)`，`errno != ENOENT` 时只打日志继续，等于把“不可读”当“不存在”。OpenRC 的 `access` 同样如此。这正是 Issue #1 明确要求避免的行为。

我们的 `nx_io_exists()` 返回 `bool`，`EACCES` 与 `ENOENT` 同样变成 `false`，因此在权限受限时，标记文件会被当成“不存在”，随后可能被其它证据组合成 `NOT_DETECTED`。**这是实现层面的真实缺陷，与文档声称的 INACCESSIBLE 保留不一致。** 应改为三态探测（存在 / 不存在 / 无法判定），并把不可读计入 `unreadable_probes`。

## 5. 探针统计与部分结果

我们的 `nx_container_signals_collect`：

- `total_probes` 只在 mounts（+2）、cgroup（+1）、nspid（+2）里累加；
- marker 检查、`/proc/1/environ`、`/proc/1/comm` 的探测次数没有计入；
- `nx_collect_pid1_environ` 里维护的局部 `probes` 变量完全没有使用；
- 结论里用 `unreadable_probes/total_probes` 向用户解释“为什么不能判断”，分母因此偏小。

对比 systemd：它给每个证据单独 `log_debug` 与 `errno`，没有聚合分母，但也不会声称一个错误的比例。Issue #2 的“探针不可访问状态与统计一致性”对应的就是这里。建议每个采集函数显式返回 `{probed, unreadable}`，由 `collect` 汇总，不要各函数自行加减。

## 6. 运行时、编排与嵌套

- systemd 有 `container_from_string()` 的固定表，未知 token → `CONTAINER_OTHER`；**不识别 Kubernetes 为容器**，编排属于更高层信息。
- OpenRC 按标记文件直接给运行时类型，不区分编排。
- dinit 无。

我们的实现区分 `runtime` 与 `orchestration`，并对嵌套单独建模（cgroup 深度 + `NSpid`），这部分超出三家参考实现的范围，符合 Issue #1 的“嵌套只是附加 metadata”。保留。

需要修正的是嵌套深度来源：cgroup 作用域深度目前用前缀匹配任意路径组件，`lxc`、`nspawn` 会匹配到 `lxcd`、`nspawn-foo` 这类无关名字，`machine.slice` 更是把 systemd machine slice / VM 当成容器层级（Issue #2 已在修复分支 `fbcd773` 删除，但 main 尚未合并）。建议按已知 scope 名边界匹配（`/docker-<id>.scope`、`/libpod-<id>.scope`、`/system.slice/docker-*.scope`），而不是 `strncmp` 前缀。

## 7. 辅助信息

- 发行版：systemd 用 `/etc/os-release` 的解析器；OpenRC 读 `/etc/rc.conf` 与 `os-release`；我们的 `nx_distro_detect` 走 `os-release`，一致。
- libc：systemd 用编译期宏 + 运行时探测，不按发行版猜；我们同样。保留。
- init：systemd 通过 `comm`/PID 1 特征；OpenRC 读 `rc_sys`；我们维护 `NX_HOST_INIT_NAMES` / `NX_CONTAINER_AGENT_NAMES` 名单。名单法天然不完整，建议把“名单匹配失败”保持为低置信度线索，不要升级为结论（当前实现已是 LOW，保留）。

## 8. PID 1 预留接口

参考实现暴露了当前接口缺的语义：

- **信号**：systemd 阻塞一组信号（`SIGCHLD`、`SIGTERM`、`SIGHUP`、`SIGINT`、`SIGPWR`、`SIGRTMIN+0..29`），用 `signalfd` 接收，并把 `SIGCHLD` 的 `sigaction` 设为 `SA_NOCLDSTOP|SA_RESTART`；dinit 在系统管理模式下 `sigfillset` 全阻塞，且把 `SIGINT` 映射为重启；OpenRC 用自管道把信号转成主循环事件。
  我们的 `nx_pid1_signal_install()` 只有一个无参入口，没有表达“信号集合、掩码所有权、SIGCHLD 语义、信号到动作的映射”。
- **回收**：systemd 先 `waitid(P_ALL, WNOHANG|WNOWAIT)` 窥视（僵尸仍可读 `/proc`），定位 unit 后再 `waitid(P_PID, WEXITED)` 真正回收，`ECHILD` 表示本轮结束；OpenRC 直接 `waitpid(-1, WNOHANG)` 循环并在 `ECHILD` 退出。我们的 `nx_pid1_reap_orphans(size_t *reaped)` 只有计数，没有“窥视/回收两段”、没有区分 `ECHILD`、没有归属信息。
- **关机**：OpenRC 的顺序是 `kill(-1, SIGTERM)` → 至少 0.5s → 最多 3s → `kill(-1, SIGKILL)` → `sync()` → `reboot(cmd)`；dinit 有 `REMAIN/NONE/REBOOT/SOFTREBOOT/HALT/POWEROFF/KEXEC` 与启动失败进入 `recovery` 的策略。我们的 `nx_pid1_shutdown_request(mode, timeout_ms)` 已实现有界收敛、`sync()` 与三种最终动作；Dinit 式 boot-failure recovery 由 runtime 的 `--boot` / `--recovery` / `--recovery-mode=prompt` 承接，`nx ctl recovery` 提供手动入口，不混入 `nx_pid1_shutdown_request()`。
- **bootstrap**：systemd 的早期阶段包含挂载 API 文件系统（`mount_setup_early`）、控制台、hostname、rlimit 保存；dinit 在系统管理模式里接管 `/dev/console`、初始化 cgroup 根、设置信号掩码。我们的 `NX_PID1_STAGE_EARLY` 只是枚举名，没有定义该阶段的责任清单。

现阶段按 Issue #1 “只预留、不实现”的要求，这些都不应实现；但**接口形状应当现在定对**，否则后续实现会被迫改公共 API。建议在 `docs/pid1-reserved.md` 里补一张“阶段责任 + 信号归属 + 关机升级路径”的契约表，接口可以先只加参数、继续返回 `NX_ERR_UNSUPPORTED`。

## 9. 显式覆盖与可测试性

- OpenRC 支持 `rc_sys=` 强制指定，便于特殊部署与测试；dinit 用 `--container` 显式声明模式。
- 我们只有内部 fixture root 注入，没有“运维显式声明”的入口。建议在 CLI/适配层加 `--assume-host|--assume-container`（只影响策略，不写进 `nx_core_env` 的检测事实），并明确它不能覆盖 `UNKNOWN` 的安全语义。这会同时改善容器内 CI 的可控性。

## 10. 不建议照搬的部分

- **systemd 的 VM 检测**：Issue #1 明确不识别虚拟化类型，VM 归 Host；`detect_vm()` 不应引入。
- **systemd / OpenRC 的二态结论**：它们没有 UNKNOWN/INACCESSIBLE/ERROR，照搬会直接违反验收条目。
- **单标记文件定容器**：与 Issue #2 的硬性要求冲突，保留我们的多证据门限（但要把标记降级，见第 2 节）。
- **dinit 的“手动模式即事实”**：可以作为可选覆盖，不能替代检测，也不能让核心据此改变生命周期语义。
- **systemd 的 `machine.slice` 风格 cgroup 判定**：会把 VM/系统切片误判为容器，Issue #2 已确认删除。

## 11. 建议的落地顺序

1. **先修 Issue #3（核心接口）**：改动集中在 `src/core/*`，不触碰检测事实，风险最低，且它是 API 验收阻塞项。
2. **再修检测层 G1/G2/G3/G4**（PID namespace inode、标记降级、三态存在性、探针统计），与 Issue #2 的复选框逐条对应，并补 fixture 回归。
3. 合并 `fix/first-review-ci-matrix` 的 `fbcd773` 与 cgroup 前缀修正，避免 main 继续保留 `machine.slice`。
4. 最后再讨论 `/run/host/container-manager`、OpenVZ/WSL、`container=oci` 这类“补强项”，它们不阻塞验收。

## 12. 参考实现对照速查

- 容器判定优先级与空 `container=` 语义：systemd `src/basic/virt.c:636-782`
- PID namespace 初始 inode：`src/basic/namespace-util.c:508-536`、`src/include/uapi/linux/nsfs.h:51`
- 读取 PID 1 环境：`src/basic/process-util.c:938` 起
- PID 1 信号集合：`src/core/manager.c:521-614`
- 子进程窥视与回收：`src/core/manager.c:3180-3260`
- systemd 启动阶段：`src/core/main.c` 的 `initialize_runtime` / `manager_startup` / `manager_loop`
- OpenRC 容器与虚拟化判定：`src/librc/librc.c:228-370`
- OpenRC PID 1 主循环、回收与关机：`src/openrc-init/openrc-init.c:100-330`
- dinit 系统管理模式与 `--container`：`src/dinit.cc:270-300`、`473-530`、`700-760`
