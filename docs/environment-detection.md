# 环境检测设计说明（Issue #1）

本文说明 Nexora 如何判断当前进程的执行环境、用了哪些证据、各状态的含义，以及刻意不做什么。

## 1. 结论模型

顶层只有一个字段回答“在什么环境里”：

| 取值 | 含义 | 成立条件 |
| --- | --- | --- |
| `host/non-container` | 宿主机 / 非容器（含运行在 VM 内的 Linux） | 容器证据为负 **且** 可正面观察到宿主机特征 |
| `container` | 已确认处于容器 | 至少一条强证据成立 |
| `unknown` | 无法可靠判断 | 证据不足、权限受限、证据冲突 |

容器嵌套、运行时、编排环境都是 `container` 的附加 metadata，不与顶层并列。

单项探针的状态：`detected`（确认存在）、`not-detected`（在当前可观察范围内没发现）、`unknown`（判断不了）、`inaccessible`（被权限或环境挡住）、`error`（探针自身失败）。`not-detected` 永远不等于“绝对不存在”。

## 2. 证据来源

### 2.1 容器存在性

强证据（任一条成立即可判定存在容器）：

- `/proc/1/environ` 中的 `container=` 标记（只读 PID 1 的环境，**不读当前进程自己的环境变量**）；
- `/run/systemd/container` 文件内容；
- `/proc/self/ns/pid` 的 inode 不等于初始 PID namespace inode `0xEFFFFFFC`；
- overlay 根文件系统的 `lowerdir` 指向容器/沙箱存储（`/var/lib/docker`、`/var/lib/containerd`、`/run/kata-containers` 等）。

`/.dockerenv`、`/run/.containerenv` **只是类型线索，不是强证据**：单个标记文件不能单独确认 Container。

弱证据（需要两条以上互相印证，单条只记 `unknown` 并置 `suspected`）：

- 根文件系统是 overlay（但 lowerdir 未指向容器存储）；
- 根文件系统是 `virtiofs` / `9p`（沙箱风格虚拟根）；
- mount 表里出现容器存储路径；
- `/.dockerenv`、`/run/.containerenv` 标记文件（仅类型线索）；
- cgroup 路径里出现运行时作用域；
- PID 1 进程是 tini / dumb-init / catatonit / pause 等容器监督进程；
- `NSpid` 层级 > 1，但仅在 `/proc/self/ns/pid` 不可读时作为回退证据。

负结论的条件（全部满足才允许 `not-detected`）：

- 所有容器探针都可读（没有 `inaccessible`）；
- `/proc/1/environ` 与 `/proc/1/comm` 可读，且没有 `container=`；
- `/proc/self/ns/pid` 可读且 inode 等于初始命名空间 inode `0xEFFFFFFC`；
- 根文件系统不是 overlay / virtiofs / 沙箱存储。

只要有一条不满足，结果是 `unknown`，而不是 `host`。

### 2.2 容器类型与运行时

- 容器类型：优先 PID 1 的 `container=`，其次 `/run/systemd/container`，再次标记文件（`/.dockerenv` → docker，`/run/.containerenv` → podman）；都没有则 `unknown-container`。
- 运行时：独立模块，综合 `container=` / `/run/systemd/container` 令牌、cgroup 路径（`docker`、`libpod`、`containerd`、`cri-containerd`、`crio`、`lxc`、`nspawn`、`kubepods`）与运行库存储线索；单一标记文件只给 `low` 置信度。
- Kubernetes 只作为 orchestration 识别：`/proc/1/environ` 的 `KUBERNETES_SERVICE_HOST`、`/var/run/secrets/kubernetes.io/serviceaccount/token`。Kubernetes 永远不会被当成容器运行时。

### 2.3 Namespace

读取 `/proc/self/ns/{pid,mnt,user,net,uts,ipc,cgroup,time}` 的 inode，并尝试与 `/proc/1/ns/*` 对比。`/proc/1` 不可读时保留 `inaccessible`，不推断。

