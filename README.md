# spcycle · C++17 智能指针所有权符号执行与修复验证器

`spcycle` 是《软件分析》课程自选项目实现的一款面向 C++17 智能指针（`std::shared_ptr` / `std::weak_ptr`）的**路径敏感所有权分析与修复验证工具**。它从指定 C++ 入口函数出发，沿可行路径跟踪控制块、存储地址、强弱引用与作用域清理，在释放边界定位无外部根可达的强引用环或超期持久持有；在此基础上，通过 MaxSMT 联合选解、反事实符号重执行与原生探针反例反馈（CEGIS），寻找既能打断环或按期释放对象、又满足既有业务契约的最小代价字段改写方案。

[课程答辩 PDF](slides.pdf) · [Beamer 源稿](slides.tex) · [规格说明](SPECIFICATION.md) · [开发交接](开发交接.md) · [完整验收报告](acceptance/验收报告.md)

---

## 一、问题背景与课程技术映射

在 C++ 项目中，智能指针所有权缺陷通常包含两个相互制约的问题：

1. **何时真正构成超期保活？** 仅靠静态类型图或“赋值即报环”会产生大量误报——两条成环边可能位于互斥分支，或者在退出前已被 `reset()` / 覆盖写拆除，亦或对象此时仍合法地由外部根持有。
2. **改哪条边才不会破坏业务？** 即使存在真实强环，直接将改动成本最低的字段弱化为 `weak_ptr`，也可能导致对象在关键检查点之前提前析构，或让已经入队、必须交付的任务在执行前丢失执行者。

本项目将《软件分析》课程中的多项核心技术串联为统一闭环：

| 课程主题 | 本项目中的具体设计 | 源码位置 |
|---|---|---|
| **近似性与三值判定**（第 1、6、14 讲） | 以符号执行作为有界路径上的**下近似（Under-approximation）**缺陷发现；无截断且无外逸时给出可重放见证，触及预算、求解超时、可达 UB 或未建模调用时保守返回 `inconclusive`（“不知道”） | [main.cpp](src/main.cpp)、[diagnostics.hpp](src/diagnostics.hpp) |
| **指针与堆对象建模**（第 9 讲） | 流敏感、域敏感强更新；将指针句柄拆分为**控制块（`OwnerGroup`）**与**存储地址（`StoredAddress`）**，支持别名构造与 `weak_ptr::lock()`；在边界强边图上以 Tarjan 算法求强连通分量（SCC）并检查外部根可达性 | [main.cpp](src/main.cpp)、[diagnostics.hpp](src/diagnostics.hpp)、[recovery_contracts.hpp](src/recovery_contracts.hpp) |
| **过程间分析**（第 7、8 讲） | 采用受深度上限约束的**显式活动调用栈**保证调用-返回上下文精确匹配，按值/引用传参与写回；对可见静态工厂与已审查库操作提供摘要 | [main.cpp](src/main.cpp)、[static_factory.hpp](src/static_factory.hpp)、[constructor.hpp](src/constructor.hpp) |
| **SSA、SMT 与关系约束**（第 11、13、14、16 讲） | 提供非关系单变量区间并集（`interval`）与累计 Z3 求解（`smt`）双后端；`smt` 后端维护路径内整数 SSA、8–64 位 BitVec 编码及 C++17 有符号溢出/除零/非法移位 UB 检查 | [symbolic_constraints.hpp](src/symbolic_constraints.hpp)、[smt_integers.hpp](src/smt_integers.hpp)、[smt_solver.hpp](src/smt_solver.hpp) |
| **程序合成与 CEGIS 修复**（第 17、18 讲） | 以字段声明（Clang USR）为布尔决策变量，用 Z3 `Optimize`（MaxSMT）建立拓扑序断环约束并最小化编辑代价；将候选方案从入口反事实重执行，结合外部原生 Oracle 确认反例并添加阻塞子句迭代重选 | [joint_repair.hpp](src/joint_repair.hpp)、[repair_trace.hpp](src/repair_trace.hpp)、[repair_verification.hpp](src/repair_verification.hpp)、[cegis.hpp](src/cegis.hpp) |

