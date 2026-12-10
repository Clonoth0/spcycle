# spcycle：C++17 智能指针所有权符号执行与 CEGIS 修复验证

> 北京大学《软件分析》课程自选项目 — 面向 `std::shared_ptr` / `std::weak_ptr` 强引用环的释放边界符号分析、反例驱动安全弱化修复与显式出口拆环工具。

[课程答辩 PDF](slides.pdf) · [Beamer 源稿](slides.tex) · [规格说明](SPECIFICATION.md) · [开发交接](docs/开发交接.md) · [完善方案](docs/完善方案.md) · [M1/M2 验收](acceptance/improvements/验收.md) · [M3 留出实验](acceptance/m3/复验.md)

---

## 一、项目定位与课程对应

现代 C++ 依赖 `std::shared_ptr` 实现自动内存管理，但跨函数、跨条件或经回调/容器构成的**强引用环**仍会导致对象及其底层资源在作用域退出后永不释放。仅按类型图或局部赋值点判环会产生大量误报（例如互斥分支、退出前显式 `reset()` 拆环，或返回值移交调用者）；而仅按图结构挑选最便宜字段改为 `std::weak_ptr` 又可能破坏业务寿命契约，导致对象在检查点前提前析构或异步任务丢写。

`spcycle` 围绕两个问题构建端到端分析与修复闭环：
1. **检测（有界下近似）**：在释放边界而非赋值点，沿路径精确模拟控制块与存储指针的强/弱引用关系及级联释放，输出带具体输入见证（witness）的可重放诊断；遇超预算、超时、可达 UB 或未建模调用时保守返回 `inconclusive`。
2. **修复（反例驱动合成）**：通过 MaxSMT 拓扑序编码最小代价断环方案，结合反事实符号重执行、冲突核心泛化与原生 Oracle 确认迭代排除违约方案；对于业务阶段必须强持有、仅可在出口拆环的字段，额外提供显式出口 `reset()` 合成（`--repair exit-reset`）。

本项目将《软件分析》课程的核心技术串联为统一框架：

| 课程主题 | 本项目中的具体设计 | 源码位置 |
|---|---|---|
| **近似性与三值判定**（第 1、6、14 讲） | 以符号执行作为有界路径上的**下近似**缺陷发现；无截断且无外逸时给出可重放见证，触及预算、求解超时、可达 UB 或未建模调用时保守返回 `inconclusive` | [executor.cpp](src/engine/executor.cpp)、[diagnostics.hpp](src/diagnostics.hpp) |
| **指针、堆与容器/闭包建模**（第 9 讲） | 流敏感、域敏感强更新；句柄拆分为**控制块（`OwnerGroup`）**与**存储地址（`StoredAddress`）**，支持别名构造、`weak_ptr::lock()`、局部 STL 容器、显式捕获 lambda / 局部 `std::function<void()>` 与 Tarjan 强连通分量（SCC）判定 | [path_state.hpp](src/engine/path_state.hpp)、[container_model.cpp](src/summaries/container_model.cpp)、[closure_model.cpp](src/summaries/closure_model.cpp)、[diagnostics.hpp](src/diagnostics.hpp) |
| **过程间分析与声明式摘要**（第 7、8 讲） | 采用受深度上限约束的**显式活动调用栈**保证调用-返回精确匹配，支持按值/引用写回、可见静态工厂、已审真实库模型以及 JSON 声明式回调槽摘要（`--library-summaries`） | [executor.cpp](src/engine/executor.cpp)、[static_factory.hpp](src/static_factory.hpp)、[library_summary.cpp](src/summaries/library_summary.cpp) |
| **SSA、SMT 与冲突学习**（第 11、13、14、16 讲） | 默认启用累计 Z3 后端（`smt`），维护路径内整数 SSA、8–64 位 BitVec 编码、C++17 UB 检查、**UNSAT Core 冲突学习**与 **SAT 模型复用**；保留非关系区间后端（`interval`）供消融对照 | [smt_solver.hpp](src/smt_solver.hpp)、[smt_integers.hpp](src/smt_integers.hpp)、[symbolic_constraints.hpp](src/symbolic_constraints.hpp) |
| **程序合成与 CEGIS 修复**（第 17、18 讲） | 以字段声明（Clang USR）为布尔变量，用 Z3 `Optimize`（MaxSMT）建立拓扑序断环约束并联动 `UseIndex` 静态用途；结合反事实重执行、原生 Oracle 复核、**极小冲突核心泛化**与出口显式 `reset()` 合成 | [joint_repair.cpp](src/repair/joint_repair.cpp)、[cegis.hpp](src/cegis.hpp)、[repair_verification.hpp](src/repair_verification.hpp)、[exit_reset.cpp](src/repair/exit_reset.cpp) |

