# spcycle：C++17 智能指针所有权符号执行与安全修复验证

> 面向 C++17 `std::shared_ptr` / `std::weak_ptr` 强引用环与超期保活问题的路径敏感符号分析、安全弱化修复与出口清理工具。

[展示文稿 PDF](slides.pdf) · [Beamer 源稿](slides.tex) · [离线交互演示](demo/index.html) · [规格说明](SPECIFICATION.md) · [总验收报告](acceptance/验收报告.md) · [操作与测试日志](docs/操作与测试日志.md) · [完善方案](docs/完善方案.md)

---

## 一、项目背景与核心技术

现代 C++ 依赖 `std::shared_ptr` 管理堆对象生命周期，但跨条件分支、跨函数调用、经容器/回调或函数内静态缓存形成的**强引用环**与**超期保活**，仍会导致对象及底层资源无法按期释放。现有方法存在两类明显缺口：

- **检测缺口**：默认静态检查器（如 Clang Static Analyzer）缺少路径敏感的引用计数模型，容易漏报或误报；动态泄漏检测工具（如 LeakSanitizer）高度依赖测试输入覆盖，面对 `1/65,536` 这类稀有触发路径难以命中，且对“仍被静态缓存持有”或“中途未按业务期限释放、但程序退出前已释放”的情况不会报警。
- **修复缺口**：仅消除泄漏报告不足以保证程序行为正确——只按图结构挑选改动最小的字段改为 `std::weak_ptr`（下称**字段弱化**），可能在某条执行路径上导致对象在业务检查点之前**提前析构**或异步回调丢写。

`spcycle` 构建了从缺陷检测到修复验证的完整闭环：
1. **三值有界符号检测**：在释放边界（默认函数退出处，或用户指定的 `release_by` 检查点）沿可行路径精确模拟控制块与存储指针的强/弱引用关系及引用计数归零后的联动释放，输出附带具体触发输入的 JSON 诊断；遇到预算上限、超时、可达的未定义行为或未建模语法时，保守返回 `inconclusive`（未决）而非猜测结论。
2. **契约保持的安全修复（CEGIS 与出口清理）**：先通过 MaxSMT（带权重的可满足性优化求解）以拓扑序约束选出改动代价最小的断环字段，再对候选修改进行符号模拟验证与实际编译运行核查；若发现违约反例，提取导致违约的**最小冲突核心**并一次性排除所有包含该冲突字段的候选组合。对于业务期间必须保持强引用的环，额外提供 `--repair exit-reset`，在函数出口前自动合成最小数量的 `reset()` 清理语句。

### 核心技术模块一览

| 技术模块 | 核心设计与实现 | 对应源码 |
|---|---|---|
| **有界三值检测引擎** | 基于符号执行进行精确缺陷发现：无截断且无对象逃逸时输出可复现的具体触发输入；触及预算上限或未建模调用时保守返回 `inconclusive` | [executor.cpp](src/engine/executor.cpp)、[diagnostics.hpp](src/diagnostics.hpp) |
| **流/域敏感指针与所有权图** | 将智能指针拆分为**控制块（`OwnerGroup`）**与**存储地址（`StoredAddress`）**，支持别名构造、`weak_ptr::lock()`、函数内局部静态强根（`static_local`），以及释放边界的 Tarjan 强连通分量（SCC）与外部根可达判定；核心 `PathState` 与多库协议状态彻底解耦 | [path_state.hpp](src/engine/path_state.hpp)、[protocol_states.hpp](src/summaries/protocol_states.hpp)、[diagnostics.hpp](src/diagnostics.hpp)、[recovery_contracts.hpp](src/recovery_contracts.hpp) |
| **过程间分析、容器与回调摘要** | 使用显式活动调用栈（默认深度 16）精确匹配调用与返回并写回引用参数；支持局部变量与局部结构体成员标准容器、显式捕获 lambda、有序回调列表跨函数传递、JSON 声明式库摘要及独立解耦的三大开源库协议转移单元 | [container_model.cpp](src/summaries/container_model.cpp)、[closure_model.cpp](src/summaries/closure_model.cpp)、[callback_sequence.cpp](src/summaries/callback_sequence.cpp)、[library_summary.cpp](src/summaries/library_summary.cpp)、[protocol_cache.cpp](src/summaries/protocol_cache.cpp) |
| **路径约束与 Z3 求解优化** | 默认累计约束 Z3 后端（`smt`）：路径单赋值（SSA）整数建模、8–64 位定宽位向量、C++17 未定义行为检查、**不可满足核心（UNSAT Core）剪枝**与 **SAT 已有解复用**；保留非关系区间域（`interval`）作对照 | [smt_solver.hpp](src/smt_solver.hpp)、[smt_integers.hpp](src/smt_integers.hpp)、[symbolic_constraints.hpp](src/symbolic_constraints.hpp) |
| **契约保持修复合成** | 以字段唯一标识（USR）为布尔变量、对象拓扑序为整型变量构造 MaxSMT 断环约束，并结合静态字段使用分析（`UseIndex`）；配合符号模拟验证、实际运行复核、最小冲突核心批量排除与 `--repair exit-reset` 出口清理合成 | [joint_repair.cpp](src/repair/joint_repair.cpp)、[cegis.hpp](src/cegis.hpp)、[repair_verification.hpp](src/repair_verification.hpp)、[exit_reset.cpp](src/repair/exit_reset.cpp) |