---

## 二、总体架构与判定边界

```text
C++17 源码 + compile_commands.json
        │
        ▼
[前端解析] libclang AST ──► 显式作用域清理 CFG（normal / early-return Leave 边）
        │
        ▼
[路径敏感符号执行] 显式调用栈 + 控制块/存储指针状态 + 约束后端（interval / Z3 SSA+BV）
        │
        ▼
[释放边界观察] 级联引用计数释放 ──► 强边图 Tarjan SCC + 外部根可达性 + 期限契约检查
        │                                       │
        │                                       ▼
        │                             诊断 JSON（源码位置、路径条件、具体输入见证）
        ▼
[CEGIS 安全修复闭环]
  MaxSMT 最小代价联合选解 ──► 符号反事实重执行（期限 + 业务契约） ──► 原生 Oracle 复核
        ▲                                                                    │
        └─────────────────── 确认反例，添加阻塞子句重选 ◄──────────────────────┘
```

### 核心判定边界与默认预算

- **约束后端提示**：CLI 的 `--constraint-engine` 默认值为 `interval`（仅支持单变量 32 位有符号 `int` 与字面量比较，保持与早期回归兼容）。演示多变量关系谓词、跨函数标量计算或 Boost.Signals2 样例时，请显式传入 `--constraint-engine smt`。
- **释放与期限**：边界默认取入口函数正常退出（全部局部变量逆序清理且返回值移交后），也可通过 `--boundary-line N` 指定观察行或通过 `--contracts FILE` 指定对象分配点与释放期限。
- **修复范围与可信口径**：`--repair maxsmt --verify-repair` 仅验证结构最优首选；`--repair maxsmt-cegis` 在原生反例确认后阻塞失败组合并继续搜索。状态 `VERIFIED_WITHIN_BOUNDS` 表示候选方案在给定字段空间、业务契约与探索预算内未发现违例，不等价于无界循环或任意未建模调用下的全程序验证。
- **诊断解读原则**：读取 JSON 时务必先检查 `analysis_status`、`boundary_reached`、`limitation` 与 `cutoffs`，再读取 `diagnostics`、`release_boundaries`、`recovery_contracts`、`repair_verification` 和 `cegis`。**空 `diagnostics` 只有在 `analysis_status == "complete"` 且 `boundary_reached == true` 时才表示有界探索内未检出环。** 完整接口与字段定义见 [SPECIFICATION.md](SPECIFICATION.md)。

| 预算参数 | 默认值 | 限制对象 |
|---|---:|---|
| `--max-call-depth` | 16 | 活动调用栈深度（含入口与工厂转发） |
| `--max-loop-iterations` | 5 | 单次激活中每个循环允许展开的次数 |
| `--max-states` | 10000 | 单入口累计接纳的 CFG 工单状态数 |
| `--solver-timeout-ms` | 1000 ms | 单次 Z3 路径/优化求解时限 |
| `--analysis-timeout-s` | 60 s | 单入口协作式分析总时限 |

---

## 三、从源码构建

构建依赖：CMake 3.20+、C++17 编译器、Python 3、libclang C API 头文件与动态库、Z3（`z3++.h` 及链接库）。以下命令均从 `project` 根目录执行；CMake 会自动导出 `compile_commands.json`。

### Linux / WSL（Bash）

具备标准 LLVM / Z3 开发包的 Linux 环境可直接配置 `cmake -S . -B build/readme-linux -DLLVM_ROOT=/usr/lib/llvm-18`。若头文件与共享库位于不同路径（如本工作区 WSL 环境），可分别指定；内存受限环境建议关闭优化：

~~~bash
out=build/readme-linux
cmake -S . -B "$out" -DCLANG_INCLUDE=/mnt/d/LLVM/include \
  -DCLANG_LIBRARY=/usr/lib/llvm-18/lib/libclang.so.1 -DCMAKE_CXX_FLAGS="-O0 -g0"