---

## 二、总体架构与判定边界

```text
C++17 源码 + compile_commands.json (+ 可选 --library-summaries JSON)
        │
        ▼
[前端解析] libclang AST ──► 显式作用域清理 CFG（normal / early-return Leave 边）
        │
        ▼
[路径敏感符号执行] 显式调用栈 + 控制块/存储指针/局部容器/闭包状态
                   + 调度（bfs / dfs / coverage）+ Z3 SSA+BV（UNSAT Core + SAT 复用）
        │
        ▼
[释放边界观察] 级联引用计数释放 ──► 强边图 Tarjan SCC + 外部根可达性 + 期限契约检查
        │                                       │
        │                                       ▼
        │                             诊断 JSON（源码位置、路径条件、具体输入见证）
        ▼
[CEGIS 安全修复闭环 / 显式出口拆环]
  MaxSMT 最小代价选解（联动 UseIndex）──► 符号反事实重执行 ──► 原生 Oracle 复核
        ▲                                                            │
        └───────── 确认反例，提取极小冲突核心添加阻塞子句 ◄─────────────┘
  （可选模式：--repair exit-reset 在 void 入口退出前合成最小数量 reset() 语句）
```

### 核心判定边界与新增能力

- **默认 SMT 与求解加速**：默认 `--constraint-engine smt`，并默认开启 UNSAT Core 路径冲突学习（`--no-conflict-learning` 关闭）与 SAT 模型复用（`--no-model-reuse` 关闭）；区间域对照请显式传入 `--constraint-engine interval`。
- **探索调度与状态合并**：支持 `--search bfs|dfs|coverage`（默认 `bfs`）；可选 `--state-merge` 合并指向同一后继的纯标量无副作用分支。
- **局部容器、闭包与声明式库摘要**：支持局部标准容器（`vector`/`deque`/`list`/`map`/`unordered_map` 存 `shared_ptr`、常量键）、显式命名捕获 lambda、局部 `std::function<void()>`，以及通过 `--library-summaries PATH` 载入 JSON 声明式单槽回调摘要（示例见 [tests/m3_library.json](tests/m3_library.json)）。
- **修复模式与可信口径**：
  - `--repair maxsmt --verify-repair` 仅验证结构最优首选；
  - `--repair maxsmt-cegis` 在原生反例确认后，对单调固定轨迹的存活违约提取极小冲突核心剪枝多组失败组合（`--point-blocking` 可退回点式阻塞），并默认禁止弱化 `UseIndex` 标为 `MustOwn` 的字段（`--ignore-static-usage` 关闭）；
  - `--repair exit-reset --format json` 面向业务期必须强保活的场景，在 `void` 入口退出前合成最小数量的 `if (owner) owner->field.reset();` 语句；
  - 状态 `VERIFIED_WITHIN_BOUNDS` 表示在给定候选空间、业务契约与探索预算内未发现违例，不等价于无界循环或任意未建模调用下的全程序验证。
- **诊断解读原则**：读取 JSON 时务必先检查 `analysis_status`、`boundary_reached`、`limitation` 与 `cutoffs`。**空 `diagnostics` 只有在 `analysis_status == "complete"` 且 `boundary_reached == true` 时才表示有界探索内未检出环。** 完整接口定义见 [SPECIFICATION.md](SPECIFICATION.md)。

