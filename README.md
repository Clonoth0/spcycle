# spcycle：C++17 智能指针所有权符号执行与安全修复验证

> 面向 C++17 `std::shared_ptr` / `std::weak_ptr` 强引用环与超期保活问题的路径敏感符号分析、安全弱化修复与出口清理工具。

[实现报告](report.md) · [规格说明](SPECIFICATION.md) · [展示文稿 PDF](slides.pdf) · [Beamer 源稿](slides.tex) · [离线交互演示](demo/index.html)

---

## 一、项目背景与核心技术

现代 C++ 依赖 `std::shared_ptr` 管理堆对象生命周期，但跨条件分支、跨函数调用、经容器/回调或函数内静态缓存形成的**强引用环**与**超期保活**，仍会导致对象及底层资源无法按期释放。现有方法存在两类明显缺口：

- **检测缺口**：默认静态检查器（如 Clang Static Analyzer）缺少路径敏感的引用计数模型，容易漏报或误报；动态泄漏检测工具（如 LeakSanitizer）高度依赖测试输入覆盖，面对 `1/65,536` 这类稀有触发路径难以命中，且对“仍被静态缓存持有”或“中途未按业务期限释放、但程序退出前已释放”的情况不会报警。
- **修复缺口**：仅消除泄漏报告不足以保证程序行为正确——只按图结构挑选改动最小的字段改为 `std::weak_ptr`（下称**字段弱化**），可能在某条执行路径上导致对象在业务检查点之前**提前析构**或异步回调丢写。

`spcycle` 构建了从缺陷检测到修复验证的完整闭环：
1. **三值有界符号检测**：在释放边界（默认函数退出处，或用户指定的 `release_by` 检查点）沿可行路径精确模拟控制块与存储指针的强/弱引用关系及引用计数归零后的联动释放，输出附带具体触发输入的 JSON 诊断；遇到预算上限、超时、可达的未定义行为或未建模语法时，保守返回 `inconclusive`（未决）而非猜测结论。
2. **契约保持的安全修复（CEGIS 与出口清理）**：先用 MaxSMT 选择低代价断环方案，再按修改后的语义检查对象生命周期。多轮搜索要求原生重放确认反例。只有在固定轨迹下能证明存活违约具有单调性时，才批量排除含相同冲突核心的组合。对于运行期间需要强引用的环，还可尝试在 `void` 入口末尾插入 `reset()`。

### 30 秒看懂：输入、诊断与修复示例

以下条件强引用环（节选自 [examples/cycles.cpp](examples/cycles.cpp)）仅在 `keep == true` 时泄漏，常规静态检查器容易漏报，动态测试若未覆盖该分支也会错过：

~~~cpp
void branch_cycle(bool keep) {
    auto a = make_node();
    auto b = make_node();
    a->next = b;
    if (keep) b->next = a; // keep == true 时函数退出形成强引用环
}
~~~

完成下文的 Linux 构建后，在仓库根目录运行：

~~~bash
build/linux/spcycle -p build/linux --entry branch_cycle --format json \
  --repair maxsmt --verify-repair examples/cycles.cpp
~~~

`diagnostics[0].witness` 给出 `{"keep": true}`。两条边来自同一个字段声明 `Node::next`，弱化它会同时影响两条边。这个入口的 `repair_verification.status` 为 `VERIFIED_WITHIN_BOUNDS`。

> 想深入了解内部数据结构、Tarjan 判环、MaxSMT 拓扑序编码与 CEGIS 冲突核心算法，请直接阅读 [实现报告 (report.md)](report.md)。

### 核心技术模块与课程知识对照

