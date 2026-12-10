# SPCycle-SMT：基于 SMT 符号分析的 C++ 智能指针循环引用检测与安全弱化建议——可实施课程项目技术规范

## 项目重定位与现有基线审查

本次方案不是从零设计。已核对用户上传的《spcycle 已实现内容与开发交接》原文：当前工具已经具备基于 libclang 的 AST/CFG 处理、`PathState` 路径状态、局部和字段槽、分配实例、上下文敏感过程调用、级联释放、Tarjan SCC、字段用途 `UseIndex`、弱观察者、真实项目 holdout，以及 47 个入口 × 3 个上下文深度的符号实验；现有整数约束主要是单个四字节有符号入口参数上的区间集合，跨函数整数符号映射正是交接文档明确列出的后续扩展点。fileciteturn0file0

因此，项目不应重写一个“新的循环引用检测器”，而应把已有系统升级成一个**有限边界内可验证的所有权修复系统**。最终研究问题应收敛为三个：

\[
\text{Detection: }\exists X.\;RetentionViolation(P,X)
\]

\[
\text{Synthesis: }W^*=\arg\min_W Cost(W)
\]

\[
\text{Verification: }\exists X.\;Bad(P_W,X)
\]

其中 \(P\) 是原程序，\(W\) 是一组 `shared_ptr → weak_ptr` 的字段弱化决策，\(P_W\) 是实施弱化并重写访问后的反事实程序，`Bad` 包括回收失败、提前析构、必要访问失效和显式行为契约失败。符号执行通过路径条件和求解器判断分支可达性，是成熟的程序分析路线；KLEE 的经典架构就是维护多个符号状态并在分支处向约束求解器查询可行性。citeturn656967search4turn656967search5

课程项目应避免两个容易夸大的说法。第一，`shared_ptr` 是引用计数所有权机制，不是一般意义上的 tracing GC；项目研究的是**引用计数能否满足预期回收契约**。第二，最终结论不能写“修复绝对安全”，而应写成 **`VERIFIED_WITHIN_BOUNDS`**：即在给定调用深度、循环展开、建模语义和求解预算下，没有找到违反契约的输入。SMT 求解器本身就可能返回 `unknown`，Z3 的求解和优化 API 都提供 `reason_unknown` 一类接口，因此 UNKNOWN 必须成为一级结果，而不是被当作 UNSAT。citeturn400363search12turn400363search13

建议课程项目的最终定位为：

> **在已有路径敏感所有权分析器上，引入 SMT 精确路径约束、控制块生命周期模型、MaxSMT 多字段修复综合以及反事实生命周期验证，使工具能够输出“可重放的循环滞留反例 + 最低代价候选弱化方案 + 有界安全验证结论”。**

这比“检测环 + 根据字段用途推荐 weak\_ptr”有明显技术提升，同时又能够最大限度复用已有代码。

## 总体架构与逐模块迁移方案

### 架构原则

Clang 的 LibTooling 本身就是面向独立 C++ 源码工具的官方接口，能够使用 compilation database 驱动与真实构建一致的解析；`compile_commands.json` 的每个条目描述一个翻译单元的具体编译命令，因此继续沿用现有 libclang/编译数据库路线是合理的，不需要为了 SMT 改成 LLVM IR 或重写前端。citeturn716585search0turn312749search1turn312749search27

建议目标架构不是“大重构”，而是以下增量结构：

```text
现有 ControlFlow / PathState
          │
          ▼
 SymbolicValue + ConstraintStore
          │
          ├─────────────► Z3Solver
          │
          ▼
 Ownership/Lifetime State
          │
          ├─────────────► SCC + ReclamationChecker
          │
          ▼
 Repair Candidate Set
          │
          ├─────────────► MaxSMTOptimizer
          │
          ▼
 CounterfactualExecutor
          │
          ├─────────────► SafetyVerifier
          │
          └─────────────► CEGISEngine
```

关键取舍是：**前四周不要引入一套全新的 IR。** 当前 `ControlFlow::lower/counted/scope/run` 已经能表达 `Statement / Branch / Call / Return / Leave / CountedLoop`，且清理语义已被大量回归测试保护。fileciteturn0file0 初期只增加“符号表达式层”和“控制块层”；只有当反事实转换开始要求统一表达 `lock()`、`reset()` 和字段读写时，再加入一个很薄的 Ownership IR。

### 第一阶段：替换 IntegerDomain，而不是替换 PathState

当前 `PathState` 中与执行未来有关的内容都参与 `key()`，这是已有系统保持路径一致性的关键。fileciteturn0file0 新方案建议保留：

```cpp
struct PathState {
    HeapGraph graph;
    LocalSlots locals;
    WeakHandles weak_handles;
    ReturnedOwner returned;

    SymbolEnv symbols;          // 新增
    ConstraintStore pc;         // 新增
    DefinednessState defined;   // 新增
    CoverageState coverage;     // 新增
};
```