| 预算参数 | 默认值 | 限制对象 |
|---|---:|---|
| `--max-call-depth` | 16 | 活动调用栈深度（含入口与工厂转发） |
| `--max-loop-iterations` | 5 | 单次激活中每个循环允许展开的次数 |
| `--max-states` | 10000 | 单入口累计接纳的 CFG 工单状态数 |
| `--solver-timeout-ms` | 1000 ms | 单次 Z3 路径/优化求解时限 |
| `--analysis-timeout-s` | 60 s | 单入口协作式分析总时限 |

---

## 三、从源码构建

构建依赖：CMake 3.20+、C++17 编译器、Python 3、libclang C API 头文件与动态库、Z3（`z3++.h` 及链接库）。以下命令均从仓库根目录执行；CMake 会自动导出 `compile_commands.json` 并构建静态库 `spcycle_core` 与可执行文件 `spcycle`。

### Linux / WSL（Bash）

具备标准 LLVM / Z3 开发包的 Linux 环境可直接配置 `cmake -S . -B build/linux -DLLVM_ROOT=/usr/lib/llvm-18`。若头文件与共享库位于不同路径，可分别指定；内存受限环境建议关闭优化：

~~~bash
out=build/linux
cmake -S . -B "$out" -DCLANG_INCLUDE=/mnt/d/LLVM/include \
  -DCLANG_LIBRARY=/usr/lib/llvm-18/lib/libclang.so.1 -DCMAKE_CXX_FLAGS="-O0 -g0"
cmake --build "$out" --parallel 4
ctest --test-dir "$out" -j3 --output-on-failure
~~~

### Windows / PowerShell

本机验证工具链为 MinGW-w64、LLVM 与 Z3 4.13.3。若已安装独立 Z3 SDK，可直接传入 `-DZ3_ROOT=...`；若仓库位于含中文字符的路径，使用 `subst` 映射到空闲 ASCII 盘符即可兼容 MinGW Make：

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
    & "$out/spcycle.exe" -p $out --entry exclusive_pair --format json "$src/tests/smt_cases.cpp"
} finally {
    subst R: /D
}
~~~

> **分析自定义 C++ 项目时**：在目标项目构建目录生成 `compile_commands.json`，令 `-p` 指向该目录，最后一个参数传入编译数据库中登记的翻译单元路径，`--entry` 指向主文件中存在函数体的顶层自由函数。

---

## 四、十分钟端到端演示

### 演示 1：多变量路径可行性——排除互斥假环，原生重放真环见证

在 [tests/smt_cases.cpp](tests/smt_cases.cpp) 中：
- `exclusive_pair(int x, int y)` 在 `x > y` 时建边 `a->next = b`，在 `y >= x` 时建边 `b->next = a`——两条件合取为 UNSAT，不可能成环；
- `feasible_pair(int x, int y)` 在 `x > y` 与 `x < 0 && y < x` 时分别建边——合取为 SAT，存在真环。

运行分析器（默认即 `smt` 后端）并将具体整数见证交给原生重放程序 `smt_replay`：

~~~bash
set -eu
out=build/linux
for entry in exclusive_pair feasible_pair; do
  "$out/spcycle" -p "$out" --entry "$entry" --format json \
    "$PWD/tests/smt_cases.cpp" > "$out/$entry.json"
done
python3 - "$out" <<'PY'
import json, pathlib, subprocess, sys
out = pathlib.Path(sys.argv[1])
for name in ("exclusive_pair", "feasible_pair"):
    report = json.loads((out / (name + ".json")).read_text())
    print(name, report["analysis_status"], len(report["diagnostics"]))
    for d in report["diagnostics"]:
        w = d["witness"]
        subprocess.run([out / "smt_replay", name, str(w["x"]), str(w["y"])], check=True)
        print(d["ownership"], w)
PY
"$out/smt_replay" exclusive_pair -1 -2
~~~

- **预期结果**：`exclusive_pair` 诊断数为 `0`，原生输出 `clear`；`feasible_pair` 报告 1 个 `retained` 强环并给出满足 `y < x < 0` 的输入见证，原生重放输出 `cycle`。
- **对比实验**：追加 `--constraint-engine interval` 可直接观察非关系区间域在多变量关系上的局限；追加 `--dump-smt <dir>` 可导出完整的 SMT-LIB2 查询文件。

