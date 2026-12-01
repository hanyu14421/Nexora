# Nexora

**Nexora** 是一个使用 C11 编写的 Linux Service Manager。项目采用分阶段开发：当前重点是构建独立、可测试的 Service Manager，同时实现环境检测与核心环境抽象，并已具备最小可用的 PID 1 早期启动路径。

> 当前仓库包含环境检测、核心环境视图，以及 Service Manager P0/P1 的部分能力。具体支持范围以本文和各模块设计文档为准；预留接口不代表功能已经实现。

## 项目目标

- 提供独立于 PID 1 的服务管理能力。
- 使用统一生命周期引擎管理服务状态，避免不同模块各自维护冲突状态。
- 以明确的进程监督和退出确认语义管理服务进程。
- 支持依赖调度、Socket Activation 和 Timer。
- 将环境检测与服务管理核心解耦，并在 PID 1 模式下提供最小早期启动能力。
- 通过单元测试、真实子进程测试、静态分析和 Sanitizer 持续验证正确性。

## 当前实现概览

| 模块 | 当前范围 |
|---|---|
| 环境检测 | Host / Container / Unknown 分类，以及容器、namespace、cgroup、发行版、架构、libc、内核和 init 等信息采集 |
| 核心环境 API | 自包含环境快照、provider 适配、运行模式与能力策略 |
| Service Manager | Dinit 式当前/目标状态、事件驱动 job 队列、原生 process/scripted/internal/group、进程监督、依赖关系与并行启动 |
| Unit 配置 | systemd Unit 风格配置子集；不支持的指令应明确报错 |
| 配置检查 | `nx verify` 检查语法与语义（依赖目标、顺序环、Socket/Timer 引用）、批量汇总、稳定退出码；`--fix` 可安全修正大小写/拼写/分隔符等词法问题；详情见 [配置检查](docs/verify.md) |
| 控制面 | `nx ctl` 通过 NXIPC/1 驱动运行中的 `nx-runtime`：`ping`/`list`/`status`/`start`/`stop`/`restart`/`reload`/`shutdown`/`subscribe`；详情见 [Service Manager](docs/service-manager.md) 第 11.6 节 |
| Socket Activation | TCP/UDP、Unix socket、多个 socket 关联服务、连接 handler 和 fd handoff 子集 |
| 日志 | JSON Lines 结构化日志、大小轮转与保留、`nx logs` 过滤查询与 follow，默认读取 runtime 的 `<state>/runtime.log`；详情见 [日志子系统](docs/logging.md) |
| Timer | 相对时间、OnCalendar、随机延迟、持久化触发与时钟变化处理子集 |
| PID 1 | 身份识别、`/proc` `/sys` `/dev` `/run` 早期挂载、`/dev/console` 启动日志、阶段状态机、孤儿回收、信号所有权、最终关机动作、停机进程收敛与 PID 1 `init.scope` 收养；cgroup 资源限制/委派仍预留 |

### 尚未完成的工作

- 日志子系统已支持 Manager 事件与受管服务/实例 stdout/stderr 的结构化记录和查询；`Accept=yes` handler 仍可保留独立原始日志镜像。
- `nx` 已是统一入口，`help`、`verify`、`ctl`、`logs` 与 `env`/`core`/`service`/`socket`/`timer`/`log`/`fdholder` 全部内建；只保留 `nx-runtime` 作为独立守护进程。每个子命令可用 `-h/--help` 查看自己的参数。
- cgroup 资源限制与统计尚未实现。
- PID 1 已支持早期挂载、启动阶段推进、孤儿回收、信号所有权、最终关机动作、停机时的命名空间内进程收敛，以及 systemd 式 `init.scope` 收养；cgroup 资源限制/控制器委派仍属于预留范围。
- Unit 指令、Socket 和 Timer 的支持范围并不等同于完整 systemd 兼容性。
- cgroup containment 使用 per-service cooperative 方式；不宣称在所有环境中都能提供无条件的进程成员边界。
- Timer 目前仅支持文档明确列出的时区与唤醒语义；例如 `WakeSystem=yes` 会明确返回 unsupported。

详细限制见各模块文档。

## 设计原则

### 明确的状态与证据

环境检测遵循以下原则：

- **只读检测**：不挂载文件系统、不修改系统配置、不改变进程权限。
- **证据优先**：证据不足时返回 `Unknown`，不把“没有检测到”推断为“确定不存在”。
- **局部失败隔离**：单个探针失败只影响对应字段，不应抹掉其他有效结果。
- **不推断虚拟化类型**：物理机与 VM 均归入 Host / Non-container，不识别 VMware、KVM、QEMU 等具体虚拟化平台。
- **区分 PID 1 语义**：容器内 namespace PID 1 与宿主机 PID 1 在模型和 API 中分开表达。
- **未实现即不支持**：预留接口明确返回 `NX_ERR_UNSUPPORTED`，不使用空实现伪装成功。