新增统一符号值：

```cpp
struct SymbolicValue {
    Sort sort;                  // Bool / BV / ObjectId / OwnerGroupId
    Expr expr;
    Expr defined;               // 该表达式是否在 C++ 语义下有定义
};
```

`IntegerDomain` 不要立即删除。第一阶段保留为快速前置剪枝，并增加：

```cpp
enum class ConstraintMode {
    IntervalOnly,
    SMTOnly,
    IntervalThenSMT
};
```

这样可以直接做受控消融实验：同一前端、同一路径探索、同一所有权模型，只替换约束引擎，避免把“SMT 改善”与其他重构混在一起。

### 第二阶段：建立独立求解层

不要让 `PathState` 到处持有 `z3::expr`。建议做求解后端抽象：

```cpp
enum class CheckResult {
    Sat,
    Unsat,
    Unknown,
    Timeout
};

struct SolverAnswer {
    CheckResult result;
    std::optional<Model> model;
    std::string reason_unknown;
    uint64_t elapsed_us;
};

class ConstraintSolver {
public:
    virtual AssumptionId add(const Expr&) = 0;
    virtual SolverAnswer check(
        std::span<const AssumptionId>
    ) = 0;
};
```

具体实现使用 `z3::solver`。路径探索采用 assumption literals：

```text
a17 => (x > y)
a18 => (mode == 2)
check(a17, a18, ...)
```

这样可以增量复用求解器，而不必给每条路径重新构造全部公式。Z3 支持断言栈、标准 SMT 约束求解和程序化 API；其优化模块也支持线性目标和 MaxSMT，因此检测与修复可以共享同一底层。citeturn312749search28turn312749search36

### 第三阶段：程序级索引而非立刻做全跨 TU 符号执行

现有工具只读取一个源文件对应的编译命令并分析可见函数。fileciteturn0file0 完整跨翻译单元分析很容易把课程项目拖入链接、ODR、模板实例和虚调用问题。建议核心版只增加：

```cpp
struct ProgramIndex {
    DenseMap<USR, FunctionDeclInfo> functions;
    DenseMap<USR, FieldDeclInfo> fields;
    DenseMap<USR, FunctionSummary> summaries;
};
```

对每个 compilation database 条目独立建索引，然后按照 USR 合并声明。Clang 官方 compilation database 就是用于为每个翻译单元恢复真实编译参数的。citeturn312749search1turn312749search20

**必做：** 可见定义 + 已建立摘要的跨过程传播。  
**扩展：** 真正跨 TU body 分析、虚分派全局解析、模板实例去重。

### 推荐目录迁移

不要直接把现有 `main.cpp` 拆成十几个文件再开始功能开发。建议按可编译的小步迁移：

```text
src/main.cpp
src/symbolic_constraints.hpp
src/static_factory.hpp
src/diagnostics.hpp
src/field_usage.hpp
        │
        ▼
阶段 A
src/smt/expr.hpp
src/smt/z3_solver.hpp
src/smt/z3_solver.cpp
        │
        ▼
阶段 B
src/ownership/control_block.hpp
src/ownership/lifetime.hpp
        │
        ▼
阶段 C
src/repair/maxsmt.hpp
src/repair/counterfactual.hpp
src/repair/cegis.hpp
        │
        ▼
阶段 D
再把 main.cpp 中稳定职责拆出
```

这是比“先彻底重构再开发”风险低得多的路线。

## SMT 语义、跨过程约束与 C++ 正确性边界

### SSA 与 BitVec 设计

普通整数建议编码为 BitVec，而不是 Z3 `Int`，因为无符号算术在 C++ 中按 \(2^N\) 取模，整数提升和有符号/无符号转换都会改变比较语义。C++ 标准草案明确规定无符号整数算术模 \(2^N\)，而有符号结果超出可表示范围属于未定义行为。citeturn645844search2turn400363search1

因此以下编码是错误的：

```text
int32_t x;
x + 1   ==> bvadd(x, 1)
```

因为 BitVec 会天然环绕，而标准 C++ 有符号溢出并非环绕语义。LLVM 自己也显式区分 `nsw` 溢出，并将有符号溢出建模为 poison/UB 相关语义。citeturn656967search3

建议表达式返回二元组：

\[
\llbracket e \rrbracket=(value_e,defined_e)
\]

例如有符号 32 位加法：

\[
wide = sext_{33}(x)+sext_{33}(y)
\]

\[
defined =
INT32\_MIN\le wide\le INT32\_MAX
\]

\[
value = extract_{31:0}(wide)
\]

路径真正继续执行时加入：