### 演示 2：CEGIS 反例驱动修复——自动拒绝导致提前析构的最便宜字段

在 [tests/variant_cases.cpp](tests/variant_cases.cpp) 的 `required_live(bool drop)` 中，`h` 与 `t` 经 `h->a = t` 与 `t->b = h` 成环，`drop == true` 时执行 `t.reset()`，并在第 98 行调用 `checkpoint()`。字段 `a` 代价为 1、`b` 代价为 5、`c` 禁改，业务契约要求第 94 行分配的 `t` 在第 98 行检查点前必须仍存活。

~~~bash
set -eu
out=build/linux
g++ -std=c++17 -DNATIVE_REPLAY tests/variant_cases.cpp -o "$out/live-original"
g++ -std=c++17 -DNATIVE_REPLAY -DWEAK_A tests/variant_cases.cpp -o "$out/live-weak-a"
python3 cegis_replay.py --oracle python3 \
  --oracle-arg acceptance/required_live_oracle.py \
  --oracle-arg "$out/live-original" --oracle-arg "$out/live-weak-a" -- \
  "$out/spcycle" -p "$out" --entry required_live \
  --format json --repair maxsmt-cegis --replay-stdio \
  --repair-cost tests/required_live.costs --behavior-contracts tests/variant.behavior \
  "$PWD/tests/variant_cases.cpp" > "$out/required_live.json"
python3 - "$out/required_live.json" <<'PY'
import json, sys
r = json.load(open(sys.argv[1]))["cegis"]
print(r["status"], r["selected"], r["minimum_verified_cost"])
PY
~~~

- **预期结果**：第 1 轮 MaxSMT 优先选中代价 1 的 `Node::a`，符号重执行在 `drop=true` 上发现目标提前析构并交由原生探针确认反例，随即阻塞 `Node::a`；第 2 轮改选 `Node::b`（代价 5），返回 `VERIFIED_WITHIN_BOUNDS`。
- 相关输入：[字段代价](tests/required_live.costs) · [业务契约](tests/variant.behavior) · [原生对照驱动](acceptance/required_live_oracle.py)

### 演示 3：声明式库摘要与局部回调/出口拆环

自定义事件总线或回调槽无需硬编码 C++ 模型，只需提供 JSON 摘要（如 [tests/m3_library.json](tests/m3_library.json)）并传入 `--library-summaries`；对需要保持强引用至函数出口的场景可结合 `--repair exit-reset` 合成拆环语句：

~~~bash
"$out/spcycle" -p "$out" --entry summarized_dispatch_cycle \
  --library-summaries tests/m3_library.json --repair exit-reset --format json \
  "$PWD/tests/m3_callbacks.cpp"
~~~

---

## 五、实验评测与诚实结果口径

评测分为五部分：**工程回归**、**受控路径与修复消融**、**M1–M2 工程与算法增强实测**、**真实开源库评测**以及 **M3 声明式摘要留出评测**。在真实开源库与 M3 留出集上，我们严格区分“冻结旧版在未见用例上的**首次独立留出成绩**”与“补齐协议摘要后的**已知样本回归成绩**”，不将规则开发集混同为泛化率。

### 1. 工程回归与基础 47 入口集

- **当前版 CTest（含 M1–M3）**：Linux **31/31** 通过，Windows **23/23** 通过（较第 25 阶段基线 Linux 28/28、Windows 20/20 新增 `core_unit` 单元测试、`improvement_regression` 与 `m3_callback_regression`；Linux 额外包含依赖上游真实库环境的 8 项集成测试）。详见 [M1/M2 验收记录](acceptance/improvements/验收.md) 与 [M3 复验记录](acceptance/m3/复验.md)。
- **基础 47 入口对比**（`interval` vs `smt`）：两种后端在此集合上均为 **TP 19、TN 25、FP 0、FN 0、未决 3**（2 例在未知外部调用处保守未决，1 例涉及非线性算术或可达 UB）。该集合以单变量和结构测试为主，因此我们进一步构造了受控消融基准。[SMT 逐例结果](acceptance/phase25/original47-smt.json) · [区间逐例结果](acceptance/phase25/original47-interval.json)

