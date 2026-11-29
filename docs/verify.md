# 配置检查（nx verify）

`nx verify` 默认只读检查 Unit 配置，不启动、不停止、不激活任何服务。显式加 `--fix` 时只改写 Unit 文件的语法拼写；它仍然不创建运行时目录或状态。词法、section、key 与值的正式定义见 [Unit 语法规范](unit-syntax.md)。它读取的解析器与运行时完全相同（`src/config`、`src/activation`、`src/timer`），因此**检查通过的含义就是运行时能解析**，不会出现“检查器接受、管理器拒绝”的漂移。

`Environment=` 与 `WorkingDirectory=` 的变量展开发生在解析期，使用检查进程的环境；未定义变量会让检查失败。这意味着使用宿主环境变量的配置依赖启动环境，建议写成 `${VAR:-default}`。`nx verify` 与运行时使用同一个解析函数，环境相同则结论相同；它不会替服务补默认 `PATH`，默认 PATH 只在 spawn 时注入。

Service 的依赖列表可以写 `db`、`db.service`、`web.socket`、`job.timer`：裸名按 Service 解析，带后缀的 socket/timer 保留后缀并与目录中的对应文件匹配。`nx verify` 只验证这些文件存在、类型一致；`Requires=web.socket` 在 `nx-runtime` 里由 prepared 节点满足，独立 `nx service` 管理器没有外部激活引擎，启动时会报缺失目标。

## 用法

```bash
# 检查一个目录：所有 *.service / *.socket / *.timer 一起检查，含跨 Unit 关系
./build/nx verify units/

# 检查单个文件
./build/nx verify units/web.service

# 供 CI / 脚本使用：一条 JSON 对象一行，最后一行是 summary
./build/nx verify units/ --json

# 把警告也视为失败
./build/nx verify units/ --strict

# 先做安全语法纠错，再按修正后的内容检查
./build/nx verify units/ --fix
```

`--fix` 与 `--json` 不能同时使用：JSON 报告是稳定机器接口，自动改写需要单独的人类可读日志。

`PATH` 可以是目录或文件，可一次给多个。`--all` 额外扫描 `/etc/nexora/system`、`/usr/lib/nexora/system`、`/run/nexora/system`：不存在的目录按跳过处理（stderr 给一条 note），三个都不存在才报错。目录列表可用环境变量 `NX_VERIFY_ALL_DIRS`（冒号分隔）覆盖，测试与自定义安装路径靠它工作；它只是替换列表，不会把检查范围扩大到调用方没要求的地方。

报告上限是 192 条；到达上限后新增的问题只计入 `suppressed`，但**错误/警告/未验证的总数单独累计**，因此截断不会把 error 变成通过，退出码和 `summary:` 始终反映真实总数。

## 安全自动纠错（--fix）

`--fix` 只处理**词法/拼写层**，并且只改动能唯一确定目标的：

- section 名与指令名的大小写，例如 `[service]` → `[Service]`、`execstart` → `ExecStart`；
- 大小写不敏感唯一匹配、或编辑距离为 1 且目标唯一的拼写错误，例如 `[Servce]`、`execstrat`；
- 结构分隔符，例如 `ExecStart: /bin/true` → `ExecStart=/bin/true`、全角 `＝` / `：`；
- UTF-8 BOM、CRLF/CR 行尾。

明确不做的：

- 不补写缺失的 `ExecStart`、不删除重复指令、不修改任何值、不修依赖语义、不猜测未知 key；
- 未知 section 或代码块之后不会沿用上一个 section 的 key 表；
- 读取或写回失败的文件保持原样，其他文件继续修复。

写回采用 `realpath` 后的目标文件 + 同目录临时文件 + `fsync` + `rename` + 父目录 `fsync`，保留原文件权限位；`rename` 只保证原子可见，父目录 `fsync` 成功才把提交推进到崩溃持久化。没有实际改动的文件不会被重写。日志形如：

```
fixed units/web.service:2: directive typo 'execstart' -> ExecStart
fix summary: 3 change(s) in 1 file(s), 0 skipped
```

修复后仍按同一套解析器重新检查；`--fix` 的 I/O 失败也会让退出码为 1。

## 检查分层

