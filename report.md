# spcycle 技术实现报告：C++17 智能指针所有权符号执行与契约保持修复

> 本文面向课程评审与源码阅读者，重点说明 `spcycle` 的形式化建模、核心算法、数据结构与工程权衡。外部命令行参数与 JSON 接口规范请见 [SPECIFICATION.md](SPECIFICATION.md)，构建与完整实验数据请见 [README.md](README.md)。

---

## 一、问题建模与三值有界语义

`spcycle` 关注两种不同的生命周期问题。无根强引用环会让一组对象在外部已经无法访问它们时仍相互持有。局部静态缓存或回调队列中的对象可能仍然可达，却已超过用户指定的释放期限。检查后者需要显式的业务契约。

修复目标是在给定候选空间内，以尽量低的代价消除目标环，并满足用户声明的存活、释放和交付要求。验证结论仅覆盖支持的语言语义和完整探索的路径，无法推断未声明的业务需求。

1. **三值有界判定语义（有环 / 确认无环 / 未决）**
   每个入口默认最多探索 10,000 个状态，活动调用深度上限为 16，普通循环最多展开 5 次。单次求解和入口分析的超时分别为 1 秒和 60 秒。截断、未建模的所有权影响或可达的未定义行为都可能使结果为 `inconclusive`。此时已经找到的路径证据仍可保留。只有分析完成、到达指定边界且没有环诊断时，才能据此判定在该范围内无环。
2. **控制块与存储指针分离**
   C++17 的别名构造函数（aliasing constructor）允许一个 `shared_ptr` 延长对象 $A$ 的生命周期、同时指向对象 $B$ 的子成员。因此，每个智能指针句柄在状态中拆分为两个可空分量：
   - **`OwnerGroup`（控制块身份）**：决定强引用计数归属，由分配位置、调用上下文和路径内的动态分配序号等信息共同标识。同一行多次分配可以产生不同的实例；
   - **`StoredAddress`（存储地址）**：决定解引用 `->` 访问哪块内存及嵌套字段槽位。
3. **释放边界与无根环判定**
   作用域退出时，引擎移除相应局部强根，并级联释放强引用计数归零的对象。默认在入口退出时检查剩余强引用图。中间观察点只反映当时的状态，仍在作用域内的局部持有者继续保活对象。`release_by` 另行检查指定对象是否如期释放，不要求对象处于环中。

---

## 二、系统架构与源码导读

系统按“前端降级 → 路径符号执行 → 约束求解 → 摘要与协议 → 修复合成”五层组织，编译为独立静态库 `spcycle_core` 与命令行入口 `spcycle`：

```text
C++17 源码 + compile_commands.json
   │
   ▼
[1. 前端与 CFG]        src/frontend/cfg.cpp, compilation_db.cpp
   │  libclang 解析 AST，降级为带显式作用域销毁边的控制流图
   ▼
[2. 路径符号执行引擎]  src/engine/executor.cpp, path_state.cpp, ownership_graph.cpp
   │  维护显式调用栈、符号堆、强/弱边与预算；边界处调用 Tarjan SCC 判环
   ├─► [3. 约束求解后端]  src/smt_solver.hpp, smt_integers.hpp, constraints/
   │      Z3 定宽位向量 SSA 建模 + UNSAT Core 剪枝 + SAT 模型复用（附 interval 对照）
   ├─► [4. 摘要与库协议]  src/summaries/ (container / closure / callback / library / protocol)
   │      标准容器、闭包、声明式 JSON 队列摘要与三大开源库解耦协议状态
   ▼
[5. 契约保持修复闭环]  src/field_usage.hpp, repair/joint_repair.cpp, cegis.hpp, repair/exit_reset.cpp
      UseIndex 静态保护 → MaxSMT 拓扑序选解 → 反事实符号验证 + 原生重放 CEGIS / 出口 reset 合成
```

核心目录与关键文件职责如下：