PID namespace 身份以 `/proc/self/ns/pid` 的 inode 为准：等于 `0xEFFFFFFC`（`PID_NS_INIT_INO`）表示初始 PID namespace，否则为隔离命名空间；系统调用失败时保留 `inaccessible`/`unknown`。`NSpid` 层级只作交叉校验与嵌套层级线索，不能单独证明“处于初始命名空间”。`pid_isolated` 由 inode 结论决定，inode 不可读时才回退到 `NSpid > 1` 并降级置信度。

mount namespace 隔离无法从容器内部证明，只有根挂载呈现容器风格（overlay + 容器存储）时才报告 `detected`，否则 `unknown`。

### 2.4 cgroup

- 版本：`/proc/self/mountinfo` 中出现 `cgroup2` / `cgroup` 挂载 → v2 / v1；两者都有 → hybrid。
- 挂载发现：mountinfo 字段按八进制转义解码；tokenizer 跳过 `\040` 等转义序列，不会把转义空格拆成新字段，
  超长记录整行跳过而不是解析前缀；最多各保存 16 个 cgroup2 mountpoint/root 与 v1
  挂载；超容量置 `v2_mount_overflow` / `v1_mount_overflow`，self 条目超容量置
  `v1_self_overflow`，控制器或 self 字段超长置 `controller_field_truncated` /
  `self_field_truncated`。缺失换行、超长行、字段不足或非法转义会标记 `mountinfo_truncated` /
  `mountinfo_malformed`，不会把截断记录当成有效挂载；任一不完整标志都让整体状态成为
  `error` 并跳过 v2 capability 探测。
- 输入完整性：读取层 `nx_io_read_file_ex()` 会在缓冲区填满后多读一字节确认 EOF；总文件超过
  4 KiB（self cgroup）或 16 KiB（mountinfo）时分别置 `self_input_truncated` /
  `mountinfo_input_truncated`，跳过对应解析并把整体状态置为 `error`，不把前缀当成完整发现结果。
  self cgroup 单行超过 512 字节时置 `self_line_truncated` 并跳过该行；缺少冒号、空 path
  或完全不可解析置 `self_malformed`，最后一条记录没有换行置 `self_no_final_newline`。
  这些标志都让整体状态为 `error`，不会因“挂载可见”就返回 DETECTED，也不会把部分成员关系
  当成完整 discovery。
- v1 层级：`/proc/self/cgroup` 的每条 v1 行保存独立 path 与控制器列表，不折叠成单一合成路径；
  `v1_self_stored` / `v1_mount_stored` 与计数分开，`mounted_v1` 只表示当前 mount namespace 可见，
  不代表 v1 containment 可运行。
- v1 关联：每条 v1 self 记录按“mount root 是 self path 祖先 + 控制器集合关系”匹配可见 v1
  mount。关系分为 `exact`、`mount_subset`（mount 声明的控制器少于 self）、`self_subset`
  （mount 多出控制器）、`partial`（仅部分交集）与 `none`；不再用一个 overlap 布尔折叠部分
  匹配。按 `exact > self_subset > mount_subset > partial` 保留**最佳**匹配及对应 mount，
  `match_count` 记录全部匹配 mount 数（0/1/many）。控制器名或 mount 可见本身不构成匹配证明；
  不匹配时保持 false，不用默认 mount 兜底。
- mount root 约束：mount root 必须是 self path 的**路径组件祖先**（`/x` 不匹配 `/xy`），
  否则不拼接 base，避免在无关子树伪造路径。只有 self 自报 `0::` unified 层级时才探测 v2；
  hybrid 中 v1 self path 不会被当作 v2 self path。
- 共享消费者：`nx_cgroup_discover_v2_bases()` 与 `nx_cgroup_detect()` 使用同一份 self-cgroup +
  mountinfo 映射；`container.c` 的 scope、`runtime.c` 的容器 runtime 识别都消费 detect 结果，
  不再独立解析 `/proc/self/cgroup`。runtime 识别要求完整路径组件（`docker` / `libpod` /
  `containerd` / `cri-containerd` / `crio` / `lxc` / `nspawn` / `kubepods`）或 `-`/`.` 边界，
  `mydockerproxy` 不会误报；v2 与全部 v1 path 都参与深度和 runtime 判断。