### 核心与检测层解耦

Service Manager 核心环境模块不直接读取 `/proc`，也不依赖环境检测实现。检测结果通过 `src/adapters` 适配到核心环境视图。

- `nexora_smcore` 只依赖公共层 `nexora_common`。
- 适配层是核心环境模块导入检测实现的唯一边界。
- `UNKNOWN`、`INACCESSIBLE` 和 `ERROR` 等状态必须保留，不能默认降级为 Host。
- 核心策略表达能力是否可用，不擅自改变服务生命周期语义。

详见 [核心环境 API](docs/core-environment-api.md)。

## 构建

### 依赖

- Meson 1.1 或更高版本（Ninja 后端）
- 支持 C11 的 C 编译器（GCC 或 Clang）
- 无第三方运行时依赖

### 构建产物

默认构建只生成 **5 个发布二进制**；构建目录额外生成 4 个 Dinit 风格关机命令别名（`poweroff`、`reboot`、`halt`、`shutdown`，均为指向 `nx` 的符号链接），但**默认不安装**，需显式 opt-in：`./configure --enable-install-shutdown-aliases` 或 `meson setup build -Dinstall_shutdown_aliases=true`。

| Nexora | 对应 | 作用 |
|---|---|---|
| `nx-init` | PID 1 入口 | 先执行 PID 1 早期挂载、控制台启动日志与信号所有权，再运行 Service、Socket、Timer、日志与 NXIPC；有序停机、收敛命名空间内剩余进程后按 `--shutdown` 执行最终动作；PID 1 启动时创建 `init.scope` 并收养 root cgroup 中未受管进程；非 PID 1 启动时退出码 2 |
| `nx-runtime` | 普通守护进程 | 事件循环守护进程：Service、Socket、Timer、日志、NXIPC；保留 PID 1 自动检测兼容路径 |
| `nx` | `dinitctl` | 统一控制与查询入口：`ctl`、`verify`、`log`/`logs`、`env`、`core`、`service`、`socket`、`timer`、`fdholder`、`runtime` |
| `nx-check` | `dinit-check` | 只读 Unit 检查，等价于 `nx verify` |
| `nx-monitor` | `dinit-monitor` | 只订阅 runtime 事件流，不接受 start/stop 等生命周期命令 |
| `poweroff` / `reboot` / `halt` / `shutdown` | dinit 的关机命令 | 构建时生成、安装时可选；为指向 `nx` 的符号链接；按 `argv[0]` 路由到 `nx ctl shutdown <action>`，只是 NXIPC/1 客户端，不直接发信号或调用 `reboot(2)`；默认控制 `/run/nexora/control.sock` |

所有模块前端都已经编进 `nx`：默认构建不需要额外程序就能使用 `env`、`core`、`service`、
`socket`、`timer`、`log`、`fdholder`，发布构建和 Debug 构建的功能集合一致。`nx-manager`、
`nx-fdholder`、`nx-log`、`nx-envinfo` 等独立可执行文件只是测试和 `make dev` 使用的薄包装，
用于保留各自的进程身份与旧调用方式；它们不安装。

### 优化与构建类型

- `make` 默认 `MinSizeRel`：`-Os -DNDEBUG`，Linux 上额外加 `-fno-plt`，并保留
  `_FORTIFY_SOURCE=2`。这与 dinit 默认的 `-Os -fno-plt` 优化方向一致。
- `Release` / `MinSizeRel` / `RelWithDebInfo` 默认启用 LTO（`-flto`），对应 dinit Linux
  配置里的 `-flto`；可用 `--disable-lto` 或 `-Db_lto=false` 关闭。
- `make debug` 或 `./configure --build-type=Debug`：使用 `-Og`，保留调试信息，同时满足
  glibc 对 fortify 必须有优化的要求；Debug 不启用 LTO。
- 需要与 dinit 测试一样启用 sanitizer 时，可加
  `./configure --sanitize=address,undefined`，或 Meson 传
  `-Db_sanitize=address,undefined`。默认不启用，避免把 sanitizer 运行时问题混进常规
  发布构建。

### Make / configure

