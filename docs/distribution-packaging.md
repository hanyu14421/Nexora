# 发行版打包与安装集成

本文定义 Nexora 原生 Unit 的安装接口，以及不把 Nexora 当作 PID 1 时，发行版如何让
`nx-runtime` 由宿主 init 监督。它不是 systemd Unit、OpenRC 脚本、runit 服务目录或 SysVinit
脚本的兼容性承诺。

## 1. 原生 Unit 的安装位置

当前稳定接口只有一个有效目录：

```
/etc/nexora/units/
```

- 所有原生 Unit 直接放在该目录下，不递归扫描子目录。
- 文件后缀必须是 `.service`、`.socket` 或 `.timer`；名字规则见
  [Unit 语法规范](unit-syntax.md)。
- `nx-runtime --unit-dir=/etc/nexora/units` 是发行版启动该目录的显式方式。管理员可以通过
  `--unit-dir` 指向另一目录做隔离测试，但 `nx-runtime` 不提供隐式搜索路径。
- 当前实现只接受一个 `--unit-dir`。因此本版不宣称存在“系统目录 / 发行版目录 / 管理员目录”
  的多级覆盖；不同来源的 Unit 必须由打包策略放进同一个有效目录，或由管理员显式选择目录。

目标布局（尚未实现，不得作为当前打包依赖）：

```
/usr/lib/nexora/units/   发行版只读默认 Unit
/etc/nexora/units/       管理员可编辑 Unit
/run/nexora/units/       运行时临时覆盖
```

目标优先级从高到低为 `/run`、`/etc`、`/usr/lib`，同名 Unit 只取最高优先级文件，低优先级
文件不得被合并或部分覆盖。启用该布局需要先给 runtime 增加多目录加载和同名覆盖测试；在代码
落地前，发行版包应只使用 `/etc/nexora/units`。

## 2. 状态、控制与日志目录

| 路径 | 所有权 | 说明 |
| --- | --- | --- |
| `/etc/nexora/units` | 发行版包 / 管理员 | 原生 Unit；包升级不得覆盖管理员的本地修改 |
| `/var/lib/nexora` | 运行时 | 状态目录，存放 `runtime.log` 及 Timer 持久化数据；不是 conffile |
| `/run/nexora` | 运行时 / 宿主 init | 控制 socket 和设备运行期文件；重启后重建 |
| `/run/nexora/control.sock` | 运行时 | `nx ctl` 的 NXIPC/1 Unix stream；父目录必须先存在 |

`nx-runtime` 不会自行 daemonize，也不创建 `/run/nexora` 的父目录。宿主 init 单元、run script
或 SysVinit 脚本必须在 exec 前创建这些目录；包的 postinst 只创建长期目录，不启动服务。

## 3. 包拆分与职责

推荐拆分为：

- `nexora`：`nx`、`nx-check`、`nx-monitor`、`nx-runtime` 四个 ELF，以及本文档和手册页。
- `nexora-units`（可选）：发行版自带的默认原生 Unit。没有常驻服务的工具包不应强制依赖它。
- 应用包：拥有自己的 Unit 文件，例如 `/etc/nexora/units/foo.service`，不要把自己的 Unit
  塞进 `nexora-units`。
- 独立子包可以提供示例配置或适配脚本，但不得暗中修改其他包拥有的 Unit。

包不得把应用配置文件写进 `/var/lib/nexora` 作为“默认配置”；该目录属于运行时状态，升级和
卸载都不应保留未知文件。

## 4. 安装、升级、卸载与启用

发行版包管理脚本必须遵守以下契约：

1. **安装不自动启用、不自动启动**。包安装只解包文件和创建目录；是否启用由管理员或发行版的
   显式策略决定。不得在 postinst 里调用 `systemctl enable --now`、`rc-update add`、
   `ln -s` 到 runit 服务目录或更新 SysVinit 运行级别链接。
2. **Unit 是配置文件**。发行版包应把 `/etc/nexora/units/*` 作为 conffile（dpkg）或
   `%config(noreplace)`（RPM）处理；升级时保留管理员修改，冲突走发行版的标准提示流程。
3. **卸载不删除管理员 Unit**。只删除本包清单中登记且未被本地修改的文件；管理员自行创建的
   Unit、`/etc/nexora/units` 目录本身和 `/var/lib/nexora` 状态不得被无条件递归删除。
4. **幂等**。重复 install/upgrade/remove 不改变已有有效配置；目录创建使用 `install -d` 或
   等价的幂等操作。