---

## 二、总体架构与判定边界

```text
C++17 源码 + compile_commands.json（+ 可选 --contracts / --behavior-contracts / --library-summaries）
        │
        ▼
[前端与控制流图] libclang 语法树解析 ──► 带显式作用域销毁边的控制流图（正常退出 / 提前 return）
        │
        ▼
[路径敏感符号执行] 显式调用栈 + 控制块 / 存储指针 / 静态强根 / 容器 / 回调协议状态
                   + 搜索调度（广度优先 / 深度优先 / 覆盖引导）+ Z3 求解与两级缓存
        │
        ▼
[释放边界判定] 销毁局部根并逐层释放无主对象 ──► 强边图 Tarjan 强连通分量 + 外部/静态根可达 + 释放期限检查
        │                                               │
        │                                               ▼
        │                                     诊断 JSON（源码位置、路径条件、具体触发输入）
        ▼
[安全修复闭环（CEGIS 字段弱化 / 函数出口显式清理）]
  MaxSMT 最小代价选解（联动 UseIndex）──► 候选修改符号模拟 ──► 编译并实际运行核查
        ▲                                                              │
        └────────── 确认违约反例，提取最小冲突核心并批量排除错误候选 ◄─────────┘
  （可选模式：--repair exit-reset 在 void 入口退出前合成最小数量 reset() 清理语句）
```

### 关键能力与诊断读法

- **约束引擎与求解加速**：默认使用 `--constraint-engine smt`，同时开启不可满足核心剪枝（`--no-conflict-learning` 可关闭）与已有解复用（`--no-model-reuse` 可关闭）；非关系区间域对照请传入 `--constraint-engine interval`。支持 `--search bfs|dfs|coverage` 搜索策略，以及合并无副作用标量冗余分支的 `--state-merge`。
- **容器、闭包、回调协议与静态强根**：
  - 支持局部变量及简单局部结构体成员中的标准容器（`vector` / `deque` / `list` / `map` / `unordered_map` 存放 `shared_ptr`，常量键）；
  - 支持显式命名捕获 lambda、局部 `std::function`（含单标量参数派发）、有序回调列表与范围遍历、可见辅助函数的值/常引用传参，以及 `--library-summaries PATH` 声明式单槽/多槽队列摘要（示例见 [tests/m3_library.json](tests/m3_library.json)）；
  - 内置 `BehaviorTree.CPP` 订阅句柄、`Boost.Signals2` 具名槽/派发期增删与递归派发、`spdlog` 同步 `callback_sink_st`（含 `log_msg::level` / `thread_id`）及当前源文件中默认初始化的函数内 `static std::shared_ptr<T>`（诊断中标注为 `static_local` 根）。