### 2. 受控实验 I：路径约束精度消融（36 个留出入口）

在冻结的 132 个受控留出入口中，36 个路径入口（18 阳性 + 18 阴性，涵盖多变量关系、跨函数整数与位运算）通过原生 C++ 每例穷举 64 组输入确定真值：

| 约束处理策略 | 正确判定 / 36 | 误报 (FP) | 未决 | 阳性检出 / 18 |
|---|---:|---:|---:|---:|
| **B0** 独立求解各分支（不累计路径条件） | 8/36 | 9 | 19 | 8/18 |
| **B1** 非关系单变量区间域（`interval`） | 6/36 | 0 | 30 | 3/18 |
| **B2** 累计路径约束 SMT（`smt`） | **36/36** | **0** | **0** | **18/18** |

### 3. 受控实验 II：修复策略与 CEGIS 消融（30 个冻结任务）

30 个修复任务（每任务穷举全部合法字段组合 × 布尔输入，共 232 个组合）中，原生真值确认 26 个存在弱化安全解、4 个仅靠字段弱化无解：

| 修复策略 | 找到安全解 / 26 可弱化任务 | 已验证方案中错误弱化 | 说明 |
|---|---:|---:|---|
| **B3** 仅输出 MaxSMT 结构首选 | 未验证 | — | 不检查业务契约与提前析构 |
| **B4** 仅验证首选（无反例重选） | 15/26 | 0/15 | 首选违约时直接中止 |
| **B5** 原生反例确认后 CEGIS 重选 | **26/26** | **0/26** | 全部达到穷举最低安全代价，4 例正确判弱化无解 |

同机性能与预算敏感性测量见：[消融复现说明](acceptance/phase8/复现.md) · [原始计分](acceptance/phase8/scores.json) · [性能与预算报告](acceptance/phase8/性能与预算.md)。

### 4. M1–M2 工程与算法增强实测

围绕模块化编译、SMT 求解加速、CEGIS 冲突泛化与显式出口拆环的定量对照（[逐项数据](acceptance/improvements/验收.md)）：

| 改进项 | 基线表现 | 改进后表现 | 相对变化 |
|---|---:|---:|---:|
| **M1** 拆分 `spcycle_core` 后 Linux CLI 增量编译（中位数） | 16.422 s | **2.076 s** | **-87.4%** |
| **M2** 36 路径任务 Z3 总查询数（UNSAT Core 学习） | 346 次 | 311 次 | -10.1% |
| **M2** 36 路径任务 Z3 总查询数（+ SAT 模型复用） | 346 次 | **211 次** | **-39.0%** |
| **M2** 8 字段冲突基准 CEGIS 迭代轮次（极小冲突核心） | 8 轮 | **2 轮** | **-75.0%** |
| **M2** 30 冻结修复任务可修覆盖（新增 `--repair exit-reset`） | 26/30 | **27/30** | 攻克 `edit_08_2`（另 3 例在出口前即违约） |

### 5. 真实开源库评测与 M3 声明式摘要留出评测

每次新场景均遵循“先冻结旧版二进制 → 预登记病例与原生真值 → 零样本运行默认入口 → 记录首次留出成绩”的流程。**实际修复**要求工具输出源码编辑后，由独立驱动在原版源码上自动打补丁、重新编译真实库与探针，并通过原生析构顺序及全部业务事件核查。

#### （1）BehaviorTree.CPP 4.6.2、spdlog 1.14.1、Boost.Signals2 1.82.0（第 18–25 阶段）