```bash
./configure                 # 默认 MinSizeRel、测试关闭、开发工具关闭
make                        # 构建 5 个发布二进制和 4 个命令别名
make check                  # 构建并运行 unit 测试套件
make check-igr              # 构建并运行 integration 测试套件
make check-scenario         # 构建并运行 scenario 测试套件
make check-all              # 运行全部测试
make dev                    # 额外构建模块诊断前端
make install                # 安装 5 个发布二进制；默认不安装命令别名
```

`./configure` 常用选项：

```bash
./configure --prefix=/usr --build-type=Debug --enable-tests --enable-dev-tools
./configure --sanitize=address,undefined --disable-lto
./configure --enable-install-shutdown-aliases   # 安装 poweroff/reboot/halt/shutdown 别名
```

`make check` / `check-igr` 会自动打开测试；测试额外拉入 `nx-manager`、`nx-fdholder`、
`nx-log`、`nx-envinfo` 四个独立包装程序，其余开发前端仍需 `--enable-dev-tools`。测试与发布
二进制使用同一套 Meson 目标，不维护第二套编译图。

测试套件按 Meson suite 分为 unit / integration / scenario 三层：`make check` 跑 unit，
`make check-igr` 跑 integration，`make check-scenario` 跑跨模块端到端场景，`make check-all`
跑全部 suite。scenario 使用真实 runtime、控制 socket、`nx ctl` 与子进程，验证 unit/integration
无法单独覆盖的跨模块不变量。与 dinit 把多个测试文件聚合成少数几个测试二进制不同，Nexora
保留每个测试文件一个独立测试可执行文件，失败能直接定位到文件和用例。

### 直接使用 Meson

Meson 是实际构建系统，Makefile 和 `configure` 只是薄前端：

```bash
meson setup build --buildtype=debug -Dnx_werror=true -Dtests=true
meson compile -C build -j"$(nproc)"

meson test -C build --suite unit --print-errorlogs
meson test -C build --suite integration --print-errorlogs
meson test -C build --suite scenario --print-errorlogs
meson test -C build --print-errorlogs
```

> 默认 `meson setup build` 使用 `minsize` 且不构建测试；上面的 Debug 配置用于开发。
> 本项目最低要求 Meson 1.1，默认使用 Ninja 后端。
>
> 完整测试建议使用普通用户执行。root 会绕过权限检查，`test_timer_persist_recovery`
> 和 `test_log_rotate` 中的权限拒绝用例会自动 skip；这不是失败。CI 还覆盖 Clang 和
> Ubuntu 22.04/24.04。

构建产物按用途分目录，不再堆在构建根目录：

```text
build/
├── bin/      仅安装的 5 个发布程序和 poweroff/reboot/halt/shutdown 别名
├── tools/    非安装的模块诊断前端与测试包装（nx-manager、nx-fdholder、nx-log、nx-envinfo 等）
├── tests/    unit/、integration/、scenario/、helpers/；fuzz/ 仅 -Dfuzzers=true
└── meson-info/  meson-private/  *.p/
```

`scenario/` 注册 L5 端到端测试。
改变构建布局或选项后使用 `meson setup --reconfigure build`；需要从零开始时用
`meson setup --wipe build`。

可选的静态规则检查：

```bash
bash tools/check-file-size.sh
bash tools/check-core-boundary.sh
```

### 常用程序

发布二进制：

```bash
./build/bin/nx help
./build/bin/nx verify units/
./build/bin/nx verify units/ --fix
./build/bin/nx-check units/

./build/bin/nx-runtime --unit-dir=units --state-dir=units/.nexora-state
# PID 1 场景使用专用入口（要求进程 PID=1）
./build/bin/nx-init --unit-dir=units --state-dir=units/.nexora-state --shutdown=poweroff
./build/bin/nx ctl --control=units/.nexora-state/control.sock list
./build/bin/nx ctl --control=units/.nexora-state/control.sock start web
./build/bin/nx ctl --control=units/.nexora-state/control.sock shutdown poweroff
./build/bin/poweroff --control=units/.nexora-state/control.sock
./build/bin/shutdown -r --control=units/.nexora-state/control.sock
./build/bin/nx-monitor --state-dir=units/.nexora-state --once since=0
./build/bin/nx logs --unit-dir=units -n 20
```

`poweroff`、`reboot`、`halt`、`shutdown` 是 `nx ctl shutdown ...` 的构建别名：`shutdown` 默认 `poweroff`，可用 `-p`/`-r`/`-h` 选择动作；它们只提交 NXIPC/1 请求，由 `nx-runtime`/PID 1 完成实际关机。别名默认连 `/run/nexora/control.sock`，可用 `--control`、`--state-dir`、`--unit-dir` 或 `NEXORA_CONTROL` 覆盖。安装别名需显式 opt-in；目标路径已有非 Nexora 文件或符号链接时安装会拒绝覆盖。