- **修复模式与可信边界**：
  - `--repair maxsmt-cegis` 结合实际运行复核与最小冲突核心批量排除（`--point-blocking` 可退回逐个组合排除）；默认由静态使用分析 `UseIndex` 禁止弱化必须独占所有权的 `MustOwn` 字段（`--ignore-static-usage` 可关闭）；修复代价支持默认权重 1、手工指定或 `sites` 自动估算（`1 + 读取点数 + 5 × 接口改动数`，敏感性对照见 [demo/cost_sensitivity.json](demo/cost_sensitivity.json)）；
  - `--repair exit-reset --format json` 面向业务期间必须保持强引用的环，在 `void` 入口退出前合成最少条数的 `if (owner) owner->field.reset();` 语句；
  - `VERIFIED_WITHIN_BOUNDS` 表示在当前候选修复空间、业务契约与探索预算内未发现违约，不等价于无界循环或任意未建模外部调用下的全程序形式化证明。
- **如何阅读 JSON 诊断报告**：务必先检查 `analysis_status`、`boundary_reached`、`limitation` 与 `cutoffs`。**只有当 `analysis_status == "complete"` 且 `boundary_reached == true` 时，空的 `diagnostics` 才代表有界探索范围内确认无环。** 完整字段规范见 [SPECIFICATION.md](SPECIFICATION.md)。

| 预算参数 | 默认值 | 含义 |
|---|---:|---|
| `--max-call-depth` | 16 | 最大活动调用栈深度（含入口函数与工厂转发） |
| `--max-loop-iterations` | 5 | 单次函数调用中每个循环最多展开的次数 |
| `--max-states` | 10000 | 单个入口函数最多探索的路径状态数 |
| `--solver-timeout-ms` | 1000 ms | 单次 Z3 路径检查或优化求解的超时上限 |
| `--analysis-timeout-s` | 60 s | 单个入口函数分析的总超时上限 |

---

## 三、从源码构建

构建依赖：CMake 3.20+、C++17 编译器、Python 3.10+、libclang C API 头文件与动态库、Z3（`z3++.h` 及链接库）。以下命令均在仓库根目录执行；CMake 会自动导出 `compile_commands.json`，并构建静态核心库 `spcycle_core`（19 个独立编译单元）与命令行程序 `spcycle`。

### Linux / WSL（Bash）

~~~bash
out=build/linux
cmake -S . -B "$out" -DCLANG_INCLUDE=/mnt/d/LLVM/include \
  -DCLANG_LIBRARY=/usr/lib/llvm-18/lib/libclang.so.1 -DCMAKE_CXX_FLAGS="-O0 -g0"
cmake --build "$out" --parallel 4
ctest --test-dir "$out" -j3 --output-on-failure
~~~

> 标准 Linux 发行版若已装齐 LLVM 18 与 Z3 开发包，可直接用 `-DLLVM_ROOT=/usr/lib/llvm-18`。

### Windows / PowerShell

本机验证工具链为 MinGW-w64、LLVM 与 Z3 4.13.3。若仓库路径包含中文字符，可先用 `subst` 映射到空闲英文盘符以兼容 MinGW Make：

~~~powershell
$env:Path = "D:\mingw64\bin;D:\LLVM\bin;" + $env:Path
python -m pip install --no-deps --only-binary=:all: --target build/z3-sdk z3-solver==4.13.3.0
if ($LASTEXITCODE -ne 0) { throw 'Z3 SDK 安装失败' }
if (Test-Path R:\) { throw '请改用空闲盘符，并同步替换下文的 R:' }
subst R: (Get-Item ..).FullName
if ($LASTEXITCODE -ne 0) { throw '映射项目父目录失败' }
try {
    $src = 'R:/' + (Get-Item .).Name
    $out = "$src/build/win"
    cmake -S $src -B $out -G 'MinGW Makefiles' -DLLVM_ROOT=D:/LLVM "-DZ3_ROOT=$src/build/z3-sdk/z3"
    if ($LASTEXITCODE -ne 0) { throw '配置失败' }
    cmake --build $out --parallel 4
    if ($LASTEXITCODE -ne 0) { throw '编译失败' }
    ctest --test-dir $out --output-on-failure
    if ($LASTEXITCODE -ne 0) { throw '回归失败' }
} finally {
    subst R: /D
}
~~~

---

## 四、快速演示与离线证据核验

### 1. 离线交互演示与一键核验脚本

- **可视化交互演示**：用浏览器直接打开 [demo/index.html](demo/index.html)，可逐步查看 `required_live` 的所有权图变化、两轮修复选解过程与 6 次实际运行记录；本地编译好后也可运行 `python -B demo/replay.py --open`（Windows 可直接双击 `demo/run.cmd`）现场重跑并刷新数据。
- **全量归档离线审计**（仅需 Python 3.10+，跨平台秒级完成）：