| 真实库首次独立留出组（冻结旧版零样本评测） | 阳性 / 对照 | 阳性检出 | 实际修复 | 未决 / 全组 | 原始归档 |
|---|---:|---:|---:|---:|---|
| BehaviorTree.CPP & spdlog 新缓存变体 | 6 / 0 | 2/6 | 2/6 | 4/6 | [phase18](acceptance/phase18/scorecard.json) |
| Boost.Signals2 基本订阅与派发 | 2 / 2 | 0/2 | 0/2 | 4/4 | [phase20](acceptance/phase20/scorecard.json) |
| Boost.Signals2 派发期间修改订阅 | 3 / 3 | 0/3 | 0/3 | 6/6 | [phase22](acceptance/phase22/scorecard.json) |
| Boost.Signals2 修改订阅后递归派发 | 3 / 3 | 0/3 | 0/3 | 6/6 | [phase24](acceptance/phase24/scorecard.json) |

- **补齐协议摘要后的已知样本回归**：全部 **26/26** 个已知阳性样本（原 BT/spdlog 12 例 + 缓存变体 6 例 + Signals2 三组共 8 例）均实现检出并通过物理补丁编译与原生重放，**8/8** 个合法对照均确认合法且 0 误报（[汇总计分](acceptance/phase25/scorecard.json) · [复验规程](acceptance/phase25/复验.md)）。其中递归派发组 3 份物理补丁在普通版与析构插桩版上合计执行 216 次原生进程重放（另含原版 72 次）。

#### （2）M3 通用闭包与声明式摘要首次独立留出（8 个预登记未见入口）

引入局部 `std::function<void()>`、显式命名捕获 lambda 与 `--library-summaries` 后，在 4 组预登记新留出用例（4 阳性 / 4 阴性）上零样本实测（[完整实验记录](acceptance/m3/复验.md) · [逐例计分](acceptance/m3/scores.json)）：

| 留出用例组 | 阳性 / 阴性 | 检出 | 实际修复 | 误报 | 结果与诊断原因 |
|---|---:|---:|---:|---:|---|
| `pulse::Mailbox`（自定义单槽事件总线 + JSON 摘要） | 1 / 1 | **1/1** | **1/1** | 0/1 | 阳性由 `exit-reset` 物理修通并过原生验证；阴性判 `clear` |
| `BT::Signal<>`（`auto token = bus.subscribe(job)`） | 1 / 1 | 0/1 | 0/1 | 0/1 | **2/2 未决**：返回订阅句柄的摘要尚未支持 |
| `boost::signals2::signal`（`connect` 传入 `std::function`） | 1 / 1 | 0/1 | 0/1 | 0/1 | **2/2 未决**：旧 `signals2` 拦截器未桥接局部 `std::function` |
| `spdlog::sinks::callback_sink_st`（带 `const log_msg&` 形参） | 1 / 1 | 0/1 | 0/1 | 0/1 | **2/2 未决**：`closure_model` 暂不支持带形参回调与构造槽摘要 |
| **合计** | **4 / 4** | **1/4 (25%)** | **1/4 (25%)** | **0/4** | **6/8 未决（0 误报）**；未达 70% 泛化目标，但精确暴露 3 个缺口 |

---

## 六、已知局限与后续改进方向

对照《软件分析》课程的通用理论框架与 [完善方案.md](docs/完善方案.md)，当前版本的明确边界如下：

1. **M3 声明式摘要与闭包/容器泛化尚未闭环（当前 P0）**
   - 现有 `--library-summaries` 仅支持非静态 `void` 成员方法、单槽 `this.<slot>` 与零参 `std::function<void()>`；遇到带非所有权形参的回调（如 `const log_msg&`）、构造函数注册回调、多槽容器订阅以及返回订阅句柄（`auto token = bus.subscribe(job)`）时保守返回 `inconclusive`。
   - 现有标准容器建模仅覆盖局部变量与常量键，尚未扩展到**对象成员字段容器**与**符号键回退槽 `key:*`**。
2. **路径探索、状态归并与循环抽象**
   - 可选 `--state-merge` 目前仅覆盖指向同一后继的纯标量无副作用分支；一般**堆同构状态归并**、基于抽象解释的循环不变量（处理无界循环）、Concolic 回退与入口堆惰性初始化仍待实现。