5. **停止由宿主 init 负责**。包的 prerm/postrm 不应假设可以直接杀死 `nx-runtime` 的进程组；
   应先调用宿主 init 的 stop，再处理文件。若宿主未启用该服务，停止操作应为无害的 no-op。

`nx` 自身没有 `enable`/`disable` 子命令；启用/禁用是宿主 init 的职责，不是原生 Unit 的
属性。原生 Unit 只有“被 `nx-runtime` 加载”与“未被加载”两种状态。

## 5. 宿主 init 集成

Nexora 原生 Unit 只能由 `nx-runtime` 加载。以下示例只负责监督 `nx-runtime` 这个普通进程，
不表示 OpenRC、runit、SysVinit 或 systemd 能直接读取原生 Unit。

示例位于 [`packaging/examples`](../packaging/examples/README.md)：

- Debian SysVinit：显式 LSB 脚本，读取 `/etc/default/nx-runtime`，使用
  `start-stop-daemon` 的 `--background --make-pidfile`。
- OpenRC：`command_background=true`，由 OpenRC 的 `start-stop-daemon` 监督。
- runit：`/etc/sv/nx-runtime/run` 使用 `exec`，不 fork；由 runit 的 supervise 树负责重启。
- systemd：`Type=simple`，`RuntimeDirectory=` / `StateDirectory=` 创建运行目录。
- 原生 Unit：一个只用于说明目录格式的最小示例，不随包自动安装。

Debian 自带的 `init-d-script` 和 `/lib/init/vars.sh` 可以作为参考：前者通过
`/etc/default/<name>` 读取配置并用 `start-stop-daemon` 管理 PID；后者在 source 发行版
`/etc/default/rcS` 前先给默认值，避免旧文件缺项。上面的 SysVinit 示例采用相同原则，但
`nx-runtime` 是前台事件循环，不需要 `init-d-script` 的 `TYPE=oneshot` 或自带 pidfile 逻辑。

对于不以 Nexora 作为系统 init 的发行版：

- `nx-runtime` 以普通前台进程运行，由宿主 init 负责启动、重启和停止。
- 宿主 init 应发送 `SIGTERM`，并给 `nx-runtime` 足够时间停止其管理的服务；不要在 exec
  前改变工作目录或清空环境，Unit 自己的 `WorkingDirectory=` / `Environment=` 已经定义执行
  上下文。OpenRC 示例不使用 `directory=`，否则会覆盖 Manager 的启动目录。
- OpenRC 的 `command_args` 由启动器按空白拆分，示例因此拒绝带空白的路径；SysVinit 和
  runit 示例则逐参数传递，可以保留带空格的路径。
- 宿主 init 的沙箱、cgroup 或权限限制会作用于 `nx-runtime` 及其子进程；发行版必须确认这些
  限制不会阻止 Nexora 创建进程组、写入它自己的状态目录或绑定配置中的 socket。

## 6. 格式边界与转换

- 原生 Unit 不是 systemd Unit 的兼容子集；`Type=notify`、`EnvironmentFile=`、
  `User/Group=`、`Nice=` 等未实现语义会解析失败，不做静默忽略。
- 不得把 OpenRC、runit、SysVinit 脚本改后缀后当作原生 Unit。它们的执行模型、PID 1 职责和
  重启语义不同。
- 未来可以提供显式转换工具或适配包，但必须逐项声明可表达的语义；无法表达的重启、依赖、
  权限或 socket 行为应报错或警告，不能丢弃后继续。
- 反向转换（原生 Unit 转 systemd 等）同样不是本版的承诺。

## 7. 验收清单

发行版集成至少应验证：

- [ ] `nx verify /etc/nexora/units` 对包内所有 Unit 通过，且 `nx-runtime --unit-dir=...`
  加载同一组文件成功。
- [ ] 全新安装后服务未启用、未启动；重复安装幂等。
- [ ] 升级保留管理员修改的 Unit 和 `/etc/default/nx-runtime`；卸载不删除管理员自建 Unit。
- [ ] `/var/lib/nexora` 与 `/run/nexora` 的权限、属主和重建行为在重启后正确。
- [ ] 宿主 init 能停止并重启 `nx-runtime`，其管理的服务随 runtime 一起进入停止流程。
- [ ] root/非 root 运行边界明确：当前 `nx-runtime` 以调用者身份运行，不提供 `User=` 降权；
  需要非 root 时由宿主 init 的 `chpst`/`setpriv` 等外层机制完成。
- [ ] 包不宣称原生 Unit 可被其他 init 直接读取；文档与包描述中的措辞一致。