~~~bash
python -B demo/check.py                              # 核对演示记录、模块对照、4 批未见测试成绩与基础 47 入口
python -B acceptance/classroom/report.py             # 核对工具对照(14例)、分支扩展性(2×81次)与跳棋历史缺陷
python -B acceptance/classroom/extended/audit.py     # 核对稀有路径与释放期限对照(28例)
python -B acceptance/m3-fourth/audit.py              # 核对第 4 批独立未见测试的冻结哈希、补丁字节与计分
python -B acceptance/m3-fifth/audit.py               # 核对第 5 批复杂环、延迟派发、原生反例和两条修复路线
~~~

### 2. 命令行端到端演示

**演示 A：多变量路径可行性判定与具体输入复现**（[tests/smt_cases.cpp](tests/smt_cases.cpp)）

~~~bash
out=build/linux
for entry in exclusive_pair feasible_pair; do
  "$out/spcycle" -p "$out" --entry "$entry" --format json "$PWD/tests/smt_cases.cpp" > "$out/$entry.json"
done
# exclusive_pair: 0 条诊断（x > y 与 y >= x 矛盾，路径不可达）
# feasible_pair:  1 条诊断（导出具体输入 y < x < 0，运行 "$out/smt_replay" feasible_pair <x> <y> 可复现 cycle）
~~~