| 技术模块 | 运用的课程核心知识 | 核心设计与实现 | 对应源码 |
|---|---|---|---|
| **有界三值检测引擎** | 有界符号执行、路径可行性判定与保守边界抽象 | 基于符号执行进行精确缺陷发现：无截断且无对象逃逸时输出可复现的具体触发输入；触及预算上限或未建模调用时保守返回 `inconclusive` | [executor.cpp](src/engine/executor.cpp)、[diagnostics.hpp](src/diagnostics.hpp) |
| **流/域敏感指针与所有权图** | 流敏感与域敏感指针分析、强更新（Strong Update） | 将智能指针拆分为**控制块（`OwnerGroup`）**与**存储地址（`StoredAddress`）**，支持别名构造、`weak_ptr::lock()`、函数内局部静态强根（`static_local`），以及释放边界的 Tarjan 强连通分量（SCC）与外部根可达判定；核心 `PathState` 与多库协议状态彻底解耦 | [path_state.hpp](src/engine/path_state.hpp)、[protocol_states.hpp](src/summaries/protocol_states.hpp)、[diagnostics.hpp](src/diagnostics.hpp)、[recovery_contracts.hpp](src/recovery_contracts.hpp) |
| **过程间分析、容器与回调摘要** | 过程间调用栈上下文敏感分析、声明式函数摘要 | 使用显式活动调用栈（默认深度 16）精确匹配调用与返回并写回引用参数；支持局部变量与局部结构体成员标准容器、显式捕获 lambda、有序回调列表跨函数传递、JSON 声明式库摘要及独立解耦的三大开源库协议转移单元 | [container_model.cpp](src/summaries/container_model.cpp)、[closure_model.cpp](src/summaries/closure_model.cpp)、[callback_sequence.cpp](src/summaries/callback_sequence.cpp)、[library_summary.cpp](src/summaries/library_summary.cpp)、[protocol_cache.cpp](src/summaries/protocol_cache.cpp) |
| **路径约束与 Z3 求解优化** | SMT 位向量理论（`BitVec`）、SSA 形式、CDCL/DPLL(T) 不可满足核心（UNSAT Core）与冲突学习 | 默认累计约束 Z3 后端（`smt`）：路径单赋值（SSA）整数建模、8–64 位定宽位向量、C++17 未定义行为检查、**不可满足核心（UNSAT Core）剪枝**与 **SAT 已有解复用**；保留非关系区间域（`interval`）作对照 | [smt_solver.hpp](src/smt_solver.hpp)、[smt_integers.hpp](src/smt_integers.hpp)、[symbolic_constraints.hpp](src/symbolic_constraints.hpp) |
| **契约保持修复合成** | MaxSMT 约束优化、反例引导程序合成（CEGIS）与冲突制导剪枝 | 以字段唯一标识（USR）为布尔变量、对象拓扑序为整型变量构造 MaxSMT 断环约束，并结合静态字段使用分析（`UseIndex`）；配合符号模拟验证、实际运行复核、冲突核心批量排除与 `--repair exit-reset` 出口清理合成 | [joint_repair.cpp](src/repair/joint_repair.cpp)、[cegis.hpp](src/cegis.hpp)、[repair_verification.hpp](src/repair_verification.hpp)、[exit_reset.cpp](src/repair/exit_reset.cpp) |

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
  MaxSMT 最小代价选解（联动 UseIndex）──► 候选修改符号模拟 ──► 违约时由外部驱动重放
        ▲                                                              │
        └────────── 确认反例后排除候选，满足单调性时可批量排除 ◄─────────┘
  （可选模式：--repair exit-reset 在 void 入口退出前合成最小数量 reset() 清理语句）