| 层 | 内容 | 来源 |
|---|---|---|
| 语法 | section / key=value / 注释 / 未知键 / 重复键 / 非法值 / 行号定位 | 共享 Unit 解析器（与运行时一致） |
| 语义 | 必需指令、类型与属性匹配、依赖目标存在性、顺序环、`Requires`+`Conflicts` 矛盾、Socket/Timer 的 `Service=`/`Unit=` 目标、`WorkingDirectory` 类型、`RestartSec` 与 `Restart=no` 冲突 | `src/check` |
| 未验证（unverified） | 本机无法判定的事实，例如 `ExecStart` 的绝对路径在本机不存在 | `src/check` |

`unverified` **不是通过**：它表示这一项在本环境无法证明，报告单独计数，避免把“没检查”写成“没问题”。

## 已实现 / 部分实现 / 不支持

已实现：

- 语法与语义两层，批量汇总问题（一个文件出错不会中止其他文件的检查）。
- 依赖目标缺失、依赖类型不匹配（`Requires=db.timer` 但目录里只有 `db.service`）、顺序环（`After`/`Before`）、自依赖、`Requires`+`Conflicts` 指向同一 Unit（`db` 与 `db.service` 视为同一目标）。
- 顺序环按**互不相交**的方式报告：每报告一个环，就把环上的节点标记为已处理，继续在同一目录里找其余独立的环；共享节点的多个环用第一条报告代表（避免同一环被重复计数）。
- Socket / Timer 的目标服务存在性；Socket 重复 `Listen` 地址。
- 文本与 JSON Lines 两种输出；稳定退出码。
- 目录级检查完全只读（不产生任何状态文件）。

部分实现（有明确边界）：

- **单个文件内**遇到第一个致命语法错误即停止该文件的后续分析（解析器契约是 fail-fast）；目录级检查仍继续检查其余文件。
- `ExecStart` 只对“首个 token 是绝对路径”的命令做存在性/可执行性检查；shell 管道、相对命令交给运行时。
- 模板 Unit（含 `@`）只做字面匹配，不展开实例。
- 跨 Unit 检查范围是**被检查的那一个目录**（`--all` 时每个系统目录各自成组）；跨目录依赖不在范围内。
- 目录内 Unit 数上限与 Manager 相同（`NX_UNIT_MAX`，默认 32）：超过时报告一条 error，所以“检查通过”也蕴含“运行时装得下”。容量回归测试 `test_check_capacity` 用 33 个 Unit 验证这一条。
- `RestartSec` 只在**显式写在该文件里**时才参与警告判断；等于默认值但未写出的配置不会触发警告。
- 无法判定项一律标 `unverified`，不做猜测。

不支持：

- 不验证运行时环境（能力、namespace、cgroup 实际可用性）。
- 不检查 `ExecStart` 的参数语义与 shell 语法。
- 不验证 Unit 之外的依赖来源（例如由其他目录或运行时注入的 Unit）。

## 退出码

| 码 | 含义 |
|---|---|
| 0 | 没有 error（允许 warning / unverified） |
| 1 | 存在 error；或 `--strict` 下存在 warning |
| 2 | 用法错误（缺少参数、未知选项、既没给路径也没给 `--all`） |

路径不存在时记为一条 error（退出码 1），因为这是使用者必须修正的输入事实。

## 文本输出格式

```
units/web.service:5: [error] Unit: Requires: dependency target has no unit file in this directory (补齐目标 Unit…)
units/old.service: [warning] Service: RestartSec: RestartSec is set while Restart=no makes it inactive
summary: 9 unit file(s), 6 error(s), 1 warning(s), 0 unverified
```

行号来自解析器；语义层无法定位到具体行的发现显示为 `file:` 形式（行号 0）。

## JSON 输出

每个问题一条对象：

```json
{"severity":"error","file":"units/web.service","line":5,"unit":"web","section":"Unit","key":"Requires","message":"dependency target has no unit file in this directory","hint":"补齐目标 Unit，或改用运行时确实提供的名称"}
```

最后一条是汇总：

```json
{"summary":{"files":9,"errors":6,"warnings":1,"unverified":0,"suppressed":0}}
```

`suppressed` 是超出报告上限（192 条）而未存下的条数；非零时文本模式也会打印提示，不会静默截断。

## 与统一入口的关系

`nx` 是统一入口：`help` 与 `verify` 内建，其余子命令（`env`/`core`/`service`/`socket`/`timer`/`log`/`fdholder`/`runtime`）委派给各自模块的前端程序，保留它们原有的参数、输出与退出码。需要独立进程身份或独立部署的常驻组件（manager、runtime、fdholder、log 查询）仍作为单独二进制存在，这是 issue 第 9 节允许的例外。

`nx help` 输出总览；`nx <命令> -h` 由被委派的前端程序打印它自己的帮助。