\[
PC := PC\land defined
\]

但报告中保留 `undefined_behavior_path=true`，防止工具利用 UB 路径消失去“证明修复安全”。

至少应实现：

- `+ - *` 的有符号溢出约束；
- 除零；
- `INT_MIN / -1`；
- 非法移位宽度；
- 有符号/无符号比较；
- integer promotion；
- 常见 cast。

C++ 标准规定较小整数类型在很多表达式中要先发生整数提升，因此 `char/short` 直接按原位宽计算也会造成语义错误。citeturn645844search0turn645844search4

### SMT 查询例

对于：

```cpp
if (x > y)
    a->next = b;

if (y >= x)
    b->next = a;
```

生成：

```smt2
(declare-fun x () (_ BitVec 32))
(declare-fun y () (_ BitVec 32))

(assert (bvsgt x y))
(assert (bvsge y x))

(check-sat)
```

结果应为 `unsat`。

对于：

```cpp
if ((x & 1u) == 0)
```

在 usual arithmetic conversions 后应使用正确的无符号位宽，而不是将其翻译为数学整数 `% 2`。C++ 的整数提升和算术转换规则需要由 Clang 类型信息驱动。citeturn645844search0turn645844search4

### 跨过程符号映射

这是现有工具最值得先做的 SMT 扩展，因为交接文档已经指出：`enter` 目前对布尔和 owner 有专门绑定，而整数比较主要局限于入口参数。fileciteturn0file0

建议调用状态显式维护：

```cpp
struct InvocationBinding {
    DenseMap<FormalId, SymbolicValue> value_bindings;
    DenseMap<FormalId, SlotId> ref_bindings;
    DenseMap<FormalId, OwnerValue> owner_bindings;
};
```

调用：

```cpp
void helper(int n, Node& a, Node& b) {
    if (n > 4)
        a.next = b;
}

void entry(int x) {
    helper(x + 1, a, b);
}
```

进入 helper 时不是创建“新符号 n”，而是：

\[
n_0 = x_0 + 1
\]

于是 helper 中的守卫：

\[
n_0>4
\]

自然变成：

\[
x_0+1>4
\]

`apply_exit` 不应把 callee 的整套符号变量拷回 caller，而是输出：

```cpp
struct SymbolicSummary {
    Expr precondition;
    vector<ConditionalOwnershipEffect> effects;
    optional<SymbolicValue> return_value;
    bool complete;
};
```

例如：

```text
pre: true
effect:
    guard: x + 1 > 4
    write: a.next = b
```

这比“调用者和被调者各自维护路径公式然后拼接”更易缓存，也更适合上下文敏感摘要。

### 路径完整性要成为一等状态

现有系统已经使用 `analysis_status/limitation/boundary_reached` 防止空诊断掩盖分析丢失。fileciteturn0file0 新版本建议形式化为：

```cpp
enum class Completeness {
    Complete,
    StateBudgetExceeded,
    PredicateBudgetExceeded,
    CallDepthExceeded,
    LoopBoundExceeded,
    SolverUnknown,
    SolverTimeout,
    UnsupportedSemantics,
    OpaqueExternalEffect
};
```

最终只有：

```text
所有相关路径 Complete
且
验证查询 UNSAT
```

才能得到：

```text
VERIFIED_WITHIN_BOUNDS
```

任一相关路径出现 UNKNOWN、超时或 unsupported，结果降为：

```text
UNVERIFIED
```

不能把“没找到反例”写成“安全”。

## 所有权、控制块、weak_ptr 与回收模型

### 对象身份必须与所有权身份分离

当前工具以路径内 allocation instance 追踪对象，这已经解决了“同一分配点两次调用”被混为一个对象的问题。fileciteturn0file0 新版需要再增加 **OwnerGroup/ControlBlock** 层。

建议数据模型：

```cpp
using ObjectId     = uint32_t;
using OwnerGroupId = uint32_t;
using HandleId     = uint32_t;

struct SharedHandle {
    HandleId id;
    OwnerGroupId owner;
    ObjectId stored_object;
    SlotId slot;
};

struct WeakHandle {
    HandleId id;
    OwnerGroupId owner;
    ObjectId stored_object;
    SlotId slot;
};

struct OwnerGroup {
    OwnerGroupId id;
    ObjectId managed_object;
};
```

这是为了正确覆盖 aliasing constructor 一类情况：C++ `shared_ptr` 可以“share ownership with r”但存储另一个指针值，因此“对象地址相同”和“共享所有权组相同”不能视为同一个概念。citeturn312749search2turn312749search9

核心课程版本可以只完整支持：

- `make_shared`
- 普通 `shared_ptr` copy/move/reset
- `weak_ptr`
- `lock`
- `expired`

对于 aliasing constructor：

```text
SUPPORTED_EXTENDED
```