**演示 B：修复验证拒绝导致提前析构的最便宜字段**（[tests/variant_cases.cpp](tests/variant_cases.cpp#L92)）

~~~bash
out=build/linux
g++ -std=c++17 -DNATIVE_REPLAY tests/variant_cases.cpp -o "$out/live-original"
g++ -std=c++17 -DNATIVE_REPLAY -DWEAK_A tests/variant_cases.cpp -o "$out/live-weak-a"
python3 cegis_replay.py --oracle python3 \
  --oracle-arg acceptance/required_live_oracle.py \
  --oracle-arg "$out/live-original" --oracle-arg "$out/live-weak-a" -- \
  "$out/spcycle" -p "$out" --entry required_live --format json \
  --repair maxsmt-cegis --replay-stdio \
  --repair-cost tests/required_live.costs --behavior-contracts tests/variant.behavior \
  "$PWD/tests/variant_cases.cpp"
# 第 1 轮尝试将 Node::a(代价 1) 改为 weak_ptr -> drop=true 时对象在第 98 行提前析构，经实际运行确认后排除
# 第 2 轮改选 Node::b(代价 5) -> 通过所有路径的存活契约与拆环验证
~~~

**演示 C：声明式库摘要与函数出口清理合成**（[tests/m3_library.json](tests/m3_library.json)）

~~~bash
"$out/spcycle" -p "$out" --entry summarized_dispatch_cycle \
  --library-summaries tests/m3_library.json --repair exit-reset --format json \
  "$PWD/tests/m3_callbacks.cpp"
~~~

---

## 五、实证评测与结果口径

所有评测严格区分**冻结版本在独立未见测试集上的首次零样本成绩**与**补齐建模规则后的已知样本复测成绩**，绝不混用开发集与泛化指标；所有未决（`inconclusive`）样本均如实计入分母。

### 1. 双平台回归测试与基础 47 入口

- **双平台全量测试（CTest）**：Linux **33/33**（含 9 项真实上游开源库集成测试与静态局部强根回归）、Windows **24/24**，均零跳过。[Linux 测试记录](acceptance/m3-fifth/linux.xml) · [Windows 测试记录](acceptance/m3-fifth/windows.xml)
- **基础 47 入口回归**：非关系区间域（`interval`）与默认 SMT（`smt`）两种后端均达到**正确检出 19、正确判无环 25、误报 0、漏报 0、未决 3**（其中 2 例涉及未建模外部调用，1 例涉及非线性运算/未定义行为）。[逐项结论](acceptance/m3-fifth/legacy.json)

### 2. 核心模块对照实验（原生穷举真值）

在冻结的 36 个路径测试入口（6 类条件 × 3 对，通过穷举全部 64 组输入确定真实结果）与 30 个修复任务（10 种引用图 × 3 变体，穷举 232 组字段与输入组合确认其中 26 个存在安全弱化解、4 个无法仅靠弱化修复）上进行模块对照（[复现步骤](acceptance/phase8/复现.md) · [计分记录](acceptance/phase8/scores.json)）：

| 路径约束策略（36 个测试入口） | 判定正确 | 误报 | 未决 | 阳性检出 / 18 |
|---|---:|---:|---:|---:|
| 独立分支（不累计历史路径条件） | 8/36 | 9 | 19 | 8/18 |
| 非关系单变量区间域（`interval`） | 6/36 | 0 | 30 | 3/18 |
| **累计路径约束 SMT（`smt`）** | **36/36** | **0** | **0** | **18/18** |

| 修复策略（30 个任务，其中 26 个可弱化） | 找到安全解 | 误弱化 | 说明 |
|---|---:|---:|---|
| 仅验证 MaxSMT 首选方案 | 15/26 | 0/15 | 首选方案违反存活契约时直接放弃 |
| **反例反馈后 CEGIS 重新选解** | **26/26** | **0/26** | 全部达到穷举最低安全代价，另 4 例确认弱化无解 |
| **叠加 `--repair exit-reset` 出口清理** | **27/30** | **0/27** | 攻克 1 例纯弱化无解任务 `edit_08_2`（其余 3 例原程序在出口前已违约） |

### 3. 工程与求解优化收益及扩展性边界

| 优化与测试项目 | 优化前 | 优化后 | 收益与边界说明 |
|---|---:|---:|---|
| 拆分静态核心库后修改 CLI 的增量编译耗时（Linux 中位数） | 16.422 s | **2.076 s** | **-87.4%**（将单一大文件拆分为 `spcycle_core` 静态库与独立模块，[验收记录](acceptance/improvements/验收.md)） |
| 开启求解缓存后 36 个路径测试的 Z3 调用次数 | 346 次 | **211 次** | **-39.0%**（不可满足核心剪枝降 10.1% + 已有解复用再降 28.9%，结论完全一致） |
| 开启冲突核心剪枝后 8 个候选字段搜索的修复轮次 | 8 轮 | **2 轮** | **-75.0%**（发现某字段违约后，一次性排除所有包含该字段的候选组合） |
| 独立布尔分支压力测试（`n = 9` 个独立分支） | 3,066 次查询 | **2,044 次查询** | 查询数 **-33.3%**，但探索状态数仍为 **4,091**（总耗时 `4.09 s → 4.05 s`，>94% 消耗在状态复制与语句解释）；`n = 10` 正常完成，`n = 11` 触发状态上限 `10,000` 并诚实报 `inconclusive`（[曲线图](acceptance/classroom/scale.svg) · [原始数据](acceptance/classroom/scale.csv)） |

> **关键结论**：求解缓存可显著减少 Z3 调用次数，但**无法消除路径数量随独立条件数呈指数增长的本质瓶颈**；预算截断机制保证了超界时诚实报告未决，而非给出误导性结论。

### 4. 与静态/动态工具对照、稀有路径与释放期限评测

**（1）14 个配对基准程序对照（7 个有环 / 7 个无环，[复验记录](acceptance/classroom/复验.md)）**

| 工具与运行方式 | 检出 / 7 | 漏报 / 7 | 误报 / 7 | 说明 |
|---|---:|---:|---:|---|
| **spcycle（默认 SMT）** | **7** | **0** | **0** | 单入口符号分析，未决 0/14，输出具体触发输入 |
| Clang Static Analyzer（默认配置） | 0 | 7 | 0 | 对裸 `new` 泄漏有效，但未对 `shared_ptr` 引用环建模 |
| GCC 独立 LeakSanitizer | 1 | 6 | 0 | 运行 `false` 与 `true` 两个输入的并集结果 |
| Clang AddressSanitizer + LeakSanitizer（仅传 `false`） | 3 | 4 | 0 | 依赖输入覆盖，漏掉 4 例需要 `true` 才能触发的环 |
| Clang AddressSanitizer + LeakSanitizer（覆盖两输入） | **7** | **0** | **0** | 覆盖全部输入时与 `spcycle` 结果一致 |

**（2）28 个扩展对照程序：稀有路径与显式释放期限（14 对，[完整报告](acceptance/classroom/extended/复验.md)）**

| 样本组 | 对比方法（LeakSanitizer） | spcycle（更新前冻结版） | spcycle（最终版，含 `static_local`） | 关键说明 |
|---|---|---|---|---|
| **稀有路径**（6 对，`1/65,536` 唯一解） | 随机测试 / libFuzzer（3 种子×256 次）均 **0/6**；穷举全部输入 **6/6** | **6/6** | **6/6** | 6 个求解输入均经 LeakSanitizer 实际运行复现；在此 16 位小输入空间上，穷举（104 ms）快于符号分析（201 ms） |
| **缓存超期**（4 对，显式期限） | 退出扫描与主动扫描均 **0/4** | 3/4（2/8 未决） | **4/4**（0 未决） | 对象仍被缓存持有，不属于常规不可达内存泄漏；最终版补齐函数内静态强根建模（原样本复测） |
| **中间期限**（4 对，显式期限） | 退出扫描与主动扫描均 **0/4** | **4/4** | **4/4** | 函数退出前环已断开，故 LeakSanitizer 不报警；显式 `release_by` 捕获中途延迟释放 |

> 全部 14 个无环阴性对照均为 0 误报；后两组检验的是用户声明的业务释放期限，不应视为 LeakSanitizer 的常规泄漏漏报。

**（3）真实开源项目历史缺陷验证（`VKarpick/checkers` 提交 `26431bc`，[复验记录](acceptance/classroom/复验.md)）**
- 直接分析原头文件 `node.h` 时，因尚未建模基类构造函数，工具诚实返回 `inconclusive`；
- 在手工简化的父子节点模型上，`spcycle` 第 1 轮拒绝弱化 `child`（会导致叶节点提前析构），第 2 轮选中 `parent`，与原项目开发者的实际修复提交完全一致；将结论手工映射回原头文件编译并运行两次，业务读写正常，释放根节点后存活对象数由 2 降至 0。

### 5. 真实开源库与独立未见测试集评测

每批独立测试均遵循“先冻结已有二进制 → 预登记新样本与真实运行结果 → 首次零样本运行 → 自动改写源码、重新编译并实际运行核查”的流程。

**（1）三大 C++ 开源库（BehaviorTree.CPP 4.6.2、spdlog 1.14.1、Boost.Signals2 1.82.0）**
- **早期未见模式测试**（4 组新用法）：在尚未建模对应库协议前，分别检出 2/6、0/2、0/3、0/3，全部保持 0 误报（未知语义均保守报未决）。
- **补齐协议模型后的回归测试**：全部 **26/26** 阳性用例均通过检出、自动改写源码补丁、重新编译及实际运行验证，**8/8** 合法阴性对照 0 误报（[汇总计分](acceptance/phase25/scorecard.json)）。

**（2）通用回调、容器与声明式摘要的五批独立未见测试**

| 独立测试批次 | 场景与样本规模 | 首次零样本检出 | 首次零样本实修 | 阴性误报 | 检测未决 | 补齐后复测 | 原始归档 |
|---|---|---:|---:|---:|---:|---:|---|
| 第 1 批 | 事件总线 + 三大库基础回调（4 对） | 1/4（25.0%） | 1/4（25.0%） | 0/4 | 6/8 | 4/4 | [m3](acceptance/m3/复验.md) · [复测](acceptance/m3-followup/复测.md) |
| 第 2 批 | 派发期修改订阅 + 日志消息字段（4 对） | 0/4（0.0%） | 0/4（0.0%） | 0/4 | 8/8 | 4/4 | [holdout](acceptance/m3-dispatch-holdout/复验.md) · [复测](acceptance/m3-dispatch-followup/复测.md) |
| 第 3 批 | 有序回调序列 + 多轮派发（9 对） | 5/9（55.6%） | 4/9（44.4%） | 0/9 | 8/18 | 9/9 | [generalization](acceptance/m3-generalization/复验.md) |
| **第 4 批** | **结构体成员容器 + 跨函数回调 + 三大库双对象环（9 对）** | **9/9（100%）** | **9/9（100%）** | **0/9** | **0/18** | **9/9** | **[m3-fourth](acceptance/m3-fourth/复验.md)** |
| **第 5 批** | **三节点、八字形、间接保活、声明式延迟队列和执行者保活（6 对）** | **6/6（100%）** | **6/6（100%）** | **0/6** | **0/12** | 无需补规则 | **[m3-fifth](acceptance/m3-fifth/复验.md)** |

> 第 4 批（4 对 C++17 事件总线、3 对 Boost.Signals2、各 1 对 BehaviorTree.CPP 与 spdlog）全部 9 份出口清理补丁均经自动改写源码、重编译并独立运行两次验证通过；其中在提前释放订阅句柄的用例（`bus_early_drop_retain`）中，`exit-reset` 在发现首个候选清理点失效后，经符号模拟验证自动改选了有效清理位置。该批结论适用于同步双对象环与出口清理场景。

**第五批的新增证据。** 重构后先冻结程序，再登记 12 个样本并独立运行原生真值。出口清理 4/4，字段弱化 2/2，均经实际改写、默认入口复查、编译与双进程重放。八字形双环需要同时清空两个字段。异步池中，弱化 Task::worker 会丢掉一次必要交付，改弱 Worker::pool 才同时满足交付与释放。给定 JSON 摘要的测试覆盖确定性延迟调度，未验证真实多线程竞争和锁序交错。[逐例计分](acceptance/m3-fifth/scores.json) · [实验边界与完整复跑](acceptance/m3-fifth/复验.md)

---

## 六、已知局限与后续改进方向

当前版本的明确边界与后续改进计划如下（详细路线见 [完善方案.md](docs/完善方案.md)）：

1. **状态归并与循环抽象（应对路径爆炸）**：当前 `--state-merge` 仅合并目标相同、且只涉及标量无副作用计算的冗余分支；一般的**堆同构状态归并**、关系型循环不变量与动态符号混合执行（Concolic）回退仍待实现。
2. **修复空间的联合优化**：`--repair exit-reset` 目前独立于字段弱化（`maxsmt-cegis`）寻优，且仅支持在 `void` 入口退出前插桩，尚未实现两种修复策略的联合最小代价优化，也未支持在提前 `return` 或业务关闭点插桩。
3. **容器、回调与静态强根的建模边界**：标准容器目前覆盖局部变量及简单局部结构体成员；堆对象成员容器、符号键（`key:*`）、自定义分配器、运行期动态初始化的静态变量、线程局部变量（`thread_local`）与任意仿函数仍保守报未决。
4. **多态与全程序分析**：过程间调用目前限于单个源文件内可见的直接函数调用，尚未接入类层次/快速类型分析（CHA/RTA）虚函数分发、跨源文件函数摘要，以及 `std::unique_ptr`、`std::enable_shared_from_this`、在自定义析构函数中手动拆环、C++ 异常展开与多线程并发执行建模。

---

## 七、仓库结构与展示文稿编译

```text
spcycle/
├── CMakeLists.txt          # CMake 构建与 33(Linux)/24(Win) 项 CTest 测试注册
├── README.md               # 项目总览、构建、演示与实证评测汇总
├── SPECIFICATION.md        # 命令行接口、建模边界与 JSON 报告规范
├── cegis_replay.py         # 修复验证阶段调用原生对照程序的桥接脚本
├── slides.tex / slides.pdf # 10 分钟展示 Beamer 源稿与成品 PDF
├── demo/                   # 离线交互演示页、现场重跑、代价敏感性与一致性核验脚本
├── src/                    # 核心源码（cli / core / frontend / constraints / engine / summaries / repair）
├── examples/               # 演示样例（cycles.cpp / field_usage.cpp）
├── tests/                  # C++ 单元测试、Python 回归测试与声明式库摘要示例
├── acceptance/             # 历史回归、独立未见测试、工具对照与扩展实验原始归档
└── docs/                   # 操作与测试日志、完善方案与实验实施方案
```

### 编译展示文稿 PDF

[slides.tex](slides.tex) 为 16:9 中文 Beamer 源稿（内置 `\note{}` 讲者备注），需具备 `ctex`、Fandol 字体与 TikZ 的 TeX Live 环境，在仓库根目录连续编译两遍即可生成（或直接查看 [slides.pdf](slides.pdf)）：

~~~sh
xelatex -interaction=nonstopmode -halt-on-error slides.tex
xelatex -interaction=nonstopmode -halt-on-error slides.tex
~~~
