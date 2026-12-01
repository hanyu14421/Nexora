# Unit 语法规范

Nexora 使用 systemd 风格的 INI 结构，但这份文档定义的是 **Nexora 自己的正式语法**。它与 systemd 的相似性只到 section / `Key=Value` / 整行注释这一层；不支持的 systemd 指令不会被忽略，也不会被当作兼容实现的一部分。

## 1. 文件与编码

- Unit 文件按 UTF-8 文本读取，最大 32 KiB；读取到的实际字节长度贯穿解析，不用 `strlen()` 重新推导。
- 输入必须是严格合法的 UTF-8：拒绝非法 continuation byte、截断序列、overlong encoding、UTF-16 surrogate 和大于 U+10FFFF 的编码。
- 文件开头允许一个 UTF-8 BOM；BOM 只出现在字节 0，其他位置的 BOM 属于普通字符并会被语法检查拒绝。
- 接受 LF 与 CRLF 换行。只有紧跟在 LF 前的 CR 属于 CRLF；裸 CR、行内 CR 和文件末尾单独 CR 都是语法错误，不会被截断或静默转换。
- 不支持反斜杠续行；一条指令必须在一行内结束。
- 行内注释不支持。`#` 或 `;` 只有在整行第一个非空白字符位置才是注释。
- 文件中的 NUL、除制表符外的控制字符、DEL 都是语法错误；嵌入 NUL 不会被当作字符串结束而放过后续字节。

## 2. 词法结构

```
file        = { line } ;
line        = blank | comment | section | directive ;
blank       = { " " | "\t" }, [ "\r" ], "\n" ;
comment     = { " " | "\t" }, ( "#" | ";" ), { any-char }, [ "\r" ], "\n" ;
section     = { " " | "\t" }, "[", section-name, "]", { " " | "\t" }, [ "\r" ], "\n" ;
directive   = { " " | "\t" }, key, { " " | "\t" }, "=",
              { " " | "\t" }, value, { " " | "\t" }, [ "\r" ], "\n" ;
section-name= ( alpha | digit | "_" )+ ;
key         = ( alpha | "_" ), { alpha | digit | "_" } ;
value       = { printable-utf8 | "\t" } ;
```

约束：

- section 名、key 大小写敏感。
- section 名不能为空，不能含空格、`-` 或其他符号；中文/非 ASCII 字符不接受。
- key 必须以字母或 `_` 开头，后续只能是字母、数字、`_`；`Bad Key`、`1Key`、`Key-Name` 都是语法错误。
- key/value 两侧的空白会被去掉；value 中间的空白原样保留。
- value 最长 511 字节；key 最长 63 字节；section 名最长 15 字节。
- 空 value 是否合法由具体指令决定，语法层只保证它是一行合法的 `Key=`。
- 同一个 section 可以再次出现；再次出现后，后续指令继续归入该 section。重复的标量指令仍按类型规则报错。
- 指令出现在第一个 section 之前是语法错误。
- 未知 section、未知 key 一律解析失败，不做静默忽略。

## 3. 支持的 section

| 文件类型 | Section | 说明 |
|---|---|---|
| `*.service` | `[Unit]`、`[Service]`、`[Lifecycle]` | `[Lifecycle]` 是 Nexora 原生生命周期声明 |
| `*.socket` | `[Unit]`、`[Socket]` | Socket Activation |
| `*.timer` | `[Unit]`、`[Timer]` | Timer；`[Unit]` 支持 Description 与五种依赖列表 |
| `*.target` | `[Unit]`、`[Target]`、`[Install]` | 分组节点；`[Target]` 不允许指令，`[Install]` 仅兼容解析、不生成 enable 链接 |

文件后缀与 Unit 类型必须一致。`*.service` 目录加载只接受 service；Socket/Timer/Target 由各自的加载器读取，并共享同一套词法层。Service、Socket、Timer、Target 的 `[Unit]` 都支持
`Description`、`Requires`、`Wants`、`After`、`Before`、`Conflicts`；Timer 的依赖会随 prepared 节点进入 Manager 依赖图。

## 4. 值的语义

Nexora **不在词法层做引号或反斜杠解码**。value 是字面文本：

- `ExecStart` 会原样交给 `/bin/sh -c`，因此其中的单引号、双引号、反斜杠、管道、分号由 shell 解释；Nexora 不会先剥掉一层引号。
- `EnvironmentFile=` 只接受绝对路径；`-` 前缀表示文件不存在时忽略。文件按行读取 `KEY=VALUE`，空行和整行 `#` 注释忽略，不做引号或 shell 展开；文件条目低于显式 `Environment=`，同名 key 由后者覆盖。`Environment=`、`WorkingDirectory=` 的 value 做**受控变量展开**：解析期识别 `$NAME`、`${NAME}`、`${NAME:-default}` 和 `$$`，其余字符保持字面；不做命令替换、反引号求值或递归展开。包含引号仍会被拒绝（见 `docs/service-manager.md`）。
- 展开按行序进行：`Environment` 中后出现的 value 可以引用本 Unit 前面已经展开的条目，重复 key 以后出现者为准；不能前向引用后面才声明的条目。`PATH` 是特例：此前已有 `Environment=PATH=...`（包括空值）时引用该值，否则引用 `NX_DEFAULT_PATH`，不读取 Manager 的 PATH；其他变量在 Unit 条目未命中时才查解析进程环境。不做递归展开；未定义且没有 `:-default` 的变量是解析错误。
- 路径、监听地址、依赖名不做引号解码。需要空格时，由对应指令自己的语法决定（例如 `Environment` 只取第一个 `=` 之后的全部文本）。
- 因此“systemd 的带引号 value”在 Nexora 里不保证等价：引用 systemd 配置时，不能假设 `"` 或 `\"` 会被解码。