若尚未实现，则必须输出 `unsupported_owner_aliasing`，不要错误合并。

### strong count 不建议作为全局 SMT 整数变量

更可靠的实现是从 live handles 和 live fields 计算：

\[
SC(c,t)=
\sum_{h}
I[alive(h,t)\land strong(h)\land owner(h)=c]
\]

这样不会出现“写字段忘记 count--”之类维护不一致。

对象存活定义：

\[
AliveObject(c,t)\iff SC(c,t)>0
\]

控制块本身可以在对象析构后继续存在，因为仍可能有 `weak_ptr`。对于项目的目标，只需要精确追踪“managed object 是否还活着”；不必模拟标准库内部 weak count 的实现细节。

### weak_ptr::expired 与 lock

标准草案定义 `expired()` 等价于 `use_count()==0`，而 `lock()` 返回空 `shared_ptr` 或获得共享所有权，并要求这一动作原子执行。citeturn656967search0

单线程核心模型可直接写：

\[
expired(w,t)\equiv SC(owner(w),t)=0
\]

\[
lock(w,t)=
\begin{cases}
empty & SC=0\\
new\_strong(owner(w)) & SC>0
\end{cases}
\]

最关键的课程测试应覆盖：

```cpp
if (!w.expired()) {
    owner.reset();
    auto p = w.lock();
    use(p);
}
```

这里即使 `expired()` 当时为 false，之后显式 `reset()` 已使 strong count 归零，所以 `lock()` 可以失败。

而：

```cpp
if (auto p = w.lock()) {
    owner.reset();
    use(p);
}
```

`p` 本身已经成为一个新的强所有者，故 `owner.reset()` 后 managed object 仍应存活到 `p` 离开作用域。`lock()` 的标准语义正是成功时构造一个共享所有权的 `shared_ptr`。citeturn656967search0turn312749search22

这两个用例应成为强制验收项，因为它们能直接证明工具不是“把 weak 边从图里删掉”这么简单。

### 预期回收点

现有工具在边界快照区分 externally-held、unknown-external 和 retained，这是一个很好的基础。fileciteturn0file0 新方案不要再自动把所有 retained SCC 都叫“leak”，而增加：

```cpp
struct ReclamationContract {
    ObjectSelector object;
    ProgramPoint deadline;
};
```

契约来源分三级：

**A 级：显式契约。**

```json
{
  "object": {"allocation": "foo.cpp:21"},
  "dead_after": {"function_exit": "build"}
}
```

**B 级：可证明的局部生命周期。**

对象没有返回、没有写入外部可达存储、没有传给 opaque call，并且所有根在边界被清除。

**C 级：启发式。**

字段名、设计模式或 `UseIndex` 的 `LikelyBorrow`。

只有 A/B 级可以形成 `CONFIRMED_RECLAMATION_VIOLATION`；C 级只能参与修复排序。

### 逃逸与 opaque call

现有 `opaque_escape` 已经把外部函数可能持有所有者归为 `possible / unknown-external`，这是正确的保守行为。fileciteturn0file0 新版继续沿用：

```text
passed shared_ptr by value to unknown external call
    => possible external strong root
```

如果能通过摘要证明函数只读或不保留，则消除该外部根；否则验证不能得到 UNSAT 安全结论。

## MaxSMT 修复综合、反事实执行与 CEGIS

### 多字段联合弱化的正确形式

候选变量应绑定到**字段声明**：

\[
w_f\in\{false,true\}
\]

而不是运行时某条边。这与当前 diagnostics 已经“删除该字段声明在 SCC 所有实例上的强边”保持一致。fileciteturn0file0

代价：

\[
Cost(W)=\sum_f c_fw_f
\]

其中 \(c_f\) 可以由：

- 字段声明修改；
- 需要插入的 `lock()` 数量；
- 参数类型改动；
- public API 改动；
- `UseIndex` 风险；

共同计算。

Z3 的 Optimization/MaxSMT 能够处理加权 soft constraints；官方语法 `assert-soft` 支持权重，而 Optimize 支持多个优化目标。citeturn312749search0turn312749search25

推荐 SMT-LIB 风格：

```smt2
(declare-const weaken_parent Bool)
(declare-const weaken_child Bool)
(declare-const weaken_observer Bool)

; hard restrictions
(assert (not weaken_child)) ; explicit MustOwn contract

; prefer not to modify fields
(assert-soft (not weaken_parent)   :weight 1 :id repair)
(assert-soft (not weaken_observer) :weight 2 :id repair)

(check-sat)
(get-model)
```

或者用显式整数目标：

\[
minimize\;
1\cdot w_{parent}
+2\cdot w_{observer}
+5\cdot w_{publicAPI}
\]

### 对“每个原始环至少切一条边”的技术审查