```

### 关键能力与诊断读法

- **幂等循环摘要（可选）**：在分析命令中加 `--loop-summary`，可将符合条件的 `for` 循环按零次和至少一次分别处理。支持固定字段的重复复制赋值和无参 `reset()`，也能处理条件不变或只切换一次的部分分支，具体限制见[规格说明](SPECIFICATION.md#3-执行状态与对象身份)。默认关闭，原有的 5 次展开预算不变。

- **约束引擎与求解加速**：默认使用 `--constraint-engine smt`，同时开启不可满足核心剪枝（`--no-conflict-learning` 可关闭）与已有解复用（`--no-model-reuse` 可关闭）；非关系区间域对照请传入 `--constraint-engine interval`。支持 `--search bfs|dfs|coverage` 搜索策略，以及合并无副作用标量冗余分支的 `--state-merge`。
- **容器、闭包、回调协议与静态强根**：
  - 支持局部变量及简单局部结构体成员中的标准容器（`vector` / `deque` / `list` / `map` / `unordered_map` 存放 `shared_ptr`，常量键）；
  - 支持显式命名捕获 lambda、局部 `std::function`（含单标量参数派发）、有序回调列表与范围遍历、可见辅助函数的值/常引用传参，以及 `--library-summaries PATH` 声明式单槽/多槽队列摘要（示例见 [tests/m3_library.json](tests/m3_library.json)）；
  - 内置 `BehaviorTree.CPP` 订阅句柄、`Boost.Signals2` 具名槽/派发期增删与递归派发、`spdlog` 同步 `callback_sink_st`（含 `log_msg::level` / `thread_id`）及当前源文件中默认初始化的函数内 `static std::shared_ptr<T>`（诊断中标注为 `static_local` 根）。
- **三种修复模式与适用场景**：
  - **单轮选解与符号验证（`--repair maxsmt --verify-repair`）**：无需外部驱动，单命令选出最低代价断环字段并做全路径反事实符号验证。
  - **多轮反例引导修复（`--repair maxsmt-cegis`）**：当首轮最低代价字段违反存活契约时，配合 `--replay-stdio --format json` 与 [cegis_replay.py](cegis_replay.py) 挂载原生编译重放驱动，经实际运行确认后排除失败候选并继续搜索（未挂载驱动时按设计停在第 1 轮并返回 `replay_required`，避免误删候选）。
  - **函数出口显式清理（`--repair exit-reset --format json`）**：当业务期间每条边都必须强保活（纯弱化无解）时，在 `void` 入口退出前自动合成最少条数的 `if (owner) owner->field.reset();` 语句。
- **静态保护、代价估算与可信边界**：
  - 默认由 `UseIndex` 禁止弱化必须保留强引用的 `MustOwn` 字段（`--ignore-static-usage` 可关闭）；修复代价支持默认权重 1、手工权重或按清单提供的 `sites` 计数估算（`1 + 读取点数 + 5 × 接口改动数`，敏感性对照见 [demo/cost_sensitivity.json](demo/cost_sensitivity.json)）。
  - `VERIFIED_WITHIN_BOUNDS` 表示在当前修复空间、业务契约与探索预算内未发现违约，不等价于无界循环或任意未建模外部调用下的全程序形式化证明。
- **如何阅读 JSON 诊断报告**。先确认入口、观察边界和分析范围符合预期。普通分析只有在 `analysis_status == "complete"`、`boundary_reached == true` 且 `diagnostics` 为空时，才能说本次有界分析在该边界未发现强环。`externally-held` 表示环仍存在且有已知外部根。遇到 `inconclusive`，请检查 `limitation` 和 `cutoffs`，不要把空列表计作通过。各修复模式的判定字段见 [规格说明第 8.3 节](SPECIFICATION.md)。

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

Linux 的 9 项第三方库集成测试按依赖可用性运行，缺少对应文件时 CTest 会显示 `Skipped`。要跑齐 33 项，请在 `build-acceptance/` 下放置 `behaviortree-4.6.2.tar.gz` 和 `spdlog-v1.14.1.tar.gz`，并解压到同目录的 `BehaviorTree.CPP-4.6.2/` 和 `spdlog-1.14.1/`。压缩包的 SHA-256 见 [injections.py](acceptance/phase8/injections.py)。将 `BOOST_SIGNALS_INCLUDE` 指向 Boost 1.82.0 中直接包含 `signals2.hpp` 的 `boost/` 目录。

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

### 提交前快速核验

构建后在仓库根目录运行下列命令。Windows 下将 `python3` 换成 `python`，将可执行文件路径换成 `build/win/spcycle.exe`。

~~~bash
python3 tests/repair_replay.py build/linux/spcycle
~~~

[快速测试](tests/repair_replay.py)用两个布尔参数分别控制两条自环。它编译原程序、两种单字段弱化、双字段弱化和应用实际 `exit-reset` 补丁后的程序，每个版本运行全部四种输入。测试用弱引用检查函数退出时对象是否释放，逐一复现残余环反例，并检查状态预算耗尽时工具不会宣布修复成功。

这项检查已纳入 `improvement_regression`。提交前仍应运行上面的完整 CTest，核对失败项和跳过项。对自己的程序，还需给出业务存活契约，并在实际编译配置下验证修复后的关键行为。仅检查出口释放无法发现回调丢失或对象提前析构。

---

## 四、实用上手指南、快速演示与离线证据核验

下文的 `python` 指 Python 3。Linux / WSL 若只有 `python3`，请同时将命令中的 `python` 和 `--oracle python` 分别换成 `python3` 和 `--oracle python3`。

### 1. 在自定义 C++17 项目中使用 `spcycle`（实用工作流与修复选型）

1. **生成编译数据库**：在目标 C++17 项目的 CMake 配置中加入 `-DCMAKE_EXPORT_COMPILE_COMMANDS=ON`（产出 `<target_build>/compile_commands.json`）。
2. **零配置一键检测**：无需编写任何契约或代价清单，直接指定目标构建目录与待查入口函数即可运行（默认输出终端可读文本，加 `--format json` 输出含具体触发输入 `witness` 的结构化报告）：
   ~~~bash
   spcycle -p <target_build> --entry <function_name> path/to/file.cpp
   spcycle -p <target_build> --entry <function_name> --format json path/to/file.cpp
   ~~~
3. **选择修复模式与工程配置**：
   - **为什么不同字段的弱化代价不同**：将 `shared_ptr<T>` 改为 `weak_ptr<T>` 后，C++ 禁用了直接 `->` / `*` 解引用，工程中每一处读取点都必须补充 `.lock()` 与判空分支，跨函数签名传播的改造量更大。不传 `--repair-cost` 时所有候选字段默认代价为 `1`（由 `UseIndex` 自动剔除必须保留强引用的 `MustOwn` 字段）；也可通过清单按 `sites 字段 读点数 接口改动数`（计为 `1 + 读点数 + 5 × 接口改动数`）或显式权重反映真实改造工作量。
   - **修复模式选型与调用要求（单命令验证 vs. 多轮原生重放闭环）**：

   | 修复模式 | 核心调用参数 | 是否需要外部驱动 | 适用场景与行为说明 |
   |---|---|---|---|
   | **单轮首选弱化** | `--repair maxsmt --verify-repair` | 不需要 | 优先尝试从所有权结构根治强环；首选方案安全即返回 `VERIFIED_WITHIN_BOUNDS`，违约则返回 `REJECTED` 与反例 |
   | **多轮 CEGIS 弱化** | `cegis_replay.py ... -- spcycle ... --repair maxsmt-cegis --replay-stdio --format json` | 必须接入（可用 [compile_oracle.py](demo/compile_oracle.py)） | 首选字段破坏存活/交付契约时使用；经原生重放确认反例后，排除失败候选并继续按代价搜索 |
   | **出口显式清理** | `--repair exit-reset --format json` | 不需要 | 业务期间所有边均须强保活（纯弱化无解）时使用；保持类型不变，在 `void` 入口末尾合成最少 `reset()` 语句 |

   - **如何为自定义 C++ 文件一键挂载多轮 `maxsmt-cegis` 原生重放**：仓库提供了跨平台通用编译重放适配器 [demo/compile_oracle.py](demo/compile_oracle.py)。只要在源文件中提供一个接收反例参数并检验业务断言的测试 `main`（例如 `#ifdef REPLAY_MAIN` 下原程序返回退出码 `0`、候选违约时返回非 `0`，或按列输出检查点存活标记 `1`/`0`；注意测试用的全局 `weak_ptr` 观察器应置于该宏内并在静态分析模式下将观察宏定义为空，如 [tests/variant_cases.cpp](tests/variant_cases.cpp)），即可无需手写专用脚本直接完成多轮 CEGIS 搜索：
     ~~~bash
     # 若单文件尚未纳入 CMake，可先用一行命令生成单文件 compile_commands.json：
     python -B demo/compile_oracle.py --init-db build/custom_db path/to/file.cpp
     # 挂载通用编译重放驱动执行多轮 maxsmt-cegis（退出码模式：原版返回 0、违约变体返回非 0 即确认反例）：
     python -B cegis_replay.py --oracle python \
       --oracle-arg demo/compile_oracle.py --oracle-arg path/to/file.cpp --oracle-arg define:REPLAY_MAIN -- \
       build/linux/spcycle -p build/custom_db --entry <function_name> --format json \
       --repair maxsmt-cegis --replay-stdio --behavior-contracts path/to/rules.behavior path/to/file.cpp
     ~~~