## 5. 规范拼写与自动纠错

section 名和指令名区分大小写：`[Service]`、`ExecStart` 是规范写法。`nx verify --fix` 只会把
大小写不敏感唯一匹配、或编辑距离为 1 且目标唯一的 section/指令名改成规范写法，同时修正
`:` 分隔符、全角 `＝`/`：`、BOM 和 CRLF。它不会补指令、删重复项或修改值；语义修复仍由人处理。

## 6. 重复与默认值

- 标量指令（`Description`、`ExecStart`、`Restart`、`Service`、`Backlog` 等）重复出现即错误；不会“后者覆盖前者”。
- 列表指令（`Requires`、`Wants`、`After`、`Before`、`Conflicts`）可以重复出现，条目累加；单个列表最多 8 项，同一列表内重复条目错误。
- `ListenStream` / `ListenDatagram` 可以重复；同一 Unit 内同一类型、同一地址重复错误；每类最多 4 条。
- Timer 的触发指令可以重复，总触发数最多 16 个，其中 `OnCalendar` 最多 8 个。
- 未写出的指令使用类型默认值；显式写出的值与默认值相同，仍算“显式出现”，语义检查可以据此发出警告（例如 `Restart=no` + `RestartSec=`）。

## 7. 跨 Unit 引用与联动

Unit 名称有两种写法：

- 不带后缀的 `db` 总是表示 `db.service`。
- 带后缀的 `web.socket`、`job.timer`、`bundle.target` 保留后缀，不会退化成同名 Service。
- Service、Socket、Timer、Target 的 `[Unit]` 依赖列表都可以指向这四种 Unit；Timer 的依赖随其 prepared 节点生效，而不是只在 `nx verify` 中做静态检查。

在 `nx-runtime` 中，Socket 和 Timer 先于任何 Service 由 `nx_activation_prepare()` / `nx_timers_start()` 准备：listener 已绑定，timer 已装载。Manager 把这些外部 Unit 注册为 **prepared internal 节点**，因此依赖图可以承载它们，而不需要 Manager 自己 bind socket 或 arm timer。

- Service 的 `Requires` / `Wants` / `After` / `Before` / `Conflicts` 可以指向 Service、Socket、Timer 或 Target：
  - `Requires=db` / `Requires=db.service` → `db`
  - `Requires=web.socket` → `web.socket`
  - `Requires=job.timer` → `job.timer`
  - `Requires=bundle.target` → `bundle.target`
- 对 Socket/Timer 的依赖是**就绪屏障**：prepared 节点在依赖层中先达到 `RUNNING`，然后依赖方 Service 才启动。Socket 的实际 listener 在 runtime 启动时已经准备好，不是在这条依赖触发时才 bind。
- 停止 Service 时，prepared 节点按普通内部 Unit 释放：节点回到 `STOPPED`，但 Socket/Timer 的 runtime 所有权不变，listener 仍由 `nx_activation` 持有，timer 仍由 `nx_timers` 调度。它们是 runtime 级资源，不会因为某个 Service 停止而关闭。
- 只有 `nx-runtime` 注册 prepared 节点。直接用 `nx_manager_load_dir()` 的独立 Manager/`nx service` 场景没有外部激活引擎，`Requires=web.socket` 会在启动计划里报缺失目标；`nx verify` 只验证文件存在性，不声称独立 Manager 能拉起 Socket。
- Socket 的 `Service=web` / `web.service` 与 Timer 的 `Unit=backup` / `backup.service` 仍然只指向 Service；`Service=` / `Unit=` 不能指向 `.socket` 或 `.timer`。
- 因此跨类型连接有两个方向：
  1. **Socket/Timer → Service**：激活/定时事件提交启动请求。
  2. **Service → Socket/Timer**：Service 依赖 prepared 节点做启动排序，不取得 listener 所有权。

## 8. 语法检查与运行时一致性

`nx verify` 与运行时使用同一组解析器：

- 语法层拒绝的配置，`nx verify` 报 `error`，运行时同样拒绝。
- `nx verify` 的目录级检查使用与运行时相同的名称规范化规则；所以 `Requires=db.service` 在检查器和 Manager 中都解析为 `db`。
- `nx verify` 的目录级检查验证两个方向：Service/Socket/Timer/Target 依赖里的显式 `.socket`/`.timer`/`.target` 目标存在，以及 Socket/Timer 的 `Service=`/`Unit=` 目标 Service 存在；运行时 `validate_links()` 再次验证 Socket/Timer → Service，Service → prepared 节点则在启动计划中验证。
- `nx verify` 支持 `.service`、`.socket`、`.timer`、`.target` 单文件与目录检查；依赖身份保留类型后缀，`foo` 依赖 `foo.socket` 不会被误判为自依赖。
- 语法检查只读：不创建状态目录、不绑定 socket、不启动进程。

## 9. 版本演进

- 新增 section 或 key 必须同时更新本文档、对应类型解析器和 `nx verify` 的语义规则；未实现的 systemd 指令继续是硬错误。
- 不引入“忽略未知指令”的兼容开关：这会破坏“检查通过即运行时接受”的契约。
- 如果未来需要兼容 systemd 的 quote/escape 语义，应作为显式的新值语法版本引入，并在本文档记录差异；不能只改某个 key 的解码而让不同指令采用不同规则。