- 控制器：遍历最多 16 个 cgroup2 候选，按 unified self path + mount root/mountpoint 组合后同时验证
  `<candidate>/cgroup.controllers` 与 `<candidate>/cgroup.procs`；只有两者都可读才接受该候选、
  置 `controllers_inherited` / `v2_procs_visible` 并记录 `v2_selected_base`。controllers 可读但
  procs 不可读的候选会被跳过，后续候选仍会继续验证；不再硬编码 `/sys/fs/cgroup`。
- 能力状态：`v1_runtime` 当前固定 `unsupported`（无自动 v1 containment backend）；显式 `RunInCgroup=` 的 dinit 式放置是独立的有限路径，经同一 mountinfo/mount-root 映射选择单 hierarchy，不改变该能力结论；`v2_runtime` 在
  controllers + procs 都可读时为 `accessible`，有 v2 证据但候选都不可用为 `unavailable`，
  无 v2 证据为 `unknown`。`accessible` 只证明文件可见，不证明 create/attach/cleanup 被允许，
  因此不会置为 `available`；`not-run` 保留给需要真实 namespace/容器行为验证的场景。
- 作用域深度：取 self v2 path 与全部 v1 path 的最大深度，按完整路径组件识别
  （`docker-<id>.scope`、`/docker/<id>`、`libpod-*` 等）；`kubepods` 只在完整组件或 `/`/`.`
  边界时计数，`kubepodsfoo`、`kubepods-helper` 不算。深度 ≥ 2 是嵌套线索。
- hybrid runtime：v2 的 Kubernetes 路径只产生 `UNKNOWN` 提示，不终止扫描；继续检查全部 v1
  path，找到 Docker/Podman/containerd/CRI-O/LXC 等具体 token 时以具体 runtime 为准，只有所有
  路径都没有具体 token 才保留 `UNKNOWN`。
- 策略：probe 只到 `DETECTED` 时 `CGROUP_CONTROL` 返回 `UNSURE`，不把“挂载可见”当成控制权限；
  只有未来真实 operation probe 才可能升级为 `ALLOW`。

### 2.5 发行版 / 架构 / libc / 内核 / Init

- 发行版：只读 `/etc/os-release`、`/usr/lib/os-release`，取 `ID`、`NAME`、`VERSION_ID`、`VERSION_CODENAME`、`PRETTY_NAME`；不按包管理器或内核特征猜发行版。
- 架构：`uname -m` 归一化到 `x86_64 / i686 / aarch64 / arm / riscv64 / ppc64le / s390x / loongarch64`，位数取指针宽度；未识别机器保留原始字符串并返回 `unknown`。
- libc：编译期宏确定 glibc 类型与版本；非 glibc 构建再探测 `ld-musl-*` 动态加载器；**不用发行版名称推断 libc**。
- 内核：`uname` 的 release/version；release 只在能被 `major.minor[.patch]` 解析时给出数字版本。
- Init：读 `/proc/1/comm` 与 `/proc/1/exe`。已确认容器时，报告的是容器 PID namespace 的 init，明确标注“宿主机 init 不可观察”，绝不把容器内 PID 1 当作宿主机 init。

### 2.6 身份与 capabilities

从 `/proc/self/status` 读取 `Uid` / `Gid` 真实与有效 ID，以及 `CapEff` / `CapPrm` / `CapBnd` 位图，并按能力名解码有效能力。能力只是事实，不作为权限授权或安全边界使用。

## 3. 宿主机判定

容器证据为负之后，还要正面满足以下全部条件：

1. `/proc/1/comm`、`/proc/self/status` 可读；
2. `/proc/1/environ` 可读且没有 `container=`；
3. `/proc/self/ns/pid` 的 inode 等于 `0xEFFFFFFC`；
4. 当前 cgroup 路径没有运行时作用域；
5. 根文件系统不是 overlay / virtiofs，mount 表没有容器存储路径；
6. PID 1 不是容器监督进程。