上一轮方案中的经典约束：

\[
\bigwedge_{C\in Cycles}
\bigvee_{f\in C}w_f
\]

在**路径不发生变化且修复只删除强边**时是合理的 hitting-set 约束。

但一旦真实转换是：

```cpp
shared_ptr<T> f
```

改成：

```cpp
weak_ptr<T> f
```

并把：

```cpp
f->run()
```

改成：

```cpp
if (auto p = f.lock())
    p->run();
```

程序控制流就可能改变。此时原始循环中的一条强边可能因为前面的 `lock()` 失败而根本不再被创建；反过来，修改后也可能进入新的路径并创建新的环。因此“切断原始所有可行环”并不是修复正确性的充分必要条件。

具体反例：

```cpp
a->peer = b;                    // edge e1
if (a->observer->enabled())     // observer is weakened
    b->peer = a;                // edge e2
```

修改 `observer` 后若 `lock()` 失败，`e2` 可能不再执行。程序已经不形成原始环，即使 `observer` 本身不是原环中的边。强制要求：

\[
w_{e1}\lor w_{e2}
\]

会错误排除这个方案。

因此建议：

**安全做法 A：** 原始 SCC/hitting-set 只用于生成初始候选和下界，不作为全局“修复正确性”的硬证明。

**安全做法 B：** 仅当可以证明某候选转换不会改变目标循环之前的控制流时，才使用 hard cycle-breaking constraint。

课程版最实用的是 A：

```text
1. 原始 SCC → 计算高价值候选字段集合
2. MaxSMT → 选择低代价字段组合
3. 对真实 transformed program 重新符号执行
4. 检查目标回收违规是否仍存在
```

因此最终修复判据不是“命中了所有原始环”，而是：

\[
\neg\exists X.\;RetentionViolation(P_W,X)
\]

### 反事实程序不应只在图上删边

`P_W` 必须经过语义转换：

```cpp
std::shared_ptr<T> parent;
```

→

```cpp
std::weak_ptr<T> parent;
```

并对访问点分类：

```cpp
parent = p
```

弱赋值，不产生 strong count。

```cpp
parent.reset()
```

弱句柄 reset。

```cpp
parent->foo()
```

必须转成一个显式 `lock` 临时强引用语义。

关键不是一定生成源码，而是内部 OIR 必须体现：

```text
tmp = LOCK_WEAK parent
BRANCH tmp != null
CALL tmp.foo
DROP tmp
```

这样修改才会改变路径条件和生命周期。

### 行为契约

工具不可能证明任意两个 C++ 程序行为完全等价，所以课程项目应限定可验证契约：

```cpp
enum ContractKind {
    MustReclaim,
    MustRemainAliveAt,
    MustReachEvent,
    MustPreserveReturn,
    MustPreserveAssert
};
```

一个非常重要的案例是：

```cpp
if (auto p = child->parent.lock()) {
    p->commit();
}
```

内存上“安全”不代表业务上安全。如果原程序保证 `commit()` 一定发生，而 weak 后它可能被跳过，则必须由：

```json
{"must_reach_event": "Parent::commit"}
```

将其拒绝。

验证公式：

\[
Bad(W,X)=
RetentionViolation(W,X)
\lor EarlyDeath(W,X)
\lor LostRequiredAccess(W,X)
\lor ContractMismatch(W,X)
\]

### CEGIS 的实际实现

Sketch/CEGIS 思想的核心是：综合器生成候选，验证器找反例，反例再约束下一轮综合；该思想来自有限程序综合/Sketch 工作，并广泛用于“生成—验证—反例细化”式综合。citeturn294748search7turn294748search2

课程版建议两层实现。

**MVP：组合阻塞。**

```python
while budget:
    W = optimize()
    if no W:
        return NO_REPAIR_IN_SEARCH_SPACE

    result = verify(P_W)

    if result == VERIFIED:
        return W

    if result == COUNTEREXAMPLE:
        add_clause(W != current_W)
        continue

    return UNVERIFIED
```

这保证有限字段组合不会重复，但反例利用率不高。

**完整版本：反例输入强化。**

若验证得到输入 \(X^*\)，加入：

\[
\neg Bad(W,X^*)
\]

于是以后生成的方案都必须通过这个反例。

完整伪代码：

```text
constraints := declared ownership restrictions
counterexamples := {}

repeat:
    W := Optimize(Cost, constraints)

    if UNSAT:
        return NO_REPAIR_IN_CURRENT_SPACE

    if UNKNOWN:
        return UNVERIFIED

    V := Verify(P, Transform(P,W))

    if V == COUNTEREXAMPLE(x):
        counterexamples += x
        constraints += NotBad(W, x)
        continue

    if V == VERIFIED_WITHIN_BOUNDS:
        return VERIFIED_REPAIR(W)

    return UNVERIFIED
```