### 2. 离线交互演示与一键核验脚本

- **可视化交互演示**：用浏览器直接打开 [demo/index.html](demo/index.html)，可逐步查看 `required_live` 的所有权图变化、两轮修复选解过程与 6 次实际运行记录；本地编译好后也可运行 `python -B demo/replay.py --open`（Windows 可直接双击 `demo/run.cmd`）现场重跑并刷新数据。
- **全量归档离线审计**（仅需 Python 3.10+，跨平台秒级完成）：

~~~bash
python -B demo/check.py                              # 核对演示记录、模块对照、独立未见测试成绩与基础 47 入口
python -B acceptance/classroom/report.py             # 核对工具对照(14例)、分支扩展性(2×81次)与跳棋历史缺陷
python -B acceptance/classroom/extended/audit.py     # 核对稀有路径与释放期限对照(28例)
python -B acceptance/m3-fourth/audit.py              # 核对同步双对象环独立测试集(9对)的哈希、补丁字节与计分
python -B acceptance/m3-fifth/audit.py               # 核对复杂环与延迟队列双轨独立测试集(6对)的实改与双进程重放
~~~

### 3. 命令行端到端演示

**循环摘要对照**（[examples/cycles.cpp](examples/cycles.cpp)）

~~~bash
out=build/linux
"$out/spcycle" -p "$out" --entry six_iterations --format json examples/cycles.cpp
"$out/spcycle" -p "$out" --entry six_iterations --format json --loop-summary examples/cycles.cpp
~~~