3. **修复空间的统一优化**
   - `--repair exit-reset` 目前与 `maxsmt-cegis` 分离，仅限 `void` 入口在闭合 `}` 前插桩，尚未支持与字段弱化联合最小化代价、在提前 `return`/业务关闭点插桩以及原生 Oracle 直接闭环。
4. **C++ 语言特性与全程序覆盖（M4）**
   - 过程间调用仅覆盖主文件可见的直接自由函数，缺少基于 CHA/RTA/指针分析的**虚函数与函数指针控制流分析**及跨翻译单元（Whole-Program）分析。
   - `std::unique_ptr`、`std::enable_shared_from_this`、自定义析构函数中的显式拆环、C++ 异常栈展开与多线程并发交错尚未完整建模。
5. **内部代码遗留整理**
   - `spcycle_core` 已完成模块拆分，但 [src/engine/path_state.hpp](src/engine/path_state.hpp) 体量仍较大，且历史真实库转移仍保留 `.inc` 内联拼接。

---

## 七、仓库结构与答辩稿编译

```text
spcycle/
├── CMakeLists.txt          # CMake 构建与 31(Linux)/23(Win) 项 CTest 注册
├── README.md               # 项目说明、构建、演示与诚实实验汇总
├── SPECIFICATION.md        # 命令行接口、判定边界与 JSON 报告规范
├── cegis_replay.py         # CEGIS 原生 Oracle 交互桥接脚本
├── slides.tex / slides.pdf # 8 分钟课程答辩 Beamer 源稿与成品 PDF
├── src/                    # 核心源码（cli / core / frontend / constraints / engine / summaries / repair）
├── examples/               # 教学与演示样例（cycles.cpp / field_usage.cpp）
├── tests/                  # C++ 单元测试、Python 回归测试与 M3 摘要示例
├── acceptance/             # 各阶段受控消融、性能预算与真实库/M3 留出原始证据
└── docs/                   # 完善方案、开发交接、立项与调研归档文档
```

| 关注内容 | 入口文件 |
|---|---|
| CLI 入口与全局配置 | [src/cli/main.cpp](src/cli/main.cpp)、[src/core/limits.hpp](src/core/limits.hpp) |
| CFG 降低、显式调用栈与所有权符号执行 | [src/engine/executor.cpp](src/engine/executor.cpp)、[src/engine/path_state.hpp](src/engine/path_state.hpp)、[src/diagnostics.hpp](src/diagnostics.hpp) |
| 区间域、整数 SSA、Z3 BitVec 与冲突学习 | [src/symbolic_constraints.hpp](src/symbolic_constraints.hpp)、[src/smt_integers.hpp](src/smt_integers.hpp)、[src/smt_solver.hpp](src/smt_solver.hpp) |
| 通用容器、闭包与声明式/受审库摘要 | [src/summaries/container_model.cpp](src/summaries/container_model.cpp)、[src/summaries/closure_model.cpp](src/summaries/closure_model.cpp)、[src/summaries/library_summary.cpp](src/summaries/library_summary.cpp) |
| MaxSMT、CEGIS 冲突核心与出口拆环 | [src/repair/joint_repair.cpp](src/repair/joint_repair.cpp)、[src/cegis.hpp](src/cegis.hpp)、[src/repair/exit_reset.cpp](src/repair/exit_reset.cpp) |
| 规格、路线与完整实验记录 | [SPECIFICATION.md](SPECIFICATION.md)、[docs/完善方案.md](docs/完善方案.md)、[docs/开发交接.md](docs/开发交接.md)、[acceptance/验收报告.md](acceptance/验收报告.md) |

### 编译答辩投影片

[slides.tex](slides.tex) 为 16:9 中文 Beamer 源稿（含 `\note{}` 讲者备注），需具备 `ctex`、Fandol 字体与 TikZ 的 TeX Live 环境，在仓库根目录连续编译两遍以更新总页数（或直接展示 [slides.pdf](slides.pdf)）：

~~~sh
xelatex -interaction=nonstopmode -halt-on-error slides.tex
xelatex -interaction=nonstopmode -halt-on-error slides.tex
~~~