全部满足才返回 `host/non-container`（PID 1 是 systemd/init 等系统 init 时置信度 `high`，否则 `medium`）。任一条件无法观察 → `unknown`。这就是“容器内无法判断宿主机类型时返回 Unknown、不误报裸机”的实现方式。

## 4. 嵌套

- cgroup 作用域深度 ≥ 2 或 `NSpid` 层级 ≥ 3 时可确认嵌套，`observed_depth` 记录可观察到的层数；
- 只看到一层时，父层不可观察 → `unknown`，`nested=false`、`depth_known=false`；
- 嵌套永远只是 `container` 的 metadata。

## 5. PID 1 早期启动

- 已实现：`nx_pid1_identity_detect()`，区分“普通进程”“隔离 PID namespace 的 PID 1”“初始 PID namespace 的 PID 1”，并给出 `host_pid1_observable`。
- 已实现：专用 `nx-init` 发布二进制；PID 1 早期启动包括 `/proc`、`/sys`、`/dev`、`/run` 的幂等挂载，`/dev/console` 优先的启动日志，以及 `NONE → EARLY → SERVICES → RUNNING → SHUTDOWN` 阶段状态机。普通进程调用 bootstrap 仍返回 `NX_ERR_UNSUPPORTED`。
- 已实现：PID 1 孤儿回收，使用 Service Manager 的精确 pid 所有权过滤，避免偷走受管子进程。
- 预留（返回 `NX_ERR_UNSUPPORTED`，见 `docs/pid1-reserved.md`）：信号安装与转发、孤儿进程收养、关机与重启协调。
- 依赖方向：`pid1` 可以依赖 `environment`、`common`；`environment` 与 Service Manager 核心不得依赖 `pid1`。
- 环境检测本身仍然只读；挂载只发生在显式的 PID 1 启动路径，不会因为执行 `nx env` 而改变系统。

## 6. 安全与限制

- 全部探针只读；不 mount、不写 `/proc/sys`、不改权限。
- 不提供沙箱或安全隔离能力，环境识别结果不能作为安全边界。
- 容器内无法观察宿主层：不推断宿主是物理机还是 VM，不推断宿主 cgroup/namespace。
- `NSpid` 缺失、`/proc/1` 受限、`/proc/self/ns/pid` 不可读、fixture 被伪造时，结论降级为 `unknown`，并保留证据来源。
- 标记文件不可读（`EACCES`）会记录为 `inaccessible` 并计入不可读探针，不会被当成“文件不存在”。
- 伪造的 `/.dockerenv` 最多把容器类型引向 docker（低置信度），不能单独改变“是否处于容器”的结论。

## 7. 测试策略

- 单元测试用 fixture 固定证据树：mountinfo 的各种根挂载、cgroup v1/v2/hybrid、os-release（含缺 `ID`）、status（含 `NSpid`、CapEff）、NUL 分隔的 environ。
- 行为测试用真实机器：`test_real_environment` 校验顶层一致性（容器确认 ⇒ 顶层为 container；host ⇒ 容器证据为负）、辅助信息、PID 1 身份，以及普通进程调用 PID 1 bootstrap 必须返回 `NX_ERR_UNSUPPORTED`。
- PID 1 单元测试用固定挂载计划与控制台临时文件验证逻辑；真实挂载和 `/dev/console` 需要 PID 1 / 特权环境，不在普通 CI 中伪造成功。
- CI 中真实容器验证：`container-behaviour` job 在 runner 上构建，再用 `docker run ubuntu:24.04` 挂载工作区运行 `NX_EXPECTED_ENV=container` 的行为测试与完整测试集；fixture 测试不冒充真实环境。
- 本仓库开发环境（Kata 沙箱）实测：根为 overlay 且 lowerdir 指向 `/run/kata-containers`，PID 1 为 `dumb-init`，`/proc/1/environ` 拒绝访问；检测结果为 `container`（`unknown-container`，置信度 high），运行时未知，宿主判定的关键输入不可读，因此不会被误报成 host。