| 目录 / 文件 | 核心类型或函数 | 职责说明 |
|---|---|---|
| `src/frontend/cfg.{hpp,cpp}` | `ControlFlow`、`Block`、`Event` | 将 libclang AST 降级为结构化 CFG，显式插入作用域离开与提前 `return` 的局部销毁边 |
| `src/engine/path_state.{hpp,cpp}` | `PathState`、`FactorySummaries` | 保存局部变量槽、符号堆、调用上下文、循环计数和外逸记录，执行所有权转移 |
| `src/engine/executor.{hpp,cpp}` | 工作表、调用帧与主循环 | 驱动 BFS / DFS / 覆盖引导搜索，执行可选纯标量状态合并（`--state-merge`）与预算控制 |
| `src/engine/ownership_graph.cpp` | `cyclic_components()` | 在释放边界基于强边构建有向图，运行 Tarjan 算法提取所有含自环或大小 $>1$ 的强连通分量 |
| `src/smt_solver.hpp` | `SmtSolver`、`SmtPath` | 路径级 SSA 变量定义、未定义行为条件检查、选择子复用、UNSAT Core 剪枝与模型复用 |
| `src/field_usage.hpp` | `UseIndex` | 翻译单元级流不敏感定义-使用索引，识别 `MustOwn`（禁改）与 `LikelyBorrow`（优先弱化） |
| `src/repair/joint_repair.cpp` | `JointRepair::solve()` | 构造 Z3 `optimize` MaxSMT 问题，用拓扑序约束一次性切断所有交织强环 |
| `src/cegis.hpp` | `CegisSearch::run()` | 协调“选解 → 符号重执行 → 管道原生重放 → 冲突核心提取 → 阻塞重选”多轮闭环 |
| `src/repair/exit_reset.cpp` | `synthesize_exit_reset()` | 基于 libclang 内存覆盖层在 `void` 出口前合成最小基数的 `reset()` 清理补丁 |

---

## 三、核心算法与实现细节

### 3.1 前端 AST 降级与显式作用域销毁 CFG

libclang 仅提供 AST 游标而不直接暴露带 C++ RAII 析构语义的 CFG。`ControlFlow`（`src/frontend/cfg.hpp`）将受支持的语句子集降级为由 `Block` 构成的显式控制流图，包含 `Statement`、`Branch`、`Leave`、`Return`、`Call`、`While`、`CountedLoop`、`SequenceLoop` 等事件类型。

实现上的关键处理是**把隐式析构显式化**：每个词法块退出时都会生成 `Leave` 节点并记录待销毁局部变量列表 `drop`；遇到提前 `return` 时，前端沿当前词法作用域栈逐层串联所有外层 `Leave` 节点，再跳至函数出口。这样，提前返回路径与正常退出路径复用完全一致的局部根销毁与引用计数级联逻辑，避免遗漏半途退出导致的强环（例如 `examples/cycles.cpp` 中的 `early()`）。

#### 可选的幂等循环摘要