已安装别名可用 `ninja -C build uninstall` 走 Meson 安装日志卸载；该命令会按安装日志移除本次安装的产物，管理员替换过的文件不会被覆盖。

`--shutdown=poweroff|reboot|halt` 只在 PID 1 模式生效，默认 `poweroff`。PID namespace init 不调用宿主机 `reboot()`，同步后退出让容器结束；宿主机 PID 1 失败则停住，绝不以返回的方式让内核 panic。

`--boot=UNIT|none` / `--recovery=UNIT|none` 控制 Dinit 式启动事务：PID 1 下存在 `boot` Unit 时默认启动；存在 `recovery` Unit 时 boot 失败会先停掉已启动服务再进入 recovery。`--recovery-mode=prompt` 在宿主控制台提供 `[e]covery/[r]eboot/[p]oweroff/[h]alt` 菜单；默认 `auto`。没有 recovery 时 fail-closed 为 `poweroff`。namespace init 不自动进入 recovery。详见 [PID 1 启动失败 recovery](docs/pid1-recovery.md)。

模块前端直接由 `nx` 提供，默认构建即可使用，不需要 `make dev`：

```bash
./build/bin/nx env --evidence
./build/bin/nx core
./build/bin/nx service units list
./build/bin/nx socket units
./build/bin/nx timer units state
./build/bin/nx log --file /tmp/nexora.log --unit web --level warn -n 20
./build/bin/nx fdholder --help
```

`make dev` 仍会生成 `nx-envinfo`、`nx-manager`、`nx-activate`、`nx-timer` 等独立包装程序，
便于按旧路径直接调用；这些包装程序不安装。

命令参数和运行前提以对应程序的帮助信息及设计文档为准。

## Service Manager

Service Manager 使用统一生命周期引擎维护服务状态。当前状态流转包括：

```text
stopped -> starting -> running -> stopping -> stopped
                         |
                         v
                       failed
```

主要能力：

- 服务启动、停止、轮询和退出状态管理。
- `Requires`、`Wants`、`After`、`Before`、`Conflicts` 等依赖关系子集。
- 依赖环检测、同层并行启动和强依赖失败传播。
- 独立进程组监督、停止超时升级和重启策略。
- 未确认进程退出时保持监督状态，不提前报告服务已停止。

示例 API：

```c
nx_manager mgr;
nx_unit_diag diag;

nx_manager_init(&mgr);
nx_manager_load_dir(&mgr, "units", &diag);
nx_manager_start(&mgr, "web");
nx_manager_poll(&mgr, 100);
nx_manager_stop(&mgr, "web");
```

状态记录对外不透明，生命周期状态由统一引擎维护；当前实现中只有 `src/service/state.c` 负责写入状态。

`nx-runtime` 会把已准备的 Socket/Timer 注册为 prepared internal 节点，因此 Service 可以 `Requires=web.socket` / `Requires=job.timer` 做启动排序；独立 Manager 没有外部激活引擎，会在计划阶段报缺失。更多语义、配置子集和限制见 [Service Manager 设计文档](docs/service-manager.md)。

## 日志

日志子系统按行输出 JSON 对象（JSON Lines），一条记录一行，便于 `jq`、`grep` 或后续采集工具处理。

```text
{"ts":"2026-11-28T10:00:00.123Z","level":"notice","module":"manager","unit":"web","type":"state","new":"running","phase":"active","result":"ok"}
```

- 已实现：结构化字段、控制字符转义（保证一条记录一个物理行）、按大小轮转与保留份数、并发写入加锁、受管服务/实例 stdout/stderr 按行汇入、`nx logs` 过滤与 follow。
- 未实现：总配额/磁盘剩余空间保护、journal 二进制格式兼容、读取游标持久化、`StandardOutput=`/`StandardError=` 的完整 systemd 取值。

字段表、轮转语义和 `nx logs` 全部参数见 [日志子系统](docs/logging.md)。

## Socket Activation

Socket Activation 负责建立监听端点，并在事件到达时通过 Service Manager 启动对应服务。服务生命周期仍由管理器统一维护。

配置示例：

```ini
# units/web.socket
[Socket]
ListenStream=127.0.0.1:8080
Service=web
```

启动：

```bash
./build/bin/nx socket units
```

当前实现覆盖 TCP/UDP、Unix stream/datagram、多个 socket 关联同一 service，以及文档所列的 connection handler、IPv6、fd handoff 和 fdholder 能力子集。

对于 s6 风格 fdholder，可使用 `nx fdholder serve` 启动 daemon，并通过 `nx fdholder bind` 在独立进程中提前 bind 和保存 listener。