cmake --build "$out" --parallel 4
ctest --test-dir "$out" -j3 --output-on-failure
~~~

### Windows / PowerShell

本机验证工具链为 MinGW-w64、LLVM 与 Z3 4.13.3。若已安装独立 Z3 SDK，可直接传入 `-DZ3_ROOT=...`；以下示例从 Python wheel 提取 SDK，并使用 `subst` 将含中文字符的路径映射到空闲盘符以兼容 MinGW Make：

~~~powershell
$env:Path = "D:\mingw64\bin;D:\LLVM\bin;" + $env:Path
python -m pip install --no-deps --only-binary=:all: --target build/z3-sdk z3-solver==4.13.3.0
if ($LASTEXITCODE -ne 0) { throw 'Z3 SDK 安装失败' }
if (Test-Path R:\) { throw '请改用空闲盘符，并同步替换下文的 R:' }
subst R: (Get-Location).Path
if ($LASTEXITCODE -ne 0) { throw '映射项目目录失败' }
try {
    $out = 'R:/build/readme-win'
    cmake -S R:/ -B $out -G 'MinGW Makefiles' -DLLVM_ROOT=D:/LLVM -DZ3_ROOT=R:/build/z3-sdk/z3
    if ($LASTEXITCODE -ne 0) { throw '配置失败' }
    cmake --build $out --parallel 4
    if ($LASTEXITCODE -ne 0) { throw '编译失败' }
    ctest --test-dir $out --output-on-failure
    if ($LASTEXITCODE -ne 0) { throw '回归失败' }
    & "$out/spcycle.exe" -p $out --entry exclusive_pair --constraint-engine smt --format json R:/tests/smt_cases.cpp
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

运行分析器并将输出的具体整数见证交给原生 `std::shared_ptr` 重放程序 `smt_replay`：

~~~bash
set -eu
out=build/readme-linux
for entry in exclusive_pair feasible_pair; do
  "$out/spcycle" -p "$out" --entry "$entry" --constraint-engine smt --format json \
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
- **对比实验**：将 `--constraint-engine smt` 换为 `--constraint-engine interval` 可直接观察非关系区间域在多变量条件上的局限；附加 `--dump-smt <dir>` 可导出完整的 SMT-LIB2 查询文件。

### 演示 2：CEGIS 反例驱动修复——自动拒绝导致提前析构的最便宜字段

在 [tests/variant_cases.cpp](tests/variant_cases.cpp) 的 `required_live(bool drop)` 中，对象 `h` 与 `t` 通过 `h->a = t` 和 `t->b = h` 成环，随后在 `drop == true` 时执行 `t.reset()`，并在第 98 行调用 `checkpoint()`。配置中字段 `a` 代价为 1、`b` 代价为 5、`c` 禁改，业务契约要求第 94 行分配的 `t` 在第 98 行检查点前必须仍存活。

~~~bash
set -eu
out=build/readme-linux
g++ -std=c++17 -DNATIVE_REPLAY tests/variant_cases.cpp -o "$out/live-original"
g++ -std=c++17 -DNATIVE_REPLAY -DWEAK_A tests/variant_cases.cpp -o "$out/live-weak-a"
python3 cegis_replay.py --oracle python3 \
  --oracle-arg acceptance/required_live_oracle.py \
  --oracle-arg "$out/live-original" --oracle-arg "$out/live-weak-a" -- \
  "$out/spcycle" -p "$out" --entry required_live --constraint-engine smt \
  --format json --repair maxsmt-cegis --replay-stdio \
  --repair-cost tests/required_live.costs --behavior-contracts tests/variant.behavior \
  "$PWD/tests/variant_cases.cpp" > "$out/required_live.json"
python3 - "$out/required_live.json" <<'PY'
import json, sys
r = json.load(open(sys.argv[1]))["cegis"]
print(r["status"], r["selected"], r["minimum_verified_cost"])
PY
~~~

- **预期结果**：第 1 轮 MaxSMT 优先选中低代价字段 `Node::a`（代价 1），符号重执行在 `drop=true` 上发现目标提前析构并交由原生探针确认反例，随即添加阻塞子句；第 2 轮改选 `Node::b`（Clang USR `c:@S@Node@FI@b`，代价 5），最终返回 `VERIFIED_WITHIN_BOUNDS`。检查 `cegis.iterations` 与 `native_replays` 可追踪完整反馈链。
- 相关输入：[字段代价](tests/required_live.costs) · [业务契约](tests/variant.behavior) · [原生对照驱动](acceptance/required_live_oracle.py)

---

## 五、实验评测与诚实结果口径

评测分为四部分：**工程回归**、**受控路径消融**、**受控修复消融**以及**真实开源库评测**。在真实开源库上，我们严格区分“冻结旧版在未见用例上的**首次独立留出成绩**”与“补齐协议摘要后的**已知样本回归成绩**”，不将规则开发集混同为泛化率。

### 1. 工程回归与基础 47 入口集

- **CTest 全量回归**：Linux **28/28** 通过，Windows **20/20** 通过（Linux 额外包含依赖上游真实库环境的集成测试）。
- **基础 47 入口对比**（`interval` vs `smt`）：

~~~bash
out=build/readme-linux
for mode in interval smt; do
  python3 -B tests/symbolic_experiment.py "$out/spcycle" --legacy \
    --constraint-engine "$mode" --repair maxsmt-cegis --repair-scope all \
    --output "$out/original47-$mode.json" || exit 1
done
~~~

两种后端在此集合上均为 **TP 19、TN 25、FP 0、FN 0、未决 3**（2 例在未知外部调用处保守未决，1 例涉及非线性算术或可达 UB）。由于该集合以单变量和结构测试为主，对累计 SMT 的精度增益区分度有限，因此我们进一步构造了受控消融基准。[SMT 逐例结果](acceptance/phase25/original47-smt.json) · [区间逐例结果](acceptance/phase25/original47-interval.json)

### 2. 受控实验 I：路径约束精度消融（36 个留出入口）

在冻结的 132 个受控留出入口中，36 个路径入口（18 阳性 + 18 阴性，涵盖多变量关系、跨函数整数与位运算）通过原生 C++ 每例穷举 64 组输入确定真值：

| 约束处理策略 | 正确判定 / 36 | 误报 (FP) | 未决 | 阳性检出 / 18 |
|---|---:|---:|---:|---:|
| **B0** 独立求解各分支（不累计路径条件） | 8/36 | 9 | 19 | 8/18 |
| **B1** 非关系单变量区间域（`interval`） | 6/36 | 0 | 30 | 3/18 |
| **B2** 累计路径约束 SMT（`smt`） | **36/36** | **0** | **0** | **18/18** |

结果显示：丢弃前序条件（B0）会因拼接互斥分支产生 9 个误报；非关系区间域（B1）虽无误报，但在多变量关系上被迫退回 30 个未决；累计路径 SMT（B2）在保持 0 误报的同时将覆盖率与召回率提升至 36/36。

### 3. 受控实验 II：修复策略与 CEGIS 消融（30 个冻结任务）

30 个修复任务（每任务穷举全部合法字段组合 × 布尔输入，共 232 个组合）中，原生真值确认 26 个存在安全解、4 个在登记候选空间中无解：

| 修复策略 | 找到安全解 / 26 可修任务 | 已验证方案中错误弱化 | 说明 |
|---|---:|---:|---|
| **B3** 仅输出 MaxSMT 结构首选 | 未验证 | — | 不检查业务契约与提前析构 |
| **B4** 仅验证首选（无反例重选） | 15/26 | 0/15 | 首选违约时直接中止 |
| **B5** 原生反例确认后 CEGIS 重选 | **26/26** | **0/26** | 全部达到穷举最低安全代价，4 例正确判无解 |

同机性能与预算敏感性测量（含耗时中位数/P95、工作集与 5 项预算单因素扫描）见：[消融复现说明](acceptance/phase8/复现.md) · [原始计分](acceptance/phase8/scores.json) · [性能与预算报告](acceptance/phase8/性能与预算.md)。

### 4. 真实开源库评测（BehaviorTree.CPP 4.6.2、spdlog 1.14.1、Boost.Signals2 1.82.0）

每次新场景均遵循“先冻结旧版二进制 → 预登记病例与原生真值 → 零样本运行默认入口 → 记录首次留出成绩”的流程。**实际修复**要求工具输出源码编辑后，由独立驱动在原版源码上自动打补丁、重新编译真实库与探针，并通过原生析构顺序及全部业务事件核查。

| 真实库首次独立留出组（冻结旧版零样本评测） | 阳性 / 对照 | 阳性检出 | 实际修复 | 未决 / 全组 | 原始归档 |
|---|---:|---:|---:|---:|---|
| BehaviorTree.CPP & spdlog 新缓存变体 | 6 / 0 | 2/6 | 2/6 | 4/6 | [phase18](acceptance/phase18/scorecard.json) |
| Boost.Signals2 基本订阅与派发 | 2 / 2 | 0/2 | 0/2 | 4/4 | [phase20](acceptance/phase20/scorecard.json) |
| Boost.Signals2 派发期间修改订阅 | 3 / 3 | 0/3 | 0/3 | 6/6 | [phase22](acceptance/phase22/scorecard.json) |
| Boost.Signals2 修改订阅后递归派发 | 3 / 3 | 0/3 | 0/3 | 6/6 | [phase24](acceptance/phase24/scorecard.json) |

- **首次留出揭示的真实边界**：4 组首次独立留出中，除“已有持有点组合”的 2 例外，遇到未建模的库函数位置、两槽历史缓存、裸指针写入、多字段回调捕获或嵌套派发帧时，分析器均主动返回 `inconclusive`（**0 误报，但检出与修复均为 0**）。这直接反映了当前真实库协议摘要的泛化瓶颈。
- **补齐协议摘要后的已知样本回归**：在针对上述缺口补全转移与回调模型后，全部 **26/26** 个已知阳性样本（原 BT/spdlog 12 例 + 缓存变体 6 例 + Signals2 三组共 8 例）均实现检出并通过物理补丁编译与原生重放，**8/8** 个合法对照均确认合法且 0 误报（[汇总计分](acceptance/phase25/scorecard.json)）。例如递归派发组 3 份物理补丁在普通版与析构插桩版上合计执行 216 次原生进程重放（另含原版 72 次），逐项核对内外层写入顺序、过期快照与析构位置。

在准备齐归档源树与编译数据库的 Linux 环境中，可按如下命令复现递归派发组的物理补丁重放，或运行完整性审计脚本校验冻结哈希：

~~~bash
out=build/readme-linux
python3 -B acceptance/phase25/reentrant.py "$out/spcycle" --physical \
  --output "$out/recursive-results.json"
python3 -B acceptance/phase25/audit.py
~~~

详细复验规程见 [acceptance/phase25/复验.md](acceptance/phase25/复验.md) · [递归派发原生真值](acceptance/phase24/native-truth.json) · [物理补丁与重放记录](acceptance/phase25/recursive-results.json)。

---

## 六、已知局限与后续改进方向

对照《软件分析》课程的通用理论框架，当前版本仍存在以下明确局限，也是后续最值得推进的改进方向：

1. **真实库摘要依赖指纹门控与窄语法模板（实用泛化瓶颈）**
   - `Blackboard`、`spdlog` 与 `Signals2` 的真实库模型通过头文件/实现指纹校验、固定锚点或受限回调 AST 形态识别副作用，而非通用跨过程语义推理。当上游版本更新或用户写法偏离已审模板时，工具会保守退回 `inconclusive`。
   - **改进方向**：向声明式库摘要、标准容器（`std::vector` / `std::unordered_map`）与一般 `std::function`/lambda 闭包的通用建模演进，并引入类似符号抽象（第 15 讲）的方法自动构造可复用摘要。
2. **符号执行策略缺乏高级剪枝与动态回退（对应第 1、14、16 讲）**
   - 当前采用纯 FIFO 广度优先队列逐分支 Eager 求解，缺少**冲突驱动剪枝（UNSAT Core 学习）**、**堆同构状态合并（State Merging）**以及面对非线性约束或未知外部调用时的**动态符号执行（Concolic）回退**。
   - 循环仅支持常量界 `for` 与固定展开上限的 `while`，未与抽象解释（如区间/八边形域 + 加宽）结合以支持无界循环分析；对作为入口参数传入的指针尚未实现惰性初始化（Lazy Initialization）。
3. **CEGIS 阻塞子句粒度过粗（对应第 12、17 讲）**
   - 目前每轮原生反例确认后，仅添加一条排除**当前完整布尔赋值**的点式阻塞子句；当候选字段较多时，未能从冲突中泛化出极小不可行子集（Minimal Unsatisfiable Core），最坏情况下需枚举大量冗余组合。
4. **C++ 语言特性与全程序覆盖有限（对应第 7–10 讲）**
   - 过程间调用仅覆盖主文件可见的直接自由函数，缺少基于 CHA/RTA/指针分析的**虚函数与函数指针控制流分析**，也未支持跨翻译单元（Whole-Program）分析；`UseIndex` 静态用途索引亦限于单翻译单元主文件。
   - `std::unique_ptr`、`std::enable_shared_from_this`、自定义析构函数中的显式拆环、C++ 异常栈展开与多线程并发交错尚未完整建模。
5. **代码模块化重构**
   - 核心执行与调度逻辑集中在单文件 [src/main.cpp](src/main.cpp)（约 2680 行）并通过 `.inc` 片段拼接，后续宜按“前端/CFG、符号堆与转移、约束后端、库摘要插件、修复与验证”拆分为独立编译单元，并将默认约束后端切换为 `smt`。

---

## 七、仓库结构与答辩稿编译

| 关注内容 | 入口文件 |
|---|---|
| CFG 降低、显式调用栈与所有权符号执行 | [src/main.cpp](src/main.cpp)、[src/diagnostics.hpp](src/diagnostics.hpp)、[src/recovery_contracts.hpp](src/recovery_contracts.hpp) |
| 区间域、整数 SSA 与 Z3 BitVec 求解 | [src/symbolic_constraints.hpp](src/symbolic_constraints.hpp)、[src/smt_integers.hpp](src/smt_integers.hpp)、[src/smt_solver.hpp](src/smt_solver.hpp) |
| MaxSMT 联合选解、反事实重执行与 CEGIS | [src/joint_repair.hpp](src/joint_repair.hpp)、[src/repair_trace.hpp](src/repair_trace.hpp)、[src/repair_verification.hpp](src/repair_verification.hpp)、[src/cegis.hpp](src/cegis.hpp) |
| 受审库协议摘要（BT / spdlog / Signals2） | [src/blackboard_implementation.hpp](src/blackboard_implementation.hpp)、[src/spdlog_cache_sites.hpp](src/spdlog_cache_sites.hpp)、[src/signals2_model.hpp](src/signals2_model.hpp) |
| 静态字段用途索引与构建配置 | [src/field_usage.hpp](src/field_usage.hpp)、[CMakeLists.txt](CMakeLists.txt)、[cegis_replay.py](cegis_replay.py) |
| 规格、交接与完整实验记录 | [SPECIFICATION.md](SPECIFICATION.md)、[开发交接.md](开发交接.md)、[实施方案.md](实施方案.md)、[acceptance/验收报告.md](acceptance/验收报告.md) |

### 编译答辩投影片

[slides.tex](slides.tex) 为 16:9 中文 Beamer 源稿（含 `\note{}` 讲者备注），需具备 `ctex`、Fandol 字体与 TikZ 的 TeX Live 环境，在项目根目录连续编译两遍以更新总页数（或直接展示已编译的 [slides.pdf](slides.pdf)）：

~~~sh
xelatex -interaction=nonstopmode -halt-on-error slides.tex
xelatex -interaction=nonstopmode -halt-on-error slides.tex
~~~