“最优”也必须限定。只有当 Optimize 完成且当前搜索空间、字段集合和硬约束都固定时，才能报告：

```text
optimal_within_candidate_space=true
```

不能报告“全程序全局最优”。

## 实验体系与量化验收标准

### 实验方法必须先解决 oracle 独立性

现有实验有 47 个入口 × 3 个 \(k\)，并且入口级 oracle 与字段候选 oracle 分开，这是非常好的设计，应全部保留为 legacy regression。fileciteturn0file0

新版实验必须遵循以下原则：

- 检测 oracle 不能由新 SMT 分析器自己生成；
- 修复 oracle 不能只根据“工具建议是否看起来合理”判断；
- UNKNOWN 不能从分母中删除；
- 真实项目原版分析与人为缺陷注入必须分开报告；
- 不虚构开源项目真实缺陷。

动态运行只能验证某个具体输入的行为，不能证明“所有输入安全”。符号执行的价值正是在可控边界内系统探索输入并生成具体反例；KLEE 一类系统也把求解器模型转成可执行测试输入。citeturn656967search4turn656967search5

### 最小可交付实验矩阵

建议课程项目最低规模：

| 测试组 | 最小规模 | 理想规模 | Oracle |
|---|---:|---:|---|
| 原有回归 | 47 × 3k | 保持全部 | 现有 oracle |
| SMT 路径专项 | 36 | 60 | 人工公式 + 穷举 |
| 智能指针语义 | 24 | 40 | 实际 C++ 运行 |
| weak 时序专项 | 12 | 20 | 析构日志 + weak probe |
| 生命周期/回收 | 20 | 30 | 独立动态 oracle |
| 修复综合 | 30 | 60 | 所有组合穷举 |
| CEGIS 反例 | 10 | 20 | 已知错误候选 |
| 缺陷注入 | 12 | 20–30 | 运行时可复现 |
| 真实项目 | 2 | 2–3 | 原版/注入分离 |
| 性能生成集 | 30 | 60+ | 参数化生成 |

### SMT 专项矩阵

建议至少包含：

| 类别 | 最小 | 重点 |
|---|---:|---|
| 单变量范围 | 6 | 原 `narrow_range` 回归 |
| 多变量线性 | 6 | `x>y && y>=x` |
| 有符号/无符号 | 6 | promotion、comparison |
| 位运算 | 6 | mask、shift |
| 跨函数约束 | 6 | formal ↔ actual |
| UB/definedness | 6 | overflow、div0、shift |

其中 SMT 的价值不能只通过总 F1 说明，必须单独报告：

\[
FPReduction=
\frac{FP_{interval}-FP_{SMT}}
{FP_{interval}}
\]

但如果 `FP_interval=0`，该指标应标记 N/A，而不是除零或强行给百分比。

### 修复 oracle

候选字段数 \(m\le8\) 的合成用例直接枚举：

\[
2^m
\]

个 weak/shared 组合。对每个组合：

```text
transform
→ compile
→ run finite oracle inputs
→ dynamic lifetime checks
→ behavior contracts
```

于是可得到有限测试域内：

- 所有有效修复；
- 所有安全修复；
- 最低代价安全修复。

再检查 MaxSMT/CEGIS 是否返回同一最优代价。

这种 oracle 比“人工给一个推荐字段”强得多。

### 动态 oracle

每个核心用例同时记录：

```cpp
static int alive;
weak_ptr<T> probe;
vector<string> events;
```

并运行：

```text
alive count
probe.expired()
destructor event order
required call events
return value/assert
```

另外建议对 UB 测试启用 Clang UBSan，因为它能够运行时检查包括 signed integer overflow 在内的多类未定义行为。citeturn656967search2

### 受控版本对比

必须保持其他变量尽量不变：

| 版本 | 约束 | 修复 |
|---|---|---|
| B0 | 无路径条件 | 无 |
| B1 | 现有 interval | 现有 UseIndex |
| B2 | SMT | 现有 UseIndex |
| B3 | SMT | MaxSMT |
| B4 | SMT | MaxSMT + Counterfactual |
| B5 | SMT | MaxSMT + CEGIS |

最重要的三个消融结论分别是：

\[
B1 \rightarrow B2
\]

说明 SMT 对路径准确度的贡献。

\[
B2 \rightarrow B3
\]

说明联合优化是否降低修改代价。

\[
B3 \rightarrow B4/B5
\]

说明安全验证和反例反馈是否减少错误建议并提高可修复任务覆盖率。

### UNKNOWN 的统计方式

建议同时报告：

\[
Coverage=
\frac{SAT+UNSAT}{Total}
\]