Socket 的配置语义、fd 布局、身份校验和限制见 [Service Manager 设计文档](docs/service-manager.md)。

## Timer

Timer 负责计算触发时间，并通过 Service Manager 启动目标 Unit，不自行维护服务生命周期。

配置示例：

```ini
# units/nightly.timer
[Timer]
OnCalendar=daily
Persistent=yes
Unit=backup.service
```

运行：

```bash
./build/bin/nx timer units ./state
```

当前实现包括相对时间触发、多个 OnCalendar 表达式、日历范围/列表/步长、随机延迟、Persistent stamp、AccuracySec，以及时钟和时区变化处理的已实现子集。

具体支持的时区、唤醒行为和表达式语义见 [Service Manager 设计文档](docs/service-manager.md)。

## 测试与质量验证

仓库包含多层测试：

- **单元测试**：使用固定 fixture 验证解析、分类和状态逻辑。
- **真实环境测试**：在实际运行环境中验证环境检测不变量。
- **缺失证据测试**：验证证据缺失时不会错误报告为 Host。
- **核心策略测试**：使用假 provider 覆盖 Host、Container、矛盾状态、采样失败和陈旧快照。
- **进程与管理器测试**：使用真实子进程验证启动、停止、崩溃重启、超时升级和依赖行为。
- **边界检查**：检查核心环境模块没有越界依赖检测层或直接执行文件系统探测。

测试通过只说明对应测试场景通过，不代表已经证明不存在所有缺陷。静态分析、Sanitizer、压力测试和实际运行验证仍然重要。

## 代码规范

- 使用 C11。
- 编译警告基线包括 `-Wall -Wextra -Wpedantic -Wshadow -Wstrict-prototypes -Wmissing-prototypes`；CI 配置可进一步启用 `-Werror`。
- 手写 C 源文件、头文件和测试文件不超过 **600 行**。
- 使用 `tools/check-file-size.sh` 检查文件行数；建议将文件控制在 300–450 行，避免职责过度集中。
- 使用 `tools/check-gcc-analyzer.sh` 运行 `gcc -O2 -fanalyzer -Werror` 静态分析门禁（仅生产源码；clang-tidy 与 Sanitizer 由 Deep CI 承担）。

## 目录结构

```text
include/nexora/       公共 API 与模块头文件
src/                  各模块实现
  adapters/           检测实现到核心环境视图的适配层
  cli/                命令行程序
  core/               核心环境视图与策略
  log/                结构化日志、格式化与查询
  service/            生命周期、进程监督与调度
  config/             Unit 配置解析
  check/              只读配置检查（语法 + 语义 + 跨 Unit 关系）
tests/
  unit/               单元测试
  integration/        集成与真实环境行为测试
  fuzz/               opt-in libFuzzer 目标与 corpus
  fixtures/           固定测试证据
docs/                 设计、语义、证据与限制说明
tools/                开发和质量检查脚本
```

## 文档索引

- [环境检测策略](docs/environment-detection.md)
- [核心环境 API](docs/core-environment-api.md)
- [PID 1 生命周期边界](docs/pid1-reserved.md)
- [PID 1 信号与关机设计](docs/pid1-shutdown.md)
- [Service Manager 设计与支持范围](docs/service-manager.md)
- [日志子系统](docs/logging.md)
- [配置检查](docs/verify.md)
- [Unit 语法规范](docs/unit-syntax.md)
- [审查发现修复状态（第一轮）](docs/review-fixes.md)
- [第二轮/第三轮审查修复状态](docs/review-round2.md)
- [第二十二节审查修复状态](docs/review-round3.md)
- [第二十三节审查修复状态](docs/review-round4.md)
- [第二十四节审查修复状态](docs/review-round5.md)
- [第二十五节审查修复状态](docs/review-round6.md)
- [第二十六节审查修复状态](docs/review-round7.md)
- [第二十六节补充审查修复状态](docs/review-round8.md)
- [老源码静态分析加固项回迁状态](docs/review-round9.md)
- [第二十七节审查修复状态](docs/review-round10.md)

---

Nexora 仍处于持续开发阶段。功能支持范围、配置语义和未实现项目以仓库中的代码、测试及设计文档为准。


## Fuzz 构建

Fuzz target 是 opt-in 且只支持 Clang：

    CC=clang meson setup build-fuzz --buildtype=debug -Dtests=false -Dfuzzers=true -Db_lto=false
    meson compile -C build-fuzz

同时需 `b_lto=false` 与 `b_sanitize=none`，因为 Fuzz 目标自行启用 ASan/UBSan。