默认模式在第 6 次迭代前返回 `inconclusive`，`cutoffs` 包含 `max_loop_iterations`。启用摘要后，重复的 `p->next = p` 只执行一次，`summarized_loops` 为 `1`，分析完成并报告一个自环。

**演示 A：多变量路径可行性判定与具体输入复现**（[tests/smt_cases.cpp](tests/smt_cases.cpp)）

~~~bash
out=build/linux
for entry in exclusive_pair feasible_pair; do
  "$out/spcycle" -p "$out" --entry "$entry" --format json "$PWD/tests/smt_cases.cpp" > "$out/$entry.json"
done
# exclusive_pair: 0 条诊断（x > y 与 y >= x 矛盾，路径不可达）
# feasible_pair:  1 条诊断（导出具体输入 y < x < 0，运行 "$out/smt_replay" feasible_pair <x> <y> 可复现 cycle）
~~~

**演示 B：修复验证拒绝导致提前析构的最便宜字段**（[tests/variant_cases.cpp](tests/variant_cases.cpp#L92) 与尾部保活用例 [acceptance/m3-fifth/inputs/tail_cegis.cpp](acceptance/m3-fifth/inputs/tail_cegis.cpp)）

~~~bash
# (1) required_live（使用预编译双二进制对照驱动 required_live_oracle.py）：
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
# 第 1 轮尝试将 Node::a(代价 1) 改为 weak_ptr -> drop=true 时对象在第 97 行 reset 后析构，未活到第 98 行，经实际运行确认后排除
# 第 2 轮改选 Node::b(代价 5) -> 通过所有路径的存活契约与拆环验证

# (2) 尾部间接保活用例 tail_cegis.cpp（使用跨平台通用编译驱动 demo/compile_oracle.py，Linux 与 Windows 通用）：
# Windows PowerShell 请将下方 python3 换为 python，"$out/spcycle" 换为 build/win/spcycle.exe，续行符 \ 换为 `
python3 -B demo/compile_oracle.py --init-db build/tail_db acceptance/m3-fifth/inputs/tail_cegis.cpp \
  include:acceptance/m3-fifth/inputs
python3 -B cegis_replay.py --oracle python3 \
  --oracle-arg demo/compile_oracle.py \
  --oracle-arg acceptance/m3-fifth/inputs/tail_cegis.cpp \
  --oracle-arg define:M5_NATIVE \
  --oracle-arg include:acceptance/m3-fifth/inputs \
  --oracle-arg target:target=1 --oracle-arg target:leaf=2 -- \
  "$out/spcycle" -p build/tail_db --entry exercise --format json \
  --repair maxsmt-cegis --replay-stdio \
  --repair-cost acceptance/m3-fifth/inputs/tail_cegis.costs \
  --behavior-contracts acceptance/m3-fifth/inputs/tail_cegis.behavior \
  acceptance/m3-fifth/inputs/tail_cegis.cpp
# 第 1 轮弱化 Hub::a(代价 1) -> drop=true 时 T 与间接保活的 Tail 提前析构(111 -> 100)，原生编译运行确认后阻塞
# 第 2 轮改选 Target::b(代价 5) -> 返回 VERIFIED_WITHIN_BOUNDS，最低安全代价为 5
~~~

**演示 C：声明式库摘要与函数出口清理合成**（[tests/m3_library.json](tests/m3_library.json)）

~~~bash
out=build/linux
"$out/spcycle" -p "$out" --entry multi_summary \
  --library-summaries tests/m3_library.json --repair exit-reset --format json \
  "$PWD/tests/m3_callbacks.cpp"
~~~

---

## 五、实证评测结果

所有评测均区分**回归基准**与**独立未见测试集**，所有未决（`inconclusive`）样本均如实计入分母。

### 1. 双平台回归测试与基础 47 入口

- **双平台 CTest 存档**。该轮评测中 Linux **33/33**（含 9 项真实上游开源库集成测试与静态局部强根回归）、Windows **24/24**，均零跳过。[Linux 测试记录](acceptance/m3-fifth/linux.xml) · [Windows 测试记录](acceptance/m3-fifth/windows.xml)。这些记录仅对应当时的测试版本，当前工作区结果以重新运行 CTest 为准。
- **基础 47 入口回归**：非关系区间域（`interval`）与默认 SMT（`smt`）两种后端均达到**正确检出 19、正确判无环 25、误报 0、漏报 0、未决 3**（其中 2 例涉及未建模外部调用，1 例涉及非线性运算/未定义行为）。[逐项结论](acceptance/m3-fifth/legacy.json)

### 2. 核心模块对照实验（原生穷举真值）

在 36 个路径测试入口（6 类条件 × 3 对，通过穷举全部 64 组输入确定真实结果）与 30 个修复任务（10 种引用图 × 3 变体，穷举 232 组字段与输入组合确认其中 26 个存在安全弱化解、4 个无法仅靠弱化修复）上进行模块对照（[复现步骤](acceptance/phase8/复现.md) · [计分记录](acceptance/phase8/scores.json)）：

| 路径约束策略（36 个测试入口） | 判定正确 | 误报 | 未决 | 阳性检出 / 18 |
|---|---:|---:|---:|---:|
| 独立分支（不累计历史路径条件） | 8/36 | 9 | 19 | 8/18 |
| 非关系单变量区间域（`interval`） | 6/36 | 0 | 30 | 3/18 |
| **累计路径约束 SMT（`smt`）** | **36/36** | **0** | **0** | **18/18** |

| 修复策略（30 个任务，其中 26 个可弱化） | 找到安全解 | 误弱化 | 说明 |
|---|---:|---:|---|
| 仅验证 MaxSMT 首选方案 | 15/26 | 0/15 | 首选方案违反存活契约时直接放弃 |
| **反例反馈后 CEGIS 重新选解** | **26/26** | **0/26** | 全部达到穷举最低安全代价，另 4 例确认弱化无解 |
| **叠加 `--repair exit-reset` 出口清理** | **27/30** | **0/27** | 攻克 1 例业务期须全强保活的纯弱化无解任务（其余 3 例原程序在出口前已违约） |

### 3. 工程与求解优化收益及扩展性边界

| 优化与测试项目 | 优化前 | 优化后 | 收益与边界说明 |
|---|---:|---:|---|
| 拆分静态核心库后修改 CLI 的增量编译耗时（Linux 中位数） | 16.422 s | **2.076 s** | **-87.4%**（将单一大文件拆分为 `spcycle_core` 静态库与独立模块，[验收记录](acceptance/improvements/验收.md)） |
| 开启求解缓存后 36 个路径测试的 Z3 调用次数 | 346 次 | **211 次** | **-39.0%**（不可满足核心剪枝降 10.1% + 已有解复用再降 28.9%，结论完全一致） |
| 开启冲突核心剪枝后 8 个候选字段搜索的修复轮次 | 8 轮 | **2 轮** | **-75.0%**（发现某字段违约后，一次性排除所有包含该字段的候选组合） |
| 独立布尔分支压力测试（`n = 9` 个独立分支） | 3,066 次查询 | **2,044 次查询** | 查询数 **-33.3%**，但探索状态数仍为 **4,091**（总耗时 `4.09 s → 4.05 s`，求解器计时占比不足 6%，其余开销未单独拆分）；`n = 10` 正常完成，`n = 11` 触发状态上限 `10,000` 并报告 `inconclusive`（[曲线图](acceptance/classroom/scale.svg) · [原始数据](acceptance/classroom/scale.csv)） |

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

| 样本组 | 对比方法（LeakSanitizer） | spcycle（含显式期限与 `static_local`） | 关键说明 |
|---|---|---|---|
| **稀有路径**（6 对，`1/65,536` 唯一解） | 随机测试 / libFuzzer（3 种子×256 次）均 **0/6**；穷举全部输入 **6/6** | **6/6**（0 未决） | 6 个求解输入均经 LeakSanitizer 实际运行复现；在此 16 位小输入空间上，穷举（104 ms）快于符号分析（201 ms） |
| **缓存超期**（4 对，显式期限） | 退出扫描与主动扫描均 **0/4** | **4/4**（0 未决） | 对象仍被局部静态缓存持有，不属于常规不可达内存泄漏；通过 `static_local` 静态强根建模与显式期限检出 |
| **中间期限**（4 对，显式期限） | 退出扫描与主动扫描均 **0/4** | **4/4**（0 未决） | 函数退出前环已断开，故 LeakSanitizer 不报警；显式 `release_by` 捕获中途延迟释放 |

> 全部 14 个无环阴性对照均为 0 误报；后两组检验的是用户声明的业务释放期限，不应视为 LeakSanitizer 的常规泄漏漏报。

**（3）真实开源项目历史缺陷验证（`VKarpick/checkers` 提交 `26431bc`，[复验记录](acceptance/classroom/复验.md)）**
- 直接分析原头文件 `node.h` 时，因尚未建模基类构造函数，工具返回 `inconclusive`；
- 在手工简化的父子节点模型上，`spcycle` 第 1 轮拒绝弱化 `child`（会导致叶节点提前析构），第 2 轮选中 `parent`，与原项目开发者的实际修复提交完全一致；将结论手工映射回原头文件编译并运行两次，业务读写正常，释放根节点后存活对象数由 2 降至 0。

### 5. 真实开源库与独立未见测试集评测

**（1）三大 C++ 开源库（BehaviorTree.CPP 4.6.2、spdlog 1.14.1、Boost.Signals2 1.82.0）**
- 全部 **26/26** 阳性用例均通过检出、自动改写源码补丁、重新编译及实际运行验证，**8/8** 合法阴性对照 0 误报（[汇总计分](acceptance/phase25/scorecard.json)）。

**（2）独立未见测试集（共 15 对 / 30 个程序）**

独立测试遵循“先冻结当前二进制 → 预登记新样本与原生运行真值 → 首次零样本运行 → 自动改写源码、重编译并双进程实测”的流程：

| 测试子集 | 场景与样本规模 | 首次检出 | 首次实修 | 阴性误报 | 检测未决 | 原始归档 |
|---|---|---:|---:|---:|---:|---|
| **同步双对象环测试集** | 结构体成员容器 + 跨函数回调 + 三大库双对象环（9 对） | **9/9（100%）** | **9/9（100%）** | **0/9** | **0/18** | [报告](acceptance/m3-fourth/复验.md) · [计分](acceptance/m3-fourth/scores.json) |
| **复杂环与延迟队列双轨测试集** | 三节点环、八字形交叠双环、尾部保活、声明式延迟队列与异步池（6 对） | **6/6（100%）** | **6/6（100%）** | **0/6** | **0/12** | [报告](acceptance/m3-fifth/复验.md) · [计分](acceptance/m3-fifth/scores.json) |
| **合计** | **15 对（30 个独立未见程序）** | **15/15（100%）** | **15/15（100%）** | **0/15** | **0/30** | — |

> - **同步双对象环测试集**（4 对 C++17 事件总线、3 对 Boost.Signals2、各 1 对 BehaviorTree.CPP 与 spdlog）：全部 9 份出口清理补丁均经自动改写、重编译并双进程验证通过；在提前释放订阅句柄的事件总线用例中，`exit-reset` 在首个候选清理点失效后自动改选了有效清理位置。
> - **复杂环与延迟队列双轨测试集**：同时覆盖出口清理（4/4）与 CEGIS 字段弱化（2/2）两条修复路线——八字形双环需同时清空两个字段；异步池用例中弱化 `Task::worker` 会丢失必要交付，CEGIS 拒绝该方案并改弱 `Worker::pool` 以同时满足交付与释放。给定 JSON 摘要的测试覆盖确定性延迟调度，未涵盖真实多线程竞争与锁序交错。

---

## 六、已知局限与后续改进方向

当前版本的明确边界与后续改进方向如下：

1. **状态归并与循环抽象（应对路径爆炸）**：`--loop-summary` 仅概括可证明整段或分段幂等的受限循环，`--state-merge` 仅合并目标相同、且只涉及标量无副作用计算的冗余分支；一般的**堆同构状态归并**、关系型循环不变量与动态符号混合执行（Concolic）回退仍待实现。
2. **修复空间的联合优化**：`--repair exit-reset` 目前独立于字段弱化（`maxsmt-cegis`）寻优，且仅支持在 `void` 入口退出前插桩，尚未实现两种修复策略的联合最小代价优化，也未支持在提前 `return` 或业务关闭点插桩。
3. **容器、回调与静态强根的建模边界**：标准容器目前覆盖局部变量及简单局部结构体成员；堆对象成员容器、符号键（`key:*`）、自定义分配器、运行期动态初始化的静态变量、线程局部变量（`thread_local`）与任意仿函数仍保守报未决。
4. **多态与全程序分析**：过程间调用目前限于单个源文件内可见的直接函数调用，尚未接入类层次/快速类型分析（CHA/RTA）虚函数分发、跨源文件函数摘要，以及 `std::unique_ptr`、`std::enable_shared_from_this`、在自定义析构函数中手动拆环、C++ 异常展开与多线程并发执行建模。

---

## 七、仓库结构与展示文稿编译

```text
spcycle/
├── CMakeLists.txt          # CMake 构建与 33(Linux)/24(Win) 项 CTest 测试注册
├── README.md               # 项目总览、快速上手与实证评测汇总
├── report.md               # 核心算法、数据结构与工程权衡实现报告
├── SPECIFICATION.md        # 命令行接口、建模边界与 JSON 报告规范
├── cegis_replay.py         # 修复验证阶段调用原生对照程序的桥接脚本
├── slides.tex / slides.pdf # 10 分钟展示 Beamer 源稿与成品 PDF（15 页正片（含封面）+ 3 页备查）
├── demo/                   # 离线交互演示页、现场重跑、通用编译重放适配器(compile_oracle.py)与一致性核验脚本
├── src/                    # 核心源码（cli / core / frontend / constraints / engine / summaries / repair）
├── examples/               # 演示样例（cycles.cpp / field_usage.cpp / symbolic_cases.cpp）
├── tests/                  # C++ 单元测试、Python 回归测试与声明式库摘要示例
└── acceptance/             # 最终回归、独立未见测试、工具对照与扩展实验原始归档
```

### 编译展示文稿 PDF

[slides.tex](slides.tex) 为 16:9 中文 Beamer 源稿（内置 `\note{}` 讲者备注），需具备 `ctex`、Fandol 字体与 TikZ 的 TeX Live 环境，在仓库根目录连续编译两遍即可生成（或直接查看 [slides.pdf](slides.pdf)）：

~~~sh
xelatex -interaction=nonstopmode -halt-on-error slides.tex
xelatex -interaction=nonstopmode -halt-on-error slides.tex
~~~