\[
UnknownRate=
\frac{UNKNOWN+TIMEOUT+UNSUPPORTED}{Total}
\]

以及对所有 ground-truth 用例的：

\[
Precision,\ Recall,\ F1
\]

UNKNOWN 不算 TN，也不能直接从分母消失。

再单独报告：

```text
decided-only accuracy
```

但必须和 coverage 一起展示，否则一个只判断简单样例的工具可能显得异常准确。

### 拟定验收门槛

以下均是**项目目标，不是实测结果**：

| 指标 | 最低验收 | 理想目标 |
|---|---:|---:|
| 原有 47×3k 非预期回归 | 0 | 0 |
| 核心智能指针语义用例 | 100% | 100% |
| SMT 路径 Precision | ≥95% | ≥98% |
| SMT 路径 Recall | ≥90% | ≥98% |
| UNKNOWN rate | ≤10% | ≤5% |
| SAT witness 可重放 | 100% | 100% |
| 合法 rooted cycle 误报为 confirmed leak | 0 | 0 |
| 修复有效率（verified 子集） | 100% | 100% |
| 修复安全率（verified 子集） | 100% | 100% |
| 可修复任务覆盖率 | ≥75% | ≥90% |
| 小规模最优代价命中率 | ≥90% | 100% |
| 不安全反例可重放 | 100% | 100% |
| 真实项目接入 | 2 | 3 |
| 缺陷注入检测 Recall | ≥85% | ≥95% |

“verified 子集 100% 安全率”并不等价于“工具全局绝对安全”，它只是要求工具不要把已经有反例或不完整路径的候选错误标成 verified。

### 真实项目实验重新分层

现有 BehaviorTree.CPP 4.6.2 holdout 已经包含“上游弱父链接”和“强父链接变体”，并且三个 \(k\) 均能区分无环与双对象环；现有候选 `BT::Blackboard::parent_bb_` 因 opaque 调用和翻译单元外使用被判为 `Unknown`，这正适合作为新 SMT+contract 系统的保守性回归。fileciteturn0file0

真实项目实验必须拆成：

**原版分析**

```text
只报告实际发现内容
不默认存在缺陷
```

**缺陷注入**

```text
weak → shared
或人工构造 retained cycle
必须可编译、可运行、可重放
```

**修复恢复**

```text
工具是否重新建议与原设计一致或等价的安全弱化
```

spdlog 继续按照现有交接要求，把缩减协议用例和真实上游 runtime variant 分开，不把两者证据混为一谈。fileciteturn0file0

## 开发周期、接口与最终验收规范

### 现实课程周期

如果是单人或两人课程项目，建议按八周排期，而不是一次性完成全部扩展。

**第一阶段，基线冻结与 Z3 接入。**  
冻结现有 10 项 CTest、47×3k 实验、BehaviorTree.CPP 和 spdlog holdout。实现 `Expr`、`ConstraintSolver`、SMT-LIB dump，以及 bool/int32 基础表达式。Z3 的官方 API支持程序化求解和优化，因此不需要 shell 调用 `z3` 可执行文件。citeturn400363search15turn312749search36

验收：

```text
narrow_range SMT 结果与旧 interval 一致
多变量互斥用例从 false positive 变 UNSAT
```

**第二阶段，跨过程符号值与 definedness。**  
实现 formal-to-actual 映射、SSA、BitVec 类型、整数提升、signed overflow definedness。

验收：

```text
helper(x+1) 中守卫回传到 caller
signed overflow 用例不得用 modulo 语义证明路径可行
```

**第三阶段，控制块与 weak 时序。**  
引入 OwnerGroup、weak handle、`lock/expired`、临时强引用。

验收必须包括：

```text
expired → reset → lock fails
lock → reset → temporary owner survives
```

**第四阶段，回收契约与重新验证。**  
把 retained SCC 升级为带 reclamation contract 的 violation。

验收：

```text
rooted cycle != confirmed leak
unrooted cycle + explicit deadline => confirmed violation
opaque external => unverified
```

**第五阶段，MaxSMT。**  
实现字段级变量、硬约束、代价和多循环联合优化。Z3 官方 MaxSMT 支持加权 soft constraint，适合这里的“尽量不修改高代价字段”。citeturn312749search0turn312749search23

验收：

```text
≤8 candidate fields:
optimizer cost == exhaustive oracle cost
```

**第六阶段，反事实转换。**  
对 weak 字段访问生成 `LOCK_WEAK + BRANCH`，重新运行 CFG。

验收：

```text
最低代价但 early-death 的方案必须 REJECTED
```

**第七阶段，CEGIS 与真实项目。**  
先做 exact-combination blocking，再做反例输入约束。

验收：

```text
candidate #1 rejected
candidate #2 verified
iteration log 可重放
```

