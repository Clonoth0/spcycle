# spcycle 智能指针所有权符号执行分析器规格说明

本文规定 `spcycle` 可执行程序的行为、命令行协议、符号执行语义、修复合成与验证机制以及 JSON 诊断输出规范。目标用户是审查 C++17 所有权关系的开发者，以及需要复现实验的评测者。机器可读接口采用 UTF-8 JSON，所有示例与验收均通过公开命令行进入。

## 目录

1. [分析问题与判定单位](#1-分析问题与判定单位)
2. [命令行、编译数据库与错误协议](#2-命令行编译数据库与错误协议)
3. [执行状态与对象身份](#3-执行状态与对象身份)
4. [核心转移规则与带参构造](#4-核心转移规则与带参构造)
5. [过程间回调、局部容器与声明式库摘要](#5-过程间回调局部容器与声明式库摘要)
6. [求解范围、SSA/位向量建模与见证生成](#6-求解范围ssa位向量建模与见证生成)
7. [释放边界、回收契约与静态强根](#7-释放边界回收契约与静态强根)
8. [修复合成与验证闭环（MaxSMT、CEGIS 与出口显式清理）](#8-修复合成与验证闭环maxsmtcegis-与出口显式清理)
9. [真实开源库专项协议（BehaviorTree.CPP、Boost.Signals2、spdlog）](#9-真实开源库专项协议behaviortreecppboostsignals2spdlog)
10. [JSON 诊断报告规范与性能剖析接口](#10-json-诊断报告规范与性能剖析接口)
11. [回归验证与典型观察点](#11-回归验证与典型观察点)

---

## 1. 分析问题与判定单位

一次请求选择一个翻译单元、一个入口函数定义、结构观察点以及可选的一组回收期限。工具回答三个核心问题：
1. 是否存在一组受支持的输入，使某个强引用环在该边界仍然存留；
2. 哪些对象、字段和写入语句构成了环；
3. 其中是否有字段可以在保留已知业务契约的前提下改为 `std::weak_ptr`（或在函数出口前插入显式 `reset()` 清理语句）。

“存留”指该时刻局部作用域清理、返回值接管和引用计数级联释放之后的状态。“无根环（外部不可达强环）”指已知外部所有者均无法沿强边到达的有环强连通分量（SCC）。这是一个关于指定入口和边界的存在性问题：例如，一个稍后才被 `reset()` 的对象可以在内层边界存留，到函数出口却已经释放。报告针对单个分量的结构性建议和业务建议，实际改写可由开发者审查或经验证闭环确认。

---

## 2. 命令行、编译数据库与错误协议

```text
spcycle -p BUILD [--entry NAME] [--format text|json]
        [--constraint-engine smt|interval] [--search bfs|dfs|coverage]
        [--loop-summary] [--state-merge] [--no-conflict-learning] [--no-model-reuse] [--dump-smt DIR]
        [--contracts FILE] [--boundary-line N] [--library-summaries PATH]
        [--repair maxsmt|maxsmt-cegis|exit-reset] [--repair-scope retained|all]
        [--repair-cost FILE] [--behavior-contracts FILE] [--ignore-static-usage]
        [--verify-repair | --verify-fields FILE | --propose-only]
        [--replay-stdio] [--reuse-counterexamples] [--point-blocking] [--max-repair-iterations N]
        [--max-call-depth D] [--max-loop-iterations L] [--max-states B]
        [--solver-timeout-ms MS] [--analysis-timeout-s S]
        [--spdlog-fenced-through LINE] [--experiment-independent-guards] [--engine symbolic]
        SOURCE
```

| 参数 | 类型与默认值 | 解释 |
|---|---|---|
| `SOURCE`、`-p BUILD` | 各一个路径，必填 | 待分析源文件，以及含 `compile_commands.json` 的构建目录。提取该源文件的第一条编译命令及工作目录以获取完整解析参数 |
| `--entry` | 名称，默认 `main` | 主翻译单元中有函数体的顶层自由函数，按名称匹配。缺失或存在多个重载定义时报错 |
| `--format` | `text`（默认）或 `json` | `text` 用于终端快速审查；`json` 默认向标准输出写入单个 UTF-8 JSON 对象（`--replay-stdio` 会先按行发送重放请求），包含判定状态、路径证据与源码位置 |
| `--constraint-engine` | `smt`（默认）或 `interval` | 选择同一显式调用栈执行器使用的路径约束后端（默认 Z3 位向量后端 `smt`，或非关系区间域对照 `interval`） |
| `--search` | `bfs`（默认）、`dfs`、`coverage` | 广度优先（FIFO）、深度优先或新 CFG 基本块优先调度，均受相同资源预算限制 |
| `--loop-summary` | 可选标志，默认关闭 | 对满足第 3 节条件的 `for` 循环使用幂等摘要。未匹配时保留原执行和截断规则 |
| `--state-merge` | 可选标志 | 合并纯标量条件的两个相同 CFG 后继（布尔条件须无副作用且无待检未定义行为） |
| `--no-conflict-learning` / `--no-model-reuse` | 可选标志 | 独立关闭 UNSAT 核心包含剪枝或整路径 SAT 模型复用；实际求解调用次数记录于 `solver_profile.path_queries` |
| `--contracts` | 可选文件路径 | 显式对象释放期限清单（`release_by`），缺省使用函数出口局部回收规则（`local_exit`） |
| `--boundary-line` | 正整数，默认函数出口 | 指定主文件中的语句结束行或作用域结束行作为结构观察快照位置 |
| `--library-summaries` | 可选文件或目录 | 加载 JSON 声明式单槽/多槽回调队列库摘要（见第 5 节） |
| `--repair` | `maxsmt`、`maxsmt-cegis` 或 `exit-reset` | 开启联合弱化静态选解（`maxsmt`）、反例引导安全弱化闭环（`maxsmt-cegis`，首轮违约后继续搜索须配合 `--replay-stdio --format json` 接入外部重放驱动）或函数出口显式置空清理合成（`exit-reset`） |
| `--repair-cost` | 可选文件路径 | 指定字段弱化准入（`allow` / `forbid`）与修改代价（显式权重或 `sites` 读点/接口计价），缺省每字段代价为 `1` |
| `--repair-scope` | `retained`（默认）或 `all` | `retained` 仅修复无外部根强环；`all` 同时纳入有外部根可达的强环 |
| `--behavior-contracts` | 可选文件路径 | 声明修复后必须保持的业务行为与检查点存活契约（如 `live_before`、`event_any`、`return_in`） |
| `--verify-repair` / `--verify-fields FILE` | 可选 | 对 `maxsmt` 首选方案或指定字段集合执行反事实全路径符号重执行验证 |
| `--replay-stdio` / `--reuse-counterexamples` | 可选标志 | 在 `maxsmt-cegis` 下通过标准输入输出与原生重放驱动交互确认反例，并可选复用历史反例输入快速过滤后续候选 |
| `--point-blocking` / `--ignore-static-usage` | 可选标志 | 关闭冲突核心泛化剪枝（退回逐组合点式排除），或关闭通用字段的 `MustOwn` 静态禁改约束（供消融对照） |
| `--max-repair-iterations` | 正整数，默认 `16` | CEGIS 或出口清理的最大候选搜索轮数 |
| `--max-call-depth` | 正整数，默认 `16` | 最大活动调用栈深度（入口函数与工厂转发均计入层数） |
| `--max-loop-iterations` | 非负整数，默认 `5` | 每次函数激活中每个循环沿单条路径允许进入循环体的最大次数 |
| `--max-states` | 正整数，默认 `10000` | 单次分析请求累计可接纳的最大路径状态工单数（含入口状态） |
| `--solver-timeout-ms` / `--analysis-timeout-s` | 正整数，默认 `1000` ms / `60` s | 单次 Z3 约束检查超时上限及整个入口分析的协作式墙钟总超时上限 |
| `--dump-smt` | 可选目录，仅 `smt` 模式 | 将每次 Z3 查询导出为独立 SMT-LIB `.smt2` 文件，附源码行号、求解结果与形参符号注释 |
| `--engine` | 可省略，唯一合法值 `symbolic` | 保留显式指定符号执行的命令行兼容性，传入其他值按参数错误处理 |

**退出码协议**：退出码 `0` 表示分析请求已正常产出结果（包含保守返回 `inconclusive` 的情形）。命令行参数非法、编译数据库缺失、翻译单元解析报错或入口函数选择失败时返回退出码 `2`，错误原因写入标准错误流。自动化脚本应先检查退出码，再解析 JSON 状态字段。

---

## 3. 执行状态与对象身份

### 循环摘要的适用范围

默认逐次展开循环。启用 `--loop-summary` 时，前端为满足以下条件的计数循环建立摘要路径：

- 循环计数器为非易变的局部 `int`，从整数字面量开始，每轮自增 1。固定上界可用 `<` 或 `<=` 比较整数字面量。对于直接读取的局部变量或按值形参上界，要求使用 `<`，符号上界需要 SMT 后端。已知零次的循环跳过循环体，已知一次的循环按原方式执行。
- 循环体只含 `p->field = q`、`p->field.reset()` 或这些操作的顺序组合及下述条件分支。字段为 `shared_ptr`，句柄来自局部变量或按值形参，不接受引用变量、移动、字段读取或新分配。执行时还要求每个写入基址的控制块保活其存储地址所属的分配实例。
- 若 `if` 条件只检查循环内不变的局部整数或布尔值（含按值形参），可按分支分别概括。对符号上界保留首次条件判断，零次跳过，正次数按原顺序执行一轮。
- 在 SMT 模式下，若起点和上界均为固定 `int` 字面量，还允许一个形如 `i < cut` 的条件（支持 `<`、`<=`、`>`、`>=` 及反向比较，`cut` 为不变的 `int` 变量或字面量）。条件至多改变一次，依次执行首轮和末轮即可覆盖每个非空阶段。不同切换点可共享一条路径和一个触发输入。字段弱化验证会重建 CFG，使用候选的所有权语义。
- 展开预算为 0、显式 `--boundary-line`、`--contracts`、独立分支消融及专用缓存或协议模型下不启用摘要。验证时，若存活检查点或事件观察行位于循环内，该循环也回退到常规执行。无法摘要时仍可能因预算耗尽而返回未决。

### 状态组成

| 状态分量 | 表示及不变式 |
|---|---|
| 控制位置 | CFG 节点、完整活动调用栈、逐激活的循环展开计数，各可行分支独立推进 |
| 值和槽 | 每个智能指针句柄分别保存可空的**控制块身份（`OwnerGroup`）**与可空的**存储指针（`StoredAddress`）**。存储地址由实际分配实例和字节偏移标识，同时保留嵌套字段路径以定位槽。左值引用绑定到原槽，两个引用形参可绑定同一槽 |
| 符号堆 | 节点记录分配源码位置、完整活动调用点序列及路径内新实例序号。每次执行已建模分配均产生新身份；不同路径或不同运行之间的实例序号不作为全局固定对象 ID |
| 所有权 | 局部强句柄、调用者根、局部静态强根和返回所有者保活各自的控制块。字段强边从容纳该字段的分配指向字段句柄拥有的控制块；`weak_ptr` 句柄保留控制块身份和存储地址，均不计入强引用计数 |
| 路径条件 | 入口布尔变量的取值；`interval` 后端保存受支持整数形参的闭区间并集，`smt` 后端保存每条路径的 SSA 位向量约束。矛盾路径立即剪枝舍弃 |
| 外逸记录 | 按不可见调用位置记录实参及当时可达对象（后续清理可能依赖这些未知外部所有者）；外逸证据随匹配的调用返回传播 |

---

## 4. 核心转移规则与带参构造

设 `H[o,path,f]` 为分配实例 `o` 内嵌子对象 `path` 的字段 `f` 所存的句柄。以下转移规则作用于单条可行路径：

| 源码事件 | 状态变化 |
|---|---|
| 带参 `make_shared<T>(args...)` | 检查实参数量、默认参数和可见构造函数定义，选择唯一可接受的空体构造函数，按形参位置绑定实参并按字段声明顺序执行成员初始化（详见下文） |
| 无参 `make_shared` 或受支持工厂 | 创建新对象 `o`，目的槽取得 `o`。纯无参工厂链沿显式调用点栈解析，每次分配创建独立新实例 |
| `p = q`、`o->f = q`、字段读取 | 先求值右侧当前句柄，再强更新目的槽。覆盖强字段移除旧强边并建立到新目标的强边；复制两个句柄共享同一实例控制块 |
| `p.reset()`、`o->f.reset()`、赋空或 `std::move` | 清空相应强槽并移除对应持有关系（写入弱字段不增加强边）；命名对象经 `std::move` 传给转移所有权的重载后源槽置空 |
| `shared_ptr(owner, address)`（别名构造） | 复制 `owner` 的控制块，单独保存 `address`（支持已建模分配的成员/嵌套字段地址、`get()`、可解析局部裸指针及 `nullptr`）。空存储地址仍可保活控制块，空控制块也可带非空地址 |
| `weak_ptr`、`expired()`、`lock()` | 局部或成员弱槽观测目标控制块。`expired()` 返回当前是否已无强所有者；`lock()` 在调用处重新检查，目标存活时返回带原存储指针的临时强句柄（按临时量或局部变量作用域保活），已析构则返回空句柄 |
| `if`、`while`、提前 `return` | 条件分真假两支分别收紧路径约束，不可满足分支立即剪枝。`return` 先保存返回所有者，再沿退出边逆序清理跨出的局部作用域 |
| 固定计数 `for` | 支持整型字面量起点和终点、`i < limit` 或 `i <= limit`、步长自增 `1`（检查递增溢出；每次迭代中的堆分配相互独立） |
| 可见直接调用与过程返回 | 主文件内受支持的自由函数压入返回点、调用者状态和引用写回槽；支持按值复制所有者、左值引用绑定槽、整数表达式求值与整数返回值传递。超出 `--max-call-depth` 停止该路径并记未决 |
| 不透明外部调用 | 记录调用位置和可能被外部保活的实参及其可达对象（若接收仍可锁定的 `weak_ptr` 亦可能取得外部强根）；观察边界包含此类不确定影响时保守降级 |

同一次宏展开中的多个局部变量或形参可能共享源码偏移，分析时按声明区分其槽，诊断仍指向宏调用位置。一个声明语句中连续定义多个变量时，各初始化器按顺序分别求值。前一个初始化器产生的、未延长生命周期的临时强句柄在下一个初始化器开始前释放。对已建模的 `get()`、`expired()` 比较，即使保存结果的布尔变量后续未使用，也需要执行接收对象上的移动构造等副作用。

在已建模的完整表达式结束和作用域清理后，引擎从强入边数与外部保活根数均为零的对象开始执行**引用计数归零级联析构**。销毁对象会释放其内部持有的所有出边并使指向它的弱观察器失效。互相强持有的有环分量即使失去最后一个外部根，仍会因内部强边而存留。一般用户自定义析构函数体内的任意副作用不作执行模拟。

### 带参构造细节

对于 `std::make_shared<T>(args...)`，受支持的 `shared_ptr` 成员保存控制块与存储地址，`weak_ptr` 成员记录同一目标的弱句柄；按值复制增加保活来源，移动后源可移动句柄清空；默认整数参数与已审查的输出流引用可作为非拥有输入。JSON 的 `constructor_bindings` 为每个显式成员初始化记录分配点、字段声明位置、形参、实参来源、是否取默认值及所有权效果。当前仅处理空构造函数体和可识别的直接成员初始化；按参数个数仍有歧义的重载、自定义析构、带副作用的初始化和需调整存储地址的指针转换保守返回 `inconclusive`。

---

## 5. 过程间回调、局部容器与声明式库摘要

### 5.1 Lambda 闭包、`std::function` 与声明式库摘要（`--library-summaries`）

分析器根据 Clang 的 lambda 捕获声明建立按值槽和按引用槽：按值槽在创建闭包时复制（强捕获在释放检查中贡献强根，弱捕获允许过期）；支持显式捕获局部 `shared_ptr`、`weak_ptr`、已建模整数，以及从局部强句柄构造弱句柄的初始化捕获。按引用捕获的局部 `shared_ptr`、整数、`signal` 和具名函数对象带有栈帧标识与作用域代数，引用过期时派发保守返回未决。

局部 `std::function<void()>` 支持构造、复制、赋值、以 `nullptr` 清空和离开作用域销毁。派发时为回调体创建独立 CFG 栈帧，与入口函数共用状态、调用深度、求解和时间预算，返回时写回按引用捕获所做的修改（支持向 `void` 回调传入单个同型整数或布尔符号值；空函数对象直接调用返回未决）。

可选参数 `--library-summaries FILE_OR_DIR` 加载单个 JSON 文件或目录中的所有 JSON 摘要文件。每条规则以 `match.qualified_name` 匹配非静态成员声明，用 `slot: "this.字段名"` 指定局部接收者实例上的回调槽或队列（相同方法重复登记会报错）：

| `op` | 生效条件与所有权转移语义 |
|---|---|
| `replace` | `value=arg0`，接收按值或常引用传入的 `std::function<void()>`，复制到该实例的槽并释放原槽内容 |
| `clear` | 无参 `void` 方法，释放指定槽或清空整个队列 |
| `invoke_if_present` | 无参 `void` 方法，空槽跳过；恰有一个有效目标时压栈执行，多目标保守返回未决 |
| `container_push` | `value=arg0`，把闭包副本追加到接收者与槽名标识的有序队列尾部 |
| `pop_front` | 无参 `void` 方法，移除队首闭包及其强捕获（空队列弹出返回未决） |
| `invoke_all` | 无参 `void` 方法，按注册顺序逐一压栈调用队列元素，空队列跳过（遇空函数对象返回未决） |

摘要机制覆盖同步派发且派发期队列不变的接收者。[可运行的单槽与多槽摘要示例](tests/m3_library.json) 使用 `training::Queue::add/remove/send/close` 描述自定义事件队列。此外，执行器对三个主流开源库版本内置了精确同步回调规则：

| 上游库 API | 闭包持有者 | 停止派发与释放条件 |
|---|---|---|
| BehaviorTree.CPP 4.6.2 `BT::Signal<>::subscribe` | 返回的共享订阅句柄（`signal` 仅弱观察） | 最后一个订阅句柄 `reset()` 或离开作用域（`signal` 先销毁时存留句柄仍保活闭包） |
| Boost.Signals2 1.82 `signal<void()>::connect` | `signal` 自身持有槽，普通 `connection` 提供断开操作 | 显式 `disconnect()`、`disconnect_all_slots()` 或 `signal` 销毁（丢弃普通 `connection` 后槽仍可派发） |
| spdlog 1.14.1 `callback_sink_st` | 构造时复制回调，`sink` 销毁时释放 | `log()` 同步调用一次，`flush()` 不触发回调 |

### 5.2 局部智能指针容器、回调序列与范围 `for`

以下容器使用标准分配器，支持默认构造和从同类型局部变量复制构造。主文件中默认构造的简单局部 `struct` 也可以直接包含这些容器字段，离开作用域时一并释放。

| 容器 | 元素或映射值 | 支持的主要操作 |
|---|---|---|
| `vector`、`deque`、`list` | `shared_ptr<T>` 或 `std::function<void()>` | 尾部插入、`pop_back`、`clear`、`front`、`back`、范围 `for`。其中 `deque` 和 `list` 支持 `pop_front`，`vector` 和 `deque` 支持常量下标和 `at` |
| `map`、`unordered_map` | `shared_ptr<T>` | 使用常量 `int` 键或简单字符串字面量键的 `operator[]`、`at`、按键 `erase`，以及 `clear`。仅支持标准比较、哈希和判等策略 |

复制智能指针容器时，副本与原容器有各自的元素，元素中的 `shared_ptr` 共享原控制块。例如，复制后清空 `v[0]` 不会清空副本中的对应元素。相反，`const auto& r = v[0]` 绑定到原元素，`v[0].reset()` 后 `r` 也为空。用 `const P& r = std::move(a)` 绑定同类型智能指针时，`r` 仍指代 `a`，绑定本身不会转移所有权。

范围 `for` 受 `--max-loop-iterations` 约束。越界访问、空序列弹出、遍历期间修改源序列、堆对象内嵌容器、符号键、使用已失效的元素引用或无法确定引用绑定位置时，分析返回 `inconclusive`。工具不跟踪 `vector` 的容量，仍有元素引用在作用域内时追加元素也按未决处理。

多库协议状态按值语义与核心 `PathState` 解耦，独立拆分在 [protocol_states.hpp](src/summaries/protocol_states.hpp) 与 `src/summaries/*_transfers.cpp` 中（独立测试验证见 [双对象环测试集](acceptance/m3-fourth/复验.md) 与 [复杂环拓扑与延迟队列双轨测试集](acceptance/m3-fifth/复验.md)）。

---

## 6. 求解范围、SSA/位向量建模与见证生成

- **布尔与指针条件**：支持入口布尔形参、常量、取反及短路合取/析取（例如 `a && b` 的假分支精确保留 `a=false` 与 `a=true, b=false`）。模型内 `shared_ptr` 的布尔真假取决于存储指针，`==`、`!=` 与 `get()` 比较按分配实例和字节偏移求值。
- **非关系区间后端（`interval`）**：32 位有符号 `int` 形参初始域为 `[-2147483648, 2147483647]`，支持与整数字面量的六种比较及非连续区间并集（例如 `n >= 4 && n <= 6 && n != 5` 导出区间 `[[4,4],[6,6]]` 与代表值 `4`）。
- **默认累计约束 SMT 后端（`smt`）**：按 Clang 目标平台类型将 `bool` 编码为 Z3 `Bool`，将 8–64 位有符号/无符号整数编码为定宽 `BitVec`。沿路径对初始化、直接赋值、独立前后置自增减及复合赋值建立静态单赋值（SSA）等式；过程间可见直接调用支持传入整数表达式、左值引用及返回整数结果。
- **C++17 未定义行为（UB）检查**：求解器显式检查有符号加减乘溢出、最小负整数取负或除以/模 `-1`、零除数、移位位数越界及有符号左移溢出。短路布尔表达式仅要求实际求值一侧满足有定义条件。若检测到可达的未定义行为，顶层 `undefined_behavior[]` 记录源码行、原因与触发输入见证，并将整次入口分析保守置为 `inconclusive`。

---

## 7. 释放边界、回收契约与静态强根

作用域边界在清理该层局部变量后取快照，默认函数出口在每条正常返回路径上清理全部局部根后取快照。仅对仍保活受管对象的控制块强边图运行 Tarjan 算法求强连通分量（报告多节点有环分量与带自环的单节点）：

| `ownership` | 判定依据 | 诊断含义 |
|---|---|---|
| `externally-held` | 已知外部根（如返回值、`static_local`、调用者根）可沿强边到达该分量 | 该时刻存在合法外部持有者，可在 `roots` 中查看保活来源 |
| `unknown-external` | 无已知根可达，但存在不透明外部调用可能外逸的根可达 | `confidence` 标为 `possible`，记录相关调用并抑制自动弱化建议 |
| `retained` | 已知外部根及可能外逸根均不可达 | 在该路径与边界下确认为**外部不可达强引用环**（`confidence: "strong"`） |

**普通分析的判读条件**。先核对入口、`analysis_scope` 和观察边界。进程退出码为 `0`、`analysis_status == "complete"` 且 `boundary_reached == true` 时，空的 `diagnostics` 表示本次有界分析在该边界未发现强环。若只有 `externally-held`，则该边界存在强环，但每个报告的环都有已知外部根，后续根释放时的情况需另行检查。`unknown-external` 或 `inconclusive` 不能支持无泄漏结论。显式回收期限还需逐项查看 `recovery_contracts`。

### 显式回收契约（`--contracts`）与函数内静态强根（`static_local`）

通过 `--contracts FILE` 可声明对象必须在指定期限前释放（每行格式如下，`#` 引入注释，示例见 [可运行清单](tests/recovery.contracts)）：

```text
ID ENTRY release_by SELECTOR exit|after:LINE|scope:LINE

parent cycle_release release_by factory-call:8 after:13
child  cycle_release release_by factory-call:9 after:13
both   cycle_release release_by "file:include/behaviortree_cpp/blackboard.h@65:40" after:13
```

对主源文件中函数内默认空初始化的 `static std::shared_ptr<T>`，分析器按声明位置在路径状态中维护独立的静态指针槽（退出局部块或函数时不销毁），在回收判定中作为 `kind = "static_local"` 强根参与可达性追踪（详见 [回归用例](tests/static_owner_regression.py) 与 [返回期限对照](acceptance/classroom/extended/复验.md)）。`recovery_contracts[]` 汇总每条期限契约的结论：`confirmed`（确认超期存留）、`satisfied`（按期释放）或 `exempt`（存在合法外部根豁免）。

---

## 8. 修复合成与验证闭环（MaxSMT、CEGIS 与出口显式清理）

### 8.1 静态字段用途分类（`UseIndex`）与单字段候选排序

用途分析从主翻译单元内的字段读取点出发，追踪局部复制、实参传递、返回值与外逸，按优先级将字段划分为 `MustOwn`（必须保留强引用）、`Unknown`、`MayOwn` 与 `LikelyBorrow`（已验证允许过期，如具备判空跳过或显式报错分支）。默认修复搜索会自动禁止弱化 `MustOwn` 字段（`--ignore-static-usage` 可关闭）。

### 8.2 联合弱化与 MaxSMT 拓扑序编码（`--repair maxsmt`）

在能够证明执行轨迹保持不变时，为每个候选 `shared_ptr` 字段声明的 Clang USR 建立布尔变量 `weak(field)`；对每个可行路径快照中的每个目标 SCC，为其中控制块节点分配独立整数拓扑序变量 `order(u)`，并对每条强边 `u -> v` 添加硬约束：

```text
weak(field) ∨ (order(u) < order(v))
```

保留的强边全部满足严格拓扑序当且仅当残余强引用图无环。字段决策在所有可行路径快照间共享，每个字段只计一次修改代价。若修改可能改变执行轨迹，原图无法完整刻画修改后的边。此时单独的结构求解会要求重执行，候选搜索则允许非空修改并交给验证器检查。

**修改代价配置（`--repair-cost FILE`）**：未提供清单时，所有可弱化字段默认代价为 `1`。传入清单后仅显式允许的字段可参与弱化：

| 清单语法 | 含义与计价规则 |
|---|---|
| `allow Node::next 4` | 允许弱化 `Node::next`，总修改代价设为正整数 `4` |
| `sites Node::next 2 1` | 登记 `2` 处读取点改造与 `1` 处跨函数接口改动，总代价为 `1 + 2 + 5 × 1 = 8` |
| `forbid Node::next` | 禁止弱化该字段（未在清单中出现的字段同样视为禁止修改） |

### 8.3 反事实符号重执行与业务存活契约（`--behavior-contracts`）

候选方案选出后，重执行器将选中 USR 的字段按 `weak_ptr` 语义重新解释（写入不计强引用，读取等价于调用 `lock()` 获取表达式级临时强引用），从入口重新构建 CFG、符号堆与求解器遍历全路径。可通过 `--behavior-contracts FILE` 声明修复后必须保持的业务性质：

| 规则格式（位于 `RULE_NAME ENTRY` 之后） | 验证语义 |
|---|---|
| `live_before ALLOCATION_LINE ACCESS_LINE` | 每次到达 `ACCESS_LINE` 语句前，`ALLOCATION_LINE` 在本路径已分配的每个目标实例均须存活（防止提前析构） |
| `event_any LINE ...` | 每条正常退出路径至少执行过所列行号中的一个关键业务事件 |
| `return_in INT ...` | 用 SMT 验证每条正常退出路径的 32 位有符号整数返回值不会落入允许集合之外 |
| `return_after LINE INT ...` | 在触发指定行号事件的路径上验证返回值属于指定集合（如区分成功码与过期错误码） |

验证状态取值：`VERIFIED_WITHIN_BOUNDS`（有界探索与给定契约下全部通过）、`REJECTED`（检出具体输入反例导致残余强环、提前析构、空解引用或契约违约）、`UNVERIFIED`（探索截断或存在未建模效果）或 `NOT_APPLICABLE`（原程序无目标环）。

读取结果时，`--repair maxsmt --verify-repair` 和 `--verify-fields` 查看 `repair_verification.status`，`--repair maxsmt-cegis` 查看 `cegis.status`，`--repair exit-reset` 查看顶层 `status`。单独运行 `--repair maxsmt` 只生成候选。即使符号验证通过，实际弱化字段后仍需编译并检查各读取点的 `lock()` 失败处理。未写入契约的业务行为不在验证结论内。

### 8.4 反例引导修复（`--repair maxsmt-cegis`）与冲突核心剪枝

`--repair maxsmt-cegis` 将 MaxSMT 选解、全路径反事实符号重执行与原生编译运行复核串成闭环。**原生确认门槛**：为避免符号模型保守近似在未经实测的情况下误删合法候选，每当某轮候选方案被符号验证判定为 `REJECTED` 时，分析器要求经由外部原生重放驱动核实该反例后才生成阻塞子句：
- **未启用 `--replay-stdio`（单命令直跑）**：若第 1 轮最低代价候选直接通过符号验证，返回 `VERIFIED_WITHIN_BOUNDS`；若第 1 轮候选违约被拒，分析器保留具体反例输入并以 `cegis.status = "UNVERIFIED"`、`cegis.reason = "replay_required"` 停在第 1 轮。
- **启用 `--replay-stdio --format json`（多轮闭环搜索）**：分析器每次遇到违约反例时向标准输出刷出一行 `{"type": "replay_request", ...}` JSON 请求，并从标准输入读取单字节回执（`C` = `confirmed` 原生确认违约、`M` = `mismatch` 原生未复现、`U` = `oracle_unknown`）。配套桥接器 [cegis_replay.py](cegis_replay.py) 可连接预编译对照驱动（如 [required_live_oracle.py](acceptance/required_live_oracle.py)）或跨平台通用编译重放适配器 [demo/compile_oracle.py](demo/compile_oracle.py)。

当候选字段集 $S$ 的违约反例获原生确认（`C`）后，在满足固定轨迹单调性前提下对同一反例逐字段尝试删除并复核，得到**冲突核心** $C \subseteq S$，向 MaxSMT 加入泛化阻塞子句 $\bigvee_{f \in C} \neg \mathrm{edit}(f)$，一次性剪除所有包含冲突核心的候选超集（亦可通过 `--point-blocking` 退回逐组合排除）。删除法不保证核心的字段数全局最少。未满足泛化条件时，仅阻塞经确认失败的那一个组合。

| `cegis.status` | 结束条件与含义 |
|---|---|
| `VERIFIED_WITHIN_BOUNDS` | 当前剩余空间的最低代价候选通过全部回收与业务契约验证，在 `cegis.selected` 与 `minimum_verified_cost` 中发布最终选解 |
| `NO_REPAIR_IN_CURRENT_SPACE` | MaxSMT 在无环硬约束、允许修改字段与已确认阻塞子句下返回 `UNSAT`（当前字段弱化空间无安全解） |
| `ITERATION_LIMIT` | 最后一轮拒绝已获原生重放确认，但已触及 `--max-repair-iterations`（默认 16）轮数上限 |
| `UNVERIFIED` | 未挂载 `--replay-stdio` 导致首轮违约后无法继续重放（`reason: "replay_required"`）、原生回执为 `mismatch` / `oracle_unknown`、或探索/求解触及预算上限 |
| `NOT_APPLICABLE` | 原程序在完整分析后无目标强环，无需修复 |

### 8.5 互补修复模式：函数出口插入显式清理（`--repair exit-reset`）

当业务运行期间环上每条边均须保持强持有（改任一字段为 `weak_ptr` 均会引发提前析构）时，可使用 `--repair exit-reset --format json`。分析器针对主翻译单元中的 `void` 入口函数，收集最外层局部强句柄及其直接访问的强指针字段作为候选原子 `if (owner) owner->field.reset();`（插桩位置为函数末尾 `}` 之前）。Z3 按清理语句条数从少到多枚举组合，在内存中自动改写源码、重新解析并按同一组回收与业务契约重跑全路径验证，成功时返回 `VERIFIED_WITHIN_BOUNDS` 及可直接应用的源文件字节偏移补丁。字段弱化与出口显式清理目前分别独立寻优。

---

## 9. 真实开源库专项协议（BehaviorTree.CPP、Boost.Signals2、spdlog）

在通用语言子集之外，针对三大真实 C++ 开源库的上游头文件与典型生命周期缺陷，分析器实现了经指纹校验的专项建模与修复支持：

1. **BehaviorTree.CPP 4.6.2（`Blackboard` 父子链、借用视图与持久缓存）**：
   - 支持 `Blackboard::create` 父子实例关联、字面量键 `set/get/unset`、`parent()` / `rootBlackboard()` 导航及 `getAnyLocked()` 作用域借用视图；自动识别显式 `unset` 清理前的无根父子环回收观察点（`before_blackboard_cleanup`）。
   - 在 `--repair maxsmt-cegis` 下，可将直接保活到期对象的局部 `static` 或 `thread_local` 强缓存纳入联合弱化求解，重执行验证导航、表项与弱观察器轨迹一致性，并输出头文件/实现文件字节级类型替换补丁。
2. **Boost.Signals2 1.82.0（具名槽、派发期增删与递归重入派发）**：
   - 精确建模 `signal::connect` 的闭包副本快照、注册编号快照边界、回调内 `disconnect()` / `disconnect_all_slots()` 即时撤销后续派发、派发期新注册槽延迟至下一轮可见以及回调递归触发同一 `signal` 的活动帧持有关系。
3. **spdlog 1.14.1（同步回调 sink、异步线程池关停、双向字段约束与持久缓存）**：
   - 建模 `callback_sink_st` 与 `details::log_msg`（级别枚举与平台线程号符号值），支持 `--spdlog-fenced-through LINE` 同步前缀截取与默认入口线程池 FIFO 排空关停协议（检验池释放期限、在途消息保活执行者、排空后释放等五项契约）。
   - 支持**双向所有权修复**：既可将超期保活线程池的 `async_logger::thread_pool_` 弱化为 `weak_ptr` 并在读取点补 `lock()`，也可识别消息弱指针无法保活阻塞工作者的反向缺陷而禁止弱化（或恢复强持有），同时支持静态/TLS 缓存槽弱化修复。

---

## 10. JSON 诊断报告规范与性能剖析接口

### 10.1 JSON 输出层次结构

| 层次 | 主要字段与约定 |
|---|---|
| 请求与完成状态 | `entry`、`source`、`engine`（固定 `"symbolic"`）、`constraint_backend`（`"smt"` / `"interval"`）、`limits`、`cutoffs`、`analysis_status`（`"complete"` / `"inconclusive"`）、`limitation`、`boundary_reached` |
| 循环摘要 | 常规 JSON 分析报告仅在指定 `--loop-summary` 时增加 `summarized_loops`，按原程序各路径实际进入摘要的次数累加。该值不含候选重执行次数，也不代表跳过的迭代数 |
| 探索工作量与求解统计 | `explored_states`、`predicate_queries`、`peak_call_depth`、`frame_pushes`/`frame_returns`、`smt_statistics`（Z3 版本与 `sat`/`unsat`/`unknown`/`timeout` 计数）、`solver_profile`（`path_queries`、`optimization_queries`、`solver_us`） |
| 诊断分量（`diagnostics[]`） | `boundary_line`、`ownership`、`confidence`、`roots`、`smt_conditions`、`witness`（按入口形参名给出可直接复现的具体布尔/整数输入）、`objects`、`edges`、`candidates` |
| 回收与修复验证 | `recovery_contracts[]`、`release_boundaries[]`、`lifetime_snapshots[]`、`joint_repair`、`repair_verification`、`cegis`（含逐轮 `iterations`、`conflict_core`、`selected` 与 `minimum_verified_cost`） |

例如，运行 `build/linux/spcycle -p build/linux --entry narrow_range --constraint-engine interval --format json examples/symbolic_cases.cpp`，可在对应诊断分量的 `conditions` 中读到触发自环的精确输入范围（用 `4` 或 `6` 调用可复现自环，用 `5` 调用则正常释放）：

```json
{
  "parameter": "n",
  "ranges": [[4, 4], [6, 6]],
  "example_value": 4
}
```

### 10.2 实验消融接口

- `--experiment-independent-guards`（配合 `--constraint-engine smt --format json` 检测模式）：在每个分支仅用当前 SSA 定义独立查询可满足性，离开分支后丢弃历史路径真假约束，用于定量测量路径不敏感拼接导致的误报率（对照数据见 [对照清单](acceptance/phase8/manifest.json) 与 [复跑说明](acceptance/phase8/复现.md)）。
- `--repair maxsmt --propose-only`：仅输出结构最低代价候选而不执行重执行验证（与 `--verify-repair` 互斥），用于测量不经 CEGIS 存活验证时的误弱化比例。

默认五项有界资源预算与架构概览亦见 [README](README.md)。

---

## 11. 回归验证与典型观察点

从仓库根目录按 [README](README.md) 完成构建后，可用下表核对各核心能力观察点。完整基础 47 入口回归脚本与实测数据见 [符号执行回归脚本](tests/symbolic_experiment.py) 与 [基础回归结果](acceptance/m3-fifth/legacy.json)。

| 验收入口或测试项 | 预期观察行为 |
|---|---|
| `two_allocations` / `two_allocations_ring` | 两次同址工厂调用产生两个独立堆实例；仅互相强持有版本在函数出口报告双对象强环 |
| `multiple_summary_targets` | 字段敏感读取第一个实例只得到 `x`，仅在 `x` 上报告自环，不污染第二个实例 `y` |
| `alias_guard` / `impossible_alias` | 拷贝共享同一控制块时条件成立可成环；两次独立分配的指针相等守卫被判定不可达而剪枝 |
| `incompatible_guards` / `compatible_guards` / `narrow_range` | 排除互斥分支拼环误报，保留可共存强边，并导出真实 C++ 程序可复现的布尔或整数见证 |
| `clear_before_exit` / `return_owner` | 出口前显式拆环判无环；经返回值传出时 `roots` 标记为 `return` 豁免 |
| `shared_return_field` | 多环共用同一回边字段声明时，给出 1 个全覆盖候选与 2 个部分覆盖候选 |
| `refresh_cycle` / `write_cycle` / `spdlog_pending` | 区分允许过期跳过、必须完成写入及异步在途消息保活，拒绝会导致提前析构或丢写的弱化方案 |
| `escapes` / `nonlinear` / 极小预算测试 | 不可见调用外逸、可达算术未定义行为、状态预算耗尽分别保守返回 `inconclusive`；非法参数返回退出码 `2` |
| 原生运行时交叉验证 | CTest 编译真实 C++ 强/弱引用及出口清理版本，使用 `weak_ptr` 观测析构并核对业务契约 |
| [双环修复回放](tests/repair_replay.py) | 穷举四组输入。只弱化一个字段时必须报告可原生复现的残余环，双字段弱化与实际出口补丁均须释放对象。将状态预算限制为 1 时两种修复均须返回 `UNVERIFIED` |

全量测试依次覆盖双平台 CTest 回归及基础 47 入口默认配置，严格区分 TP、TN、FP、FN 与 `inconclusive`（未决单列计入分母）。完整实证评测汇总见 [README](README.md)。