例如，[six_iterations](examples/cycles.cpp#L439) 将同一条 `p->next = p` 执行 6 次。每次赋值都覆盖同一个字段槽，最终只留下一个强引用。默认模式按原预算展开，尝试第 6 次时会返回未决。启用 `--loop-summary` 后，工具可以直接计算这个循环的所有权效果。

[前端](src/frontend/cfg.cpp) 只为受限的计数循环生成摘要路径。在分支选择不变的一段迭代中，每次写入的目标和右值都固定，且各条写入按原顺序执行。即使两个变量指向同一对象，同一槽最终也由最后一次写入决定。设这一段中一轮对所有权状态的变换为 $F$，则 $F(F(H))=F(H)$。零次执行保留原状态，正次数执行一轮即可。若循环次数固定，且只有一个随计数器单调变化的条件（如 `i < cut`），首轮和末轮就能覆盖所有非空阶段。对 `i < n` 这样的符号上界，首次分支的路径约束仍然保留，用于后续分支求解。

[执行器](src/engine/executor.cpp) 还会检查每个写入基址是否保活实际访问的分配实例。存在跨对象别名、字段读取、移动、可能多次切换的分支或分配时，无法直接使用上述推理。修复验证按修改后的字段语义重新执行；若契约需要观察循环内的每次访问，就回到逐次展开。例如，第一次清空字段前对象仍然存活，第二次访问前可能已经析构。对应的[回归样例](tests/loop_summary_cases.cpp)覆盖了这种情况。完整限制见[规格说明](SPECIFICATION.md#3-执行状态与对象身份)。

### 3.2 路径敏感符号执行与所有权图判环

执行器（`src/engine/executor.cpp`）维护待探索的 `PathState` 工作表，支持 BFS、DFS 与未覆盖基本块优先（`coverage`）三种策略：

- **上下文敏感与强更新**：每次进入函数调用或空参工厂链（`FactorySummaries::resolve`），都将调用点压入显式调用栈 `context`（默认上限 16），确保同一分配点在不同调用路径下生成不同的 `OwnerGroup` 身份；对已知单一对象的字段写入直接执行强更新（Strong Update），准确反映后续 `reset()` 或覆盖写入对环的拆除。
- **边界级联释放与 Tarjan 判环**：到达释放边界时，引擎先移除已退出作用域的局部强根，按强引用计数迭代回收计数归零的对象及其出边；随后调用 `cyclic_components()`（`src/engine/ownership_graph.cpp`）执行标准 Tarjan 强连通分量算法，筛选满足 $|C| > 1$ 或存在自环（`self[v]`）的分量 $C$，再检查外部根、返回值与函数内局部静态强根（`static_local`）是否可达 $C$，区分无根环、外部持有的环和可能存在未知外部根的环。释放期限由独立的契约检查判定。

### 3.3 路径 SSA 位向量求解与两级缓存

为避免分支复制时重复克隆整个 Z3 上下文，`SmtPath`（`src/smt_solver.hpp`）本身只持有指向本次执行共享的 `SmtSolver` 公式池的下标列表 `assumptions` 与一份自洽的见证赋值 `witness`。核心设计有三点：

1. **Selector 驻留与增量求解**：每条新路径条件 $\varphi$ 经过驻留去重后分配唯一布尔选择子 $g_i$，向单一 `z3::solver` 添加永久蕴含 $g_i \Rightarrow \varphi$；检查某条路径可行性时仅以 `assumptions` 对应的选择子列表调用 `check(assumptions)`，兄弟路径互不污染。
2. **路径 SSA 与定宽位向量**：变量重新赋值通过 `define()` 生成递增版本符号 `ssa_<id>_<version>`，整数运算映射到 8–64 位 `BitVec`，并在翻译一元/二元算术时同步生成未定义行为断言（如 `bvmul_no_overflow` 与 `bvmul_no_underflow` 检查有符号乘法溢出），触发时记录未定义行为并保守转入未决。
3. **两级缓存剪枝**：
   - **UNSAT Core 蕴含剪枝**：每当某路径不可满足，调用 `remember_conflict()` 提取 `solver.unsat_core()` 中的选择子下标集合并按长度有序缓存（上限 1,024 条，新核心会移除被其真包含的旧核心）。后续路径只要包含任一已知冲突核心即直接剪枝，免去 Z3 调用。
   - **SAT 模型复用**：缓存最近可满足路径的 `z3::model`（`recent_models`）；新路径先在已有模型上直接求值，若全部 `assumptions` 均为真则直接复用该模型。

在 36 个路径测试入口的消融实验中，两级缓存将 Z3 调用次数由 346 次降至 211 次（**-39.0%**），且判定结果完全一致。

### 3.4 契约保持的安全修复闭环

单纯按图结构选取代价最低的断环字段把 `shared_ptr` 改成 `weak_ptr`，可能破坏运行期对象存活契约。`spcycle` 将静态保护、MaxSMT 寻优、反事实符号验证与原生重放组合成完整修复闭环：

1. **静态字段使用分析（`UseIndex`）**
   [UseIndex](src/field_usage.hpp) 追踪字段的读取、传递和外逸。默认情况下，通用求解器禁止弱化 `MustOwn` 字段。若对象作为接收者传给未建模调用，工具记录未知用途，单凭这条证据不会直接禁止修改。证据不足时仍须复核候选。`LikelyBorrow` 只在主代价相同时影响排序。
2. **MaxSMT 拓扑序断环编码（`JointRepair::solve`）**
   在可证明执行轨迹保持不变时，`src/repair/joint_repair.cpp` 为每个候选字段 $f$ 引入布尔变量 $e_f$（取真表示改为 `weak_ptr`），为每条路径快照的每个目标强连通分量内的对象 $u$ 引入整型序变量 $r_u$。对分量中每条由字段 $f$ 产生的强边 $(u \to v)$，添加硬约束：
   $$e_f \;\lor\; (r_u < r_v)$$
   由于有向环上不可能存在严格递增的整数拓扑序，该约束迫使求解器**一次性切断所有交织强环**（包括八字形双环与三节点环），无需逐环枚举。同一字段声明在不同路径和实例间共享一个决策，代价只计一次。若弱化可能改变执行轨迹，求解器不会用原图排除其他非空修改组合，候选需通过重执行检验。
   优化目标通过单目标整数权重缩放（`cost_scale` 主代价 > `tie_scale` 借用偏好 > `bit` 确定性破平）写入 `z3::optimize` 软约束，并在求解后显式校验证明下界等于上界（`opt.lower == opt.upper`），避免因求解器提前中断返回次优解。
3. **CEGIS 闭环与冲突核心提取（`CegisSearch::run`）**
   `src/cegis.hpp` 将 MaxSMT 选出的候选集合交由反事实符号重执行器验证（在所有可行路径上模拟将该字段改为 `weak_ptr` 后是否仍满足存活与交付契约）：
   - 若验证通过，直接返回 `VERIFIED_WITHIN_BOUNDS`；
   - 若发现违约反例，经 `--replay-stdio` 管道向外部重放适配器（`cegis_replay.py` / `demo/compile_oracle.py`）发送 JSON 请求并等待单字节回执（`'C'` 确认违约、`'M'` 不一致、`'U'` 未知）；
   - 一旦原生重放确认违约且满足单调存活前提，`CegisSearch` 逐一尝试从当前候选集 `core` 中移除单个字段并复核，只在删除后仍能复现同一违约时保留这次缩减，得到**冲突核心** $K \subseteq S$，向下一轮 MaxSMT 添加阻塞子句 $\bigvee_{f \in K} \neg e_f$，一次性排除所有包含 $K$ 的超集组合。这种删除法不保证字段数全局最少。若无法安全泛化，则只排除已确认的候选。没有接入重放驱动且首轮发现反例时，工具返回 `UNVERIFIED` 和 `replay_required`。在 8 字段基准测试中，该策略将 CEGIS 迭代从 8 轮压缩至 2 轮（**-75.0%**）。
4. **互补路线：出口显式清理合成（`synthesize_exit_reset`）**
   当环上每条边在业务执行期间都必须保持强引用（纯字段弱化无解）时，`src/repair/exit_reset.cpp` 扫描局部 `shared_ptr` 成员访问生成候选原子语句 `if (owner) owner->field.reset();`，借助 libclang 内存覆盖层（`TrialUnit`）在 `void` 入口末尾 `}` 前直接插桩重解析（保持原行号与契约位置不变），并用 `z3::optimize` 寻找通过全路径验证的最少 `reset()` 集合。

---

## 四、多库协议解耦与声明式摘要

外部调用的建模分为两类。

- **声明式 JSON 队列摘要（`src/summaries/library_summary.cpp`）**：允许用户通过 `--library-summaries` 声明单槽/多槽回调队列的入队、派发与清空操作，用于建模通用异步任务池与延迟回调链；
- **解耦的协议状态单元（`src/summaries/protocol_states.hpp` 及 `blackboard_transfers.cpp`、`signals2_model.hpp`、`spdlog_schedule.hpp`）**：将 BehaviorTree.CPP 订阅句柄、Boost.Signals2 具名槽/递归派发以及 spdlog 同步回调槽的状态转移封装为独立单元，与核心 `PathState` 指针/堆模型解耦，在[受控库实验](acceptance/phase25/scorecard.json)中，26 个阳性样例均检出并完成了实际修复验证。

---

## 五、工程权衡与性能瓶颈剖析

1. **为什么 Z3 不是主要耗时瓶颈？**
   在独立布尔分支压力测试（$n = 9$ 个独立分支、探索 4,091 个状态）中，开启两级求解缓存后 Z3 查询数从 3,066 降至 2,044（**-33.3%**），但总墙钟耗时仅从 4.09 s 降至 4.05 s。[首轮计时](acceptance/classroom/scale.csv)中求解器耗时从 237 ms 降到 168 ms，两者占总耗时均不足 6%。其余时间未按操作细分，尚不能量化状态复制和语句解释各自的占比。后续可以分别计时，评估写时复制与等价状态合并的收益。
2. **模块化静态库拆分**
   将原先耦合的头文件实现拆分为 19 个独立编译单元组成的静态库 `spcycle_core` 后，修改 CLI 层的增量编译耗时中位数从 16.422 s 降至 2.076 s（**-87.4%**），显著提升了开发与回归迭代效率。
3. **明确的能力边界**
   当前版本聚焦单翻译单元内可见的直接调用、局部/局部结构体容器及确定性延迟回调，尚未建模虚函数多态分发（CHA/RTA）、跨翻译单元函数摘要、C++ 异常栈展开与多线程并发交错；涉及这些特性的程序超出当前保证范围。

---

## 六、实证评测结论索引

各项结果按对应的实验版本记录，复验入口和离线审计命令见 [README.md 第五章](README.md#五实证评测结果)：

- **双平台全量回归**：Linux CTest **33/33**（含 9 项真实开源库集成测试）、Windows CTest **24/24**，零跳过；基础 47 入口回归 0 误报、0 漏报（3 例按设计保守报未决）。
- **核心模块消融（原生穷举真值）**：路径约束上累计 SMT 达到 **36/36**（对照独立分支 8/36、区间域 6/36）；修复上 CEGIS 达到 **26/26** 最低代价安全弱化（对照单轮 MaxSMT 15/26），叠加 `exit-reset` 解决 27/30。
- **工具对照与稀有路径**：14 例配对基准上 `spcycle` 检出 **7/7**（Clang SA 0/7，GCC LSan 1/7，Clang ASan+LSan 单输入 3/7）；28 例扩展对照中命中 `1/65,536` 稀有路径 **6/6**（随机/libFuzzer 0/6）并检出静态缓存与中间期限超期保活 **8/8**，0 误报。
- **独立未见测试集（冻结二进制零样本验收）**：覆盖双对象环、三节点环、八字形双环、尾部保活与延迟队列共 **15 对（30 个程序）**，首次检出 **15/15**、首次自动实修重编译验证 **15/15**、阴性误报 **0/15**、未决 **0/30**。