**第八阶段，实验与冻结。**  
跑全部对照、消融、真实项目和性能实验，不再改 oracle。

### CLI

建议在兼容现有参数基础上增加：

```bash
spcycle \
  -p build \
  --entry linked_calls \
  --constraint-engine smt \
  --context-depth 2 \
  --loop-bound 3 \
  --solver-timeout-ms 1000 \
  --format json \
  examples/cycles.cpp
```

修复模式：

```bash
spcycle \
  -p build \
  --entry case_name \
  --repair maxsmt-cegis \
  --contracts contracts.json \
  --repair-cost repair-cost.json \
  --dump-smt build/queries \
  --format json \
  case.cpp
```

验证已有方案：

```bash
spcycle \
  --verify-repair repair.json \
  --contracts contracts.json \
  case.cpp
```

### 报告 Schema

建议 JSON 顶层：

```json
{
  "entry": "foo",
  "analysis_status": "complete",
  "coverage": {
    "complete": true,
    "limitations": []
  },
  "diagnostics": [],
  "repairs": [],
  "statistics": {}
}
```

诊断：

```json
{
  "kind": "reclamation_violation",
  "confidence": "confirmed",
  "objects": [],
  "ownership_cycle": [],
  "reclamation_contract": {},
  "path_condition": "...",
  "solver_result": "sat",
  "witness": {},
  "trace": []
}
```

候选：

```json
{
  "fields": ["Child::parent"],
  "cost": 3,
  "optimal_within_candidate_space": true,
  "reclamation_check": "unsat",
  "lifetime_check": "unsat",
  "behavior_check": "unsat",
  "verification": "verified_within_bounds",
  "bounds": {
    "context_depth": 2,
    "loop_bound": 3
  }
}
```

失败候选：

```json
{
  "fields": ["Child::parent"],
  "verification": "rejected",
  "reason": "early_destruction",
  "counterexample": {
    "input": {"mode": 2},
    "trace": []
  }
}
```

### 强制验收项

项目只有全部通过下列强制项，才算达到“基于 SMT 的安全弱化建议”这一题目，而不是仅仅“接入了 Z3”。

- SMT 必须真正影响路径可行性判断，至少有旧区间分析无法消除而 SMT 能证明 UNSAT 的测试。
- 跨过程整数/布尔符号必须能够从 caller 映射到 callee 并回流约束。
- C++ 有符号溢出不能被当作普通 BitVec 环绕。
- `shared_ptr`/`weak_ptr` 必须区分 strong/weak 所有权，并正确处理 `lock()` 临时强引用。
- SAT 检测必须给出可重放 witness。
- UNKNOWN、timeout、unsupported 不能产生安全结论。
- MaxSMT 必须至少解决一个重叠循环的多字段联合选择。
- 小规模候选集合必须与穷举 oracle 对比最优代价。
- 修复不能只“删除图上的边”，必须重新分析 transformed program。
- 至少一个最低代价候选因提前析构或必要行为丢失被反事实验证拒绝。
- CEGIS 必须能够在首个候选失败后继续生成不同候选。
- 最终安全结论必须标注 `within bounds` 和完整的分析边界。
- 原有 47×3k 及真实项目基线必须作为 regression 保留。fileciteturn0file0

### 最终预期成果

一个符合课程项目范围且真正“可验收”的最终结果应该是：

```text
输入：
C++ 源码 + compilation database + entry + 可选 contracts

输出：
1. 可行的 ownership cycle / retention violation
2. SMT witness
3. 直接及间接 retained objects
4. 多字段 weak_ptr 候选
5. 最小代价候选
6. 反事实验证结果
7. 不安全候选 counterexample
8. VERIFIED_WITHIN_BOUNDS / UNVERIFIED
```

项目最有价值的论文结论不是“Z3 比区间分析更高级”，而应当围绕以下四个可实证问题展开：

\[
RQ_1:
\text{SMT 是否显著减少不可行路径造成的循环误报？}
\]

\[
RQ_2:
\text{生命周期/回收契约是否能区分结构环与实际滞留违规？}
\]

\[
RQ_3:
\text{MaxSMT 是否比逐字段启发式产生更低代价的联合修复？}
\]

\[
RQ_4:
\text{反事实验证与 CEGIS 是否能过滤不安全弱化，同时保持可修复任务覆盖率？}
\]

这样形成的项目同时具备软件分析课程所要求的 CFG/符号执行、SMT、跨过程分析、抽象堆、图算法、程序综合和实验评估，而且不需要把范围扩张到完整 C++ 验证器。Clang LibTooling、C++ 标准智能指针语义、Z3 Optimization/MaxSMT 和经典符号执行/CEGIS 文献都能为上述实现路线提供直接、可核验的技术依据。citeturn716585search0turn656967search0turn312749search28turn294748search7