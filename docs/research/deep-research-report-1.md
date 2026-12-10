# C++ `std::shared_ptr` / `std::weak_ptr`：引用计数、循环引用检测与自动弱化建议的研究现状及课程项目方案

## 执行摘要

`std::shared_ptr` 本质上是**基于控制块的共享所有权与引用计数资源管理机制**，而不是通常意义上的 tracing garbage collector。对象在最后一个强所有者消失时析构；控制块则通常要等到相关 `weak_ptr` 也消失后才能释放。`std::weak_ptr` 不增加强引用计数，其主要用途之一正是打破 `shared_ptr` 强引用环。标准库本身不会遍历对象图寻找不可达环，也不会自动判断环中“哪一条边应该弱化”。因此，把 `shared_ptr` 看作“C++ 垃圾回收器”会掩盖本项目最重要的研究问题：**引用计数只能判断局部计数是否归零，而垃圾回收通常判断对象是否从根集合可达。** citeturn823507search1turn823507search0turn571364search8

从已有研究看，已经存在三条相当成熟但尚未完全汇合的技术路线。第一条是传统的 ownership inference，例如 Heine 与 Lam 的 Clouseau，以流敏感、上下文敏感的所有权约束推断发现 C/C++ 泄漏与 double-delete；第二条是针对复杂 C++ 生命周期的抽象解释或 typestate，例如 ARC++；第三条则直接建模现代 C++ 智能指针，其中中科院软件所等团队的 **SPrinter（ASE 2019）** 与 **Spelton（ASE 2021）** 最接近你的题目。尤其值得注意的是，Spelton 已经明确实现了 `shared_ptr` **Circular Reference** checker：它维护智能指针对应的 owner set，构造 point-to graph，并在 `ASSIGN` 后检查是否形成环；论文还实现了一个 **Unique Shared** checker，用于寻找实际上并不需要共享所有权的 `shared_ptr`。citeturn533467search0turn715608view1turn259130view0turn259130view2

不过，**“发现环”与“安全地建议把某个 `shared_ptr` 改成 `weak_ptr`”之间还有明显研究空白**。Spelton 报告环，但没有解决一般性的“选哪一条边弱化”问题；SPrinter 更明确指出，由于难以准确求得实际生命周期，它不提供自动修复。真实程序中，一个语法或类型层面的 `shared_ptr` 环并不等价于运行时一定泄漏，而把错误的强边改弱，会改变对象生命周期，甚至让原本保证存活的对象提前析构。弱引用访问还必须通过 `lock()` 获取临时强引用，并处理失效情况，在多线程程序中尤其重要。citeturn618752view1turn571364search4turn259130view3

截至 **2026 年 11 月 22 日**，主流工业工具对此支持仍然碎片化。Clang Static Analyzer 已建模 `shared_ptr`、`unique_ptr`、`weak_ptr`，并有实验性的智能指针空解引用检查；当前 `MallocChecker` 源码也明确把 `shared_ptr` 和 `unique_ptr` 当作 owning smart pointer，而故意排除 `weak_ptr`。但官方 checker 列表中没有与 Spelton 等价的通用 `shared_ptr` 强引用环诊断。clang-tidy 有 `modernize-make-shared`、`bugprone-shared-ptr-array-mismatch` 等规则，但当前官方检查列表同样没有“检测循环并建议 `shared_ptr → weak_ptr`”规则。citeturn118891search0turn118891search2turn118891search9turn457959search9

CodeQL 的 C/C++ 库已经抽象了 pointer wrapper，明确涵盖 `std::shared_ptr`，并提供全程序数据流框架，因此它很适合作为**自己实现跨函数 ownership-graph 查询的研究平台**；但在当前官方 C/C++ built-in query 清单中检索不到 `shared_ptr`、`weak_ptr` 或 cycle 对应的内建诊断。PVS-Studio 当前存在诸如 V1006“同一裸指针初始化多个 `shared_ptr`”、V824“建议 `make_shared`”等规则，并支持 C/C++ 跨模块分析，但其公开规则列表中未找到专门的 shared-pointer cycle→weak-pointer 诊断。Cppcheck 能识别配置中的 smart pointer，并有 whole-program analysis，但项目自身明确将核心分析描述为 unsound flow-sensitive analysis；当前公开文档与源码中同样没有发现专用的 strong-cycle-to-weak 重构规则。citeturn118891search7turn496791search23turn216664view0turn216664view1turn216664view2turn898144search0turn496791search9turn898144search5turn496791search33

因此，如果把它作为“软件分析技术”课程项目，最有价值且控制得住规模的方向不是重新实现完整垃圾回收，而是：

1. **实现一个面向 `shared_ptr` 字段的静态强引用环检测器，并输出“候选 weak 边”而不是自动修改；**
2. **在环检测之上加入 ownership/lifetime 约束，对候选边排序并给出可解释的 `shared_ptr → weak_ptr` 建议；**
3. **做一个静态+动态混合方案，用运行时对象图/析构日志对静态候选进行验证，从而降低误报。**

其中第一项最适合一学期课程项目；第二项研究味最强；第三项最容易做出令人信服的实验结果。

## 方法与数据来源

本报告优先使用四类来源。一是 C++ 标准化材料、Cppreference 与 C++ Core Guidelines，用来界定 `shared_ptr`、`weak_ptr`、循环引用及所有权的语义；WG21 的早期 `shared_ptr` 提案已经明确把 weak pointer 的用途描述为 cycle breaking，而 Core Guidelines 的 R.24 仍明确要求用 `std::weak_ptr` 打破 `shared_ptr` 环。citeturn571364search12turn571364search26

二是论文原文和作者发布的论文/原型，包括 Heine–Lam 的 ownership inference、ARC++、SPrinter 与 Spelton。SPrinter 的源码链接在论文中公开，Spelton 的作者页面也同时列出了论文、工具与源代码，因此二者都是课程项目非常合适的复现基线。citeturn533467search8turn403481search0turn403481search8

三是 LLVM、GitHub CodeQL、PVS-Studio、Cppcheck 的**当前官方文档与当前源码**；这部分是为了避免把 2019 或 2021 论文中对当时工具能力的描述直接当成 2026 年的事实。Clang Static Analyzer 现在是 path-sensitive、inter-procedural symbolic execution analyzer，并已有 CTU 模式；PVS-Studio 从 7.14 起支持 C/C++ intermodular analysis；Cppcheck 也有 whole-program analysis。citeturn496791search1turn496791search0turn496791search4turn496791search37

四是 reference-counting GC 的经典工作，用于区分“C++ 智能指针循环”与“一般循环垃圾收集”。Bacon–Rajan 等工作证明，引用计数系统可以另外加入 cycle collector，通过局部 candidate discovery、trial deletion 等方式回收循环垃圾；后续 concurrent cycle collector 甚至可与 mutator 并发运行。但这类系统依赖 GC/runtime 能看到并维护对象图，与标准 `std::shared_ptr` 的“库类型、无全局 tracing runtime”模型并不等价。citeturn422686search0turn422686search1turn422686search5

需要特别说明：下面工具表中写为“未发现专用规则”，意思是**截至本次调查在当前官方规则列表、文档与公开实现中没有找到该功能**，而不是声称某个商业工具的所有内部能力绝对不存在。用户要求的某些属性如果论文或官方文档没有明确说明，则统一标为“未指定”。

## 引用计数、循环引用与垃圾回收的边界

### `shared_ptr` 和 `weak_ptr` 实际维护什么

典型的 `shared_ptr` 实现包含一个 stored pointer 和一个指向 control block 的指针；控制块保存被管理对象或其地址、deleter、allocator、强拥有者数量以及 weak references 相关计数。最后一个强拥有者消失时，被管理对象析构；只有控制块不再需要被 `weak_ptr` 引用后，控制块本身才释放。不同 `shared_ptr` 对象可以共享同一控制块，也可以通过 aliasing constructor 让“存储指针”和“实际拥有对象”不是同一个地址。citeturn823507search1

这带来一个对本项目很重要的分析单位：**不能只分析裸地址相等关系，最好分析 ownership identity/control-block identity。** 否则 aliasing `shared_ptr`、`enable_shared_from_this` 或从同一控制块派生出的不同 stored pointer 都可能把一个简单的“pointer graph”变成错误近似。Cppreference 对 aliasing 情形有明确说明，而 `weak_ptr` 也需要保存足够的信息，以便重新构造同一 ownership group 下的 `shared_ptr`。citeturn823507search0turn823507search1

假设对象 `A` 强拥有 `B`，`B` 又强拥有 `A`：

```cpp
struct B;

struct A {
    std::shared_ptr<B> b;
};

struct B {
    std::shared_ptr<A> a;
};
```

当外部根引用全部消失后，`A` 与 `B` 的强计数仍至少为 1，因此两者都不会触发最后一个强拥有者消失的条件。把其中一条**本来只表示观察/回指关系**的边改成 `weak_ptr`：

```cpp
struct B {
    std::weak_ptr<A> a;
};
```

即可让强所有权图变成无环；但之后访问 `a` 时必须先通过 `lock()` 获取临时 `shared_ptr`，且必须允许它已经 expired。citeturn823507search0turn571364search20

### 为什么这不是一般 GC

更准确的区分如下。

| 维度 | `shared_ptr` 引用计数 | tracing GC | 引用计数 + cycle collector |
|---|---|---|---|
| 回收判据 | 强计数归零 | 从 roots 不可达 | 引用计数 + 对候选环执行额外可达/试删分析 |
| 普通对象释放时机 | 通常确定性 | 由 collector 调度 | 普通零计数对象通常确定性；环另行处理 |
| 能否天然处理强环 | 否 | 是 | 是 |
| 是否要求全局/运行时对象图 | 标准 `shared_ptr` 不要求 | 通常要求 | 至少要求 collector 可观察候选对象及引用 |
| `weak_ptr` 的作用 | 程序员显式取消 ownership edge | weak reference 通常由 GC 特殊处理 | 可辅助，但算法自身可收环 |

标准化安全文档明确指出，`std::shared_ptr` 等引用计数机制**不会检测导致泄漏的环**，并建议用动态分析发现环、用 `weak_ptr` 打破环。经典 GC 研究则把“无法处理循环”视为简单引用计数最重要的局限之一，并通过额外 cycle collection 算法解决。citeturn457959search10turn422686search1

还要区分**对象析构**与**分配块真正归还 allocator**。使用 `make_shared` 时，对象与 control block 常在一个 allocation 中；强计数归零后对象可以析构，但如果仍有 `weak_ptr`，包含对象存储的合并 allocation 可能继续存在，直到控制块也可销毁。PVS-Studio 的 V824 文档专门提醒了这一空间保留效应。citeturn823507search1turn898144search6

这意味着你的项目中最好区分三个标签：

`logical lifetime ended` → 对象析构已经发生；

`strong-cycle leak` → 对象因为强环根本没有析构；

`control-block retention` → 对象已析构，但 `weak_ptr` 仍使控制块/合并 allocation 保留。

后两者不能混成同一种“GC 不成功”。

## 学术界已有成果与剩余空间

### 代表性方法对比

| 工作 | 年份 | 目标与分析类型 | 精确度 / soundness | 可扩展性 | 模板/多线程/custom deleter | 跨模块 | 与本题关系 |
|---|---:|---|---|---|---|---|---|
| Heine & Lam, Clouseau | 2003 | 静态、flow-sensitive + context-sensitive ownership inference | 对论文定义的 C/C++ 子集声称 sound | 50K C++ LOC 约 9 分钟；后续工作扩到百万 LOC | 现代 C++ smart pointer：不适用；其他项未指定 | interprocedural；跨库能力未指定 | 奠定“根据程序行为推断 owning / non-owning”的基础 citeturn533467search0turn533467search8 |
| Heine & Lam polymorphic-container analysis | 2006 | ownership constraints + polymorphic containers | 论文声称 sound | 评估约百万 LOC | C++11 smart pointer 尚不存在 | 可处理大型应用；具体现代 CTU 未指定 | 说明 ownership inference 可扩展到容器 citeturn533467search1 |
| Bacon–Rajan cycle collection | 2001 | 动态 reference-counting GC cycle collector | 有算法正确性证明 | localized/concurrent | 与 C++ 模板/deleter 无关 | runtime 全局系统 | 告诉我们“检测环”并非理论难题，难点在于 std::shared_ptr 缺少 collector runtime citeturn533467search4turn422686search0 |
| ARC++ | 2014 | 静态 abstract interpretation + typestate + lifetime dependency；flow/context-sensitive、path-insensitive | 未声称整体 sound | 20 个项目、>2M LOC，报告 23 bugs + 124 bad practices | 论文当时主要覆盖旧式 smart pointer；C++11 `unique_ptr` 等列为未来工作 | interprocedural；跨库未指定 | 适合借鉴生命周期依赖表示 citeturn715608view1 |
| SMARTOR | 2013 | AST/IDE 重构，裸指针 → 合适 smart pointer | 未指定 | Eclipse CDT 插件 | Boost + 标准 smart pointers；其他未指定 | 未指定 | 已做“指针角色→智能指针类型”的自动重构，但目标不是 strong→weak citeturn909389search0 |
| SPrinter | 2019 | clang-tidy AST matcher，10 种 smart-pointer misuse | pattern-based，非 sound | 8 个 OSS 项目；521 报告、4 FP | `weak_ptr::lock()` misuse 有规则；多线程只作为失效场景说明；custom deleter 未指定 | 基本 AST/TU 级 | 最重要的“轻量课程项目”基线；**明确不提供 fix suggestion** citeturn737133view0turn618752view1 |
| Spelton | 2021 | CSA 上的 path-sensitive symbolic execution + smart-pointer/memory typestate | 非 sound；论文报告 FP/FN 来源 | 9 OSS 项目，648 报告中 442 TP；资源成本较高 | 模型含 weak pointer；custom deleter 未建模并导致 FP；线程语义未完整建模 | 使用 CSA CTU，但 CTU 失败可导致 FP | **直接检测 Circular Reference；最接近本题** citeturn737133view1turn618752view0 |

### Spelton 对你的课题尤其关键

Spelton 把程序状态定义为内存块、智能指针以及 owner-set 的组合，并对智能指针构造、赋值、移动、清除、weak `LOCK` 等行为定义 meta-operations。它的循环引用 checker 在每次 `ASSIGN` 后，从 owner set 构造 point-to graph；如果从新赋值的 memory block 可以形成一个由 owning smart pointer 构成的环，就报告 Circular Reference。citeturn259130view3

这已经回答了你最初问题的一半：**静态检测 `shared_ptr` 循环是已有工作，不宜把“能不能检测环”本身当作主要创新点。** 更好的创新点是把：

> “这里形成了 strong cycle”

提升为：

> “这里形成了 potentially leaking strong SCC；在满足哪些生命周期条件时，字段 `X::parent` 是最佳 weak-edge candidate；修改后需要哪些 `lock()` 与空值处理；置信度是多少。”

Spelton 的实验非常能说明为什么这一步并不容易。其 Circular Reference 在九个项目上只有 7 个报告，3 个被判为真；同时 208 个总 false positives 中，大量来自未解析函数、第三方库、virtual call、CTU import 失败和全局隐含约束。Unique Shared 检查还出现 78 个被作者保守计为 false-positive 的报告，原因是**某一条路径上看似只有唯一所有者，并不意味着所有路径都不共享所有权**。此外，custom deleter 也确实造成了错误判断。citeturn618752view0

因此，“自动弱化”不能只依靠 SCC 或 DFS。SCC 解决的是**结构问题**，ownership inference 和 lifetime analysis 才解决**语义问题**。

## 工业工具的实际能力与限制

截至本次调查，主流工具的情况可归纳如下。

| 工具 | 分析类型 | smart pointer 支持 | 循环引用检测 | 自动建议 `shared_ptr→weak_ptr` | soundness | 跨模块/跨库 | 工程难度 | 关键限制 |
|---|---|---|---|---|---|---|---|---|
| **Clang Static Analyzer** | path-sensitive、interprocedural symbolic execution citeturn496791search1 | `SmartPtrModeling` 识别 `shared_ptr/unique_ptr/weak_ptr`；experimental checker 能检查 null smart pointer deref citeturn118891search0turn118891search1 | 官方 checker 中未发现通用 strong-cycle checker | 未发现 | 不保证 sound | 支持 CTU，但默认 TU 边界，CTU 需额外设置；官方也说明手工 CTU 不易扩展 citeturn496791search0 | 中—高 | 路径爆炸、未知调用、CTU、复杂 STL 模型 |
| **clang-tidy** | AST matcher / 局部静态规则为主 | `modernize-make-shared`、`bugprone-shared-ptr-array-mismatch` 等 citeturn118891search9turn457959search9 | 当前规则表未发现专门规则 | 未发现 | 一般为 heuristic/pattern，不以 sound 为目标 | 通常 TU/compile database 范围 | **低—中，最适合课程 MVP** | 纯 AST 很难判断实际 object lifetime |
| **CodeQL** | relational program representation + local/global dataflow | PointerWrapper 模型明确支持 `std::shared_ptr`；可自定义全程序数据流 citeturn823507search7turn496791search23 | 当前 built-in C/C++ 查询中未找到 `shared_ptr`/`weak_ptr`/cycle 规则 citeturn216664view0turn216664view1turn216664view2 | 未发现 built-in | 查询决定；通常不追求 formal soundness | 数据库可覆盖整个构建；缺失 definition 时数据流精度会下降 citeturn496791search8turn496791search20 | 中 | C++ library/alias/ownership 建模需要自定义 QL |
| **PVS-Studio** | 静态，含 data-flow / interprocedural / intermodular | V1006 检测同一 raw pointer 初始化多个 `shared_ptr`；V824 建议 `make_shared` citeturn898144search1turn898144search6 | 当前公开 rule list 未发现专门 strong-cycle warning | 未发现 | 未指定 | C/C++ intermodular 自 7.14 支持 citeturn496791search4turn496791search9 | 使用低；扩展规则不开放 | 商业实现，难作为课程研究平台 |
| **Cppcheck** | flow-sensitive 静态分析 | 可通过 library config 标注 smart pointer；源码中有 smart-pointer-aware memory checks citeturn457959search5turn898144search42 | 当前文档/源码检索未发现专门 cycle checker | 未发现 | 官方直接称其 analysis 为 **unsound flow sensitive** citeturn496791search33 | 有 whole-program analysis；并行运行需 build dir 等限制 citeturn496791search37 | 中 | 目标偏低误报，不适合做 formal ownership proof |
| **SPrinter（研究原型）** | clang-tidy AST | 针对 smart pointer 的 10 类 misuse | 无一般 strong-cycle checker | 明确不提供 fix | unsound/pattern-based | 弱 | 低 | 作者明确称无法准确计算真实生命周期，因此不自动修复 citeturn618752view1 |
| **Spelton（研究原型）** | CSA path-sensitive symbolic execution | 显式模型 `unique/shared/weak` | **有** | 不直接输出 `shared→weak` fix | 非 sound | 使用 CTU | 高 | unknown callee、CTU、implicit constraint、custom deleter 均带来 FP/FN citeturn618752view0 |

一个值得注意的 2026 年变化是：Clang 当前 `MallocChecker.cpp` 已经明确增加“owning smart pointer field”的处理逻辑，并把 `unique_ptr`、`shared_ptr` 列入 allowlist，同时注释说明 `weak_ptr` 因“不拥有 pointee”而被故意排除。这表明 LLVM 主线正在进一步显式化 owner/non-owner 语义，但这仍不等于已经有循环 ownership graph checker。citeturn118891search2

Clang 最新 Lifetime Safety Analysis 也提供了另一个值得借鉴的方向：把类型区分为 owner 与 pointer/view，并利用 `[[gsl::Owner]]`、`[[gsl::Pointer]]`、`lifetimebound`、`noescape` 等注解提高跨调用生命周期分析精度；文档同时明确指出，具有混合 ownership semantics 或多个不同 lifetime view 的复杂类型目前仍难以表达。citeturn715608view2

这与本题高度相关：**自动弱化其实不是简单的 smart-pointer API lint，而是一种 ownership-contract inference。**

## 自动把 `shared_ptr` 改为 `weak_ptr` 的可行性、安全性与误报来源

### 应把问题形式化为“强所有权图上的受约束边选择”

建议把每个可能的运行时对象抽象成 allocation site / abstract object，把持有它的类字段或变量抽象成引用边：

\[
G=(V,E_s,E_w,E_b)
\]

其中 `E_s` 是 owning `shared_ptr` 边，`E_w` 是 `weak_ptr` 边，`E_b` 是 raw/reference/observer borrow 边。

第一阶段只在 `E_s` 上求 SCC。任何大小大于 1 的 SCC，或具有 self-loop 的节点，都构成**potential strong cycle**。这个步骤很便宜，也容易解释；Spelton 的 circular-reference checker 本质上就是在其 owner relation 上进行类似结构检查。citeturn259130view0

但 SCC 只说明：

> 这里存在一组强引用边，可以在某些运行时对象关系下形成闭环。

它不说明：

> 这些对象未来一定失去所有外部强引用，也不说明哪条强边实际上只是 observer。

因此第二阶段必须给每条边计算 ownership evidence。例如：

- 构造时是否由父对象创建子对象；
- 是否存在独立 factory/root 持有目标；
- 字段是否只被用于回调/导航到 parent；
- 是否从不把该字段复制给其他长期 owner；
- 它是否是“child→parent”“listener→subject”“cache→entry”这种典型 observer/back-edge；
- 目标对象是否可能在源对象之前析构；
- 将其弱化后所有 dereference 是否都能安全变为 `lock()`；
- 是否存在 API 明确要求从该字段产生长期 shared ownership。

只有后一层证据足够强时，工具才应该输出：

`high confidence: consider std::weak_ptr<T>`。

否则最多报告：

`potential shared_ptr cycle; ownership intent ambiguous`。

### 为什么无法轻易做到 sound

如果“sound”定义为：

> 工具建议的每一次 `shared_ptr → weak_ptr` 转换都绝不会改变任何合法执行的可观察语义，

那么对通用 C++ 来说，这个目标在工程上极难达到。原因并不是寻找图环困难，而是“某条边是否必须延长生命周期”依赖别名、虚调用、模板实例化、跨模块行为、回调、容器、异常路径甚至并发调度。Spelton 的真实误报数据已经显示，未知函数、全局隐含不变量和 CTU 失败就足以明显降低精度。citeturn618752view0

特别是多线程环境下，不能写成：

```cpp
if (!p.expired())
    p.lock()->foo();
```

然后假定检查与访问之间目标仍存在。推荐的语义是一次 `lock()` 得到临时 `shared_ptr`，再测试结果；标准弱指针接口正是为原子获取临时 ownership 而设计。`weak_ptr` 还从 C++20 起有 `atomic<weak_ptr>` 特化，说明弱引用本身同样需要考虑并发访问语义。citeturn823507search0turn571364search13

custom deleter 也会破坏简单的 ownership 推断。一个 `shared_ptr` 可以持有非普通 `delete` 语义的资源甚至非 heap 对象；Spelton 因没有建模 user-customized deleter，真实实验中已经出现 bad-assignment false positives。citeturn823507search1turn618752view0

aliasing constructor 则进一步意味着：

```cpp
std::shared_ptr<Member> p(owner, &owner->member);
```

`p.get()` 指向 `Member`，但 ownership 实际保持的是另一个 managed object。因此只基于 AST 类型 `shared_ptr<Member>` 构建对象级图可能生成错误 ownership edges。citeturn823507search1

### 建议采用三级置信度，而不是“一键改写”

更合理的课程项目产品形态是：

| 等级 | 证据 | 工具行为 |
|---|---|---|
| **确定环** | 同一函数或局部对象构造可直接证明 self-cycle / mutual strong assignment | 报告 cycle；给出候选 weak edge |
| **高置信候选** | strong SCC + 字段表现为 back-reference/observer + 无明显 lifetime-extending use | 建议 `shared_ptr→weak_ptr`，生成 preview patch，但默认不应用 |
| **低置信候选** | SCC 存在但 ownership intent、跨库或动态分派不清楚 | 只报告，不给自动修复 |

这种设计比追求“100% 自动 refactor”更符合现有研究证据。SPrinter 当年因为真实 lifecycle 难以求取而拒绝自动 fix；Spelton 后来用更重的 symbolic execution 改善精度，却仍因 CTU、custom deleter、路径关系产生大量不确定性。citeturn618752view1turn618752view0

推荐的 MVP 分析工作流可以这样设计：

```mermaid
flowchart TD
    A[C++ source + compile_commands.json] --> B[Clang AST / CodeQL DB]
    B --> C[识别 shared_ptr / weak_ptr / raw observer]
    C --> D[构建抽象 ownership graph]
    D --> E[对 strong edges 求 SCC]
    E --> F{存在 strong SCC?}
    F -- 否 --> G[无循环诊断]
    F -- 是 --> H[边级 ownership 特征提取]
    H --> I[back-edge / observer / escape / copy / return / container / call 特征]
    I --> J[候选 weak edge 排序]
    J --> K{置信度}
    K -- 高 --> L[建议 shared_ptr → weak_ptr\n同时建议 lock/check 修改]
    K -- 中 --> M[报告 potential cycle\n不给自动修改]
    K -- 低 --> N[抑制或标为 uncertain]
    L --> O[编译 + 单测 + Sanitizer/析构验证]
```

评估时不要只计算“检测到多少环”，而应把**检测**和**重构建议**分成两个任务：

```mermaid
flowchart LR
    A[人工构造基准] --> D[Analyzer]
    B[真实 OSS 项目] --> D
    C[Git 历史中的 cycle/weak_ptr 修复提交] --> D
    D --> E[Cycle reports]
    D --> F[Weak-edge recommendations]
    E --> G[人工标注 TP/FP/FN]
    F --> H[应用候选 patch]
    H --> I[重新编译]
    I --> J[单元测试]
    J --> K[ASan/LSan + destructor trace]
    K --> L[Precision / Recall\nPatch correctness\nRuntime overhead]
```

核心评估指标应至少包括：

**Cycle Precision** = 真循环报告 / 所有循环报告；

**Cycle Recall** = 检出的已知循环 / 全部已知循环；

**Weak-edge Precision** = 人工认为语义上可弱化的建议 / 所有弱化建议；

**Patch Compile Rate** = 修改后可编译 patch / 所有 patch；

**Behavior Preservation Rate** = 通过原始测试与新增生命周期测试的 patch / 可编译 patch；

**Leak Elimination Rate** = 原有 cyclic leak 中被修复的比例；

以及分析时间、峰值内存、每 KLOC 报告数。

“误报率”最好不要只用 `FP/(TP+FP)` 一个数字，因为一个“环存在但建议错边”的报告应记为：

cycle detection = TP；

weak-edge recommendation = FP。

这能显著提高论文式实验的可信度。

## 课程项目切入点、MVP 与里程碑

### 题目 A：基于 Clang 的 `shared_ptr` 强引用环检测与候选 weak-edge 推荐器

**推荐程度：最高。**

它最适合“软件分析技术”课程，因为既有明确的 program-analysis 核心，又可以在一个学期内做完。Spelton 已证明 owner graph + cycle detection 可行，但它采用了较重的 CSA symbolic execution；你的创新可以是**更轻量的 field-level ownership graph + 可解释 weak-edge ranking**。Spelton 的公开算法与数据可以作为最直接 baseline。citeturn259130view0turn618752view0

MVP 只支持：

```cpp
struct A { std::shared_ptr<B> b; };
struct B { std::shared_ptr<A> a; };
```

以及 self-cycle：

```cpp
struct T { std::shared_ptr<T> self; };
```

用 Clang LibTooling/clang-tidy 获取 `FieldDecl`、赋值表达式、构造函数和 member access。将“类型+字段”作为节点/边，先做 class-level graph；对 strong edges 用 Tarjan/Kosaraju 求 SCC。候选 weak edge 的第一版启发式可以非常简单：**优先弱化名称或结构上表现为 `parent`、`owner`、`observer`、`back`、`source` 的反向边；但命名只作为 ranking feature，绝不能作为正确性证明。**

数据集三部分组成。第一部分自己生成约 50–100 个微型 testcase，维度覆盖 2/3/4 节点环、self-cycle、vector 中的 shared pointer、继承、template、lambda capture、`enable_shared_from_this`、aliasing、custom deleter。第二部分直接复现 Spelton 的 open-source corpus：Aquila、Aria2、Celero、Evpp、OSRM、Restbed、spdlog、MySQL、LLVM；论文已经提供这些项目上的 cycle/unique-shared 对照数据。citeturn618752view0 第三部分通过 GitHub commit search 收集包含 `weak_ptr`、`circular reference`、`reference cycle`、`memory leak` 等关键词的真实修复提交，手工确认 20–50 个即可。

一个 14–16 周学期可以安排为：

| 周次 | 里程碑 |
|---|---|
| 1–2 | 阅读 `shared_ptr`、SPrinter、Spelton、Clang AST/LibTooling；建立 micro benchmark |
| 3–4 | 实现 smart-pointer AST 识别与 compile database 驱动 |
| 5–6 | 构建 field-level strong ownership graph |
| 7 | Tarjan SCC + cycle explanation path |
| 8–9 | 支持 assignment、constructor、container/basic template |
| 10 | 加 weak-edge candidate ranking |
| 11–12 | 收集/标注真实项目数据 |
| 13 | 与 clang-tidy/Cppcheck/CSA 运行结果比较 |
| 14 | Precision/Recall/性能实验 |
| 15–16 | 报告、demo、artifact 整理 |

预期成果是一个 clang-tidy 风格 checker、约百个 testcase、20–50 个真实修复 ground truth，以及一份实验报告。作为课程项目，这已经足够完整。

### 题目 B：面向安全重构的 `shared_ptr → weak_ptr` ownership inference

**推荐程度：研究价值最高，但难度明显高于 A。**

这个题目不要重新做“环检测”，而是把输入设为：

> 已知存在一个 strong SCC，应该弱化哪一条边？

它可以把 Heine–Lam 的 ownership inference 思路、Clang Lifetime Safety 的 owner/view 概念和 Spelton 的 owner set 结合起来。Heine–Lam 的核心思想是对 pointer variables 建立 ownership-transfer constraints，而不是精确追踪每个对象的引用计数；这恰好适合作为边分类的理论背景。citeturn533467search8turn715608view2

建议给每条 strong edge 提取以下静态特征：

`constructed-from-this`、`assigned-once`、`escapes`、`returned`、`copied-to-container`、`passed-by-value shared_ptr`、`used-only-for-deref`、`used-to-create-owner`、`child-to-parent`、`cross-module unknown`、`custom-deleter`、`aliasing-constructor`。

然后建立一个非常保守的 lattice：

```text
MustOwn
  ↑
MayOwn
  ↑
Unknown
  ↓
LikelyBorrow
```

只有 `LikelyBorrow` 边进入 weak candidate；`MustOwn` 永不推荐。第一版完全可以使用手工规则，不必上机器学习。

如果要进一步创新，可以把 strong SCC 中选 weak edge 表达为**带语义约束的 feedback-edge selection**：所有 potential cycle 必须至少断一条 strong edge，但 `MustOwn` 不允许断；在其余边中最小化一个 risk score。

这个题目的真正评估对象不是 cycle recall，而是：

`Top-1 weak-edge accuracy`、`Top-k accuracy`、`unsafe recommendation rate`、`suppressed true fix rate`。

“unsafe recommendation rate”应作为第一优先级指标：宁可漏掉 50% 的可弱化边，也不应该大量产生改变生命周期的错误自动修复。

建议 16 周安排是：前 4 周完成 A 项目的轻量 cycle detector；第 5–7 周实现 escape/copy/return/use 特征；第 8–10 周完成 ownership lattice 和 ranking；第 11–12 周收集真实 `shared_ptr→weak_ptr` 修复提交；第 13–14 周消融实验；第 15–16 周报告与答辩。

预期成果可以达到一篇课程“小论文”的结构：**问题定义—ownership abstraction—edge-ranking algorithm—real-world evaluation—threats to validity**。

### 题目 C：静态候选 + 动态生命周期验证的混合式循环引用分析

**推荐程度：最容易展示“静态分析为什么需要动态证据”。**

静态阶段可以直接使用题目 A 的 SCC checker。动态阶段不需要写真正 GC，可以对测试程序加入 instrumentation：记录对象构造、析构、`shared_ptr` ownership change，以及程序定义的“外部 root 已释放”事件。程序结束后仍存在而且位于静态 strong SCC 中的对象，即可作为“实际实现的 cyclic retention”证据。

这正好利用了标准安全建议中“动态分析工具可用于发现循环”的思路，同时借鉴 reference-counting cycle collection 的“对象图 + external reference”概念。citeturn457959search10turn533467search9

MVP 可限制为单线程并禁止 custom deleter；第二阶段再加入线程和 weak locking。运行时信息可以来自：

- 自定义 `Tracked<T>` / factory instrumentation；
- destructor counters；
- LeakSanitizer 最终泄漏结果；
- 必要时对 `shared_ptr` construction/copy/reset 做 AST instrumentation。

其核心研究问题变成：

> 静态 SCC 产生多少 potential cycle，其中多少会在测试 workload 中真正成为 unreachable-but-retained cycle？

动态结果不能证明“没观察到就绝对不会发生”，因此混合工具应把动态信息用于**提升 confidence，而不是证明安全性**。

评价可比较：

`Static-only Precision` 与 `Static+Dynamic Precision`；

以及动态验证对 recall 的影响。

16 周计划可以是：1–4 周静态 detector，5–6 周 instrumentation，7–8 周对象生命周期日志与 graph reconstruction，9–10 周 leak classification，11–13 周 OSS benchmark，14 周静态/混合对照实验，15–16 周整理报告和 demo。

### 最推荐的课程项目题目

如果只选一个，我建议最终题目定为：

**《基于所有权图分析的 C++ `std::shared_ptr` 循环引用检测与 `std::weak_ptr` 重构建议》**

范围明确限定为：

> 检测 strong-ownership SCC；利用 escape/use/lifetime 特征识别 likely-observer edge；给出分级置信度的 weak-pointer 建议；默认不自动提交修改。

这样能够清楚区分**已有成果**与**你的创新空间**：

已有成果是引用计数语义、cycle detection、smart-pointer typestate、ownership inference 和各类 misuse checker；citeturn533467search0turn259130view0

你的创新则是**从“发现引用环”进一步走到“哪条边语义上应是非 owning，并以多高置信度建议弱化”，同时系统评估该建议是否安全**。

这比单纯实现一个 DFS 查环更符合“软件分析技术”课程的深度，也比试图实现一个完整 C++ garbage collector 更适合学期级项目。

## 参考文献与可读原始资料

以下资料按建议阅读顺序排列；引用本身可直接进入原始文档。

1. **C++ Core Guidelines，R.21 / R.24：共享所有权与 `weak_ptr` 打破环。** 当前 Guidelines 明确指出 cyclic `shared_ptr` 的 use count 不会归零，并要求使用 `weak_ptr` 破环。citeturn571364search18turn571364search26

2. **Cppreference：`std::shared_ptr` / `std::weak_ptr`。** 最适合先建立 control block、strong/weak count、aliasing、线程安全与 `lock()` 的准确语义。citeturn823507search1turn823507search0

3. **WG21 N1450，A Proposal to Add General Purpose Smart Pointers，2003。** 早期标准化提案已把 weak pointer 明确列为 breaking cycles 和 observer use cases。citeturn571364search12

4. **WG21 N2232，Improving `shared_ptr` for C++0x，2007。** 很有研究价值：曾讨论为 `shared_ptr` 增加 cycle collection，并给出跟踪 collectible object 和 reachability 的思路。citeturn571364search14

5. **David L. Heine, Monica S. Lam, “A Practical Flow-Sensitive and Context-Sensitive C and C++ Memory Leak Detector,” PLDI 2003。** ownership inference 的经典论文，并实现 Clouseau。citeturn533467search0turn533467search8

6. **Heine & Lam, “Static Detection of Leaks in Polymorphic Containers,” ICSE 2006。** 将 ownership analysis 扩展到复杂容器和百万行代码。citeturn533467search1

7. **Xiao et al., “ARC++: Effective Typestate and Lifetime Dependency Analysis,” ISSTA 2014。** 适合学习 C++ lifetime abstraction、typestate 与 smart-pointer-aware program representation。citeturn715608view1turn874390view0

8. **Ma et al., “SPrinter: A Static Checker for Finding Smart Pointer Errors in C++ Programs,” ASE 2019。** clang-tidy AST-matcher 路线，10 类智能指针 misuse；论文明确说明因真实生命周期难以求取而不自动生成 fix。citeturn737133view0turn618752view1

9. **Ma et al., “Detecting Memory-Related Bugs by Tracking Heap Memory Management of C++ Smart Pointers,” ASE 2021。** 本题最重要论文；提出 Spelton，显式包含 Circular Reference 与 Unique Shared checker，并公开了大量真实项目实验与误报原因。citeturn737133view1turn259130view2turn618752view0

10. **SMARTOR — Dress Naked C++ Pointers to Smart Pointers，2013。** 研究 raw pointer role，并以 Eclipse CDT 插件方式建议/执行 smart-pointer migration，是研究“自动智能指针重构”的直接先例。citeturn909389search0

11. **Bacon & Rajan, “Concurrent Cycle Collection in Reference Counted Systems,” ECOOP 2001。** 理解一般 reference counting 中的 cyclic garbage collection。citeturn422686search0

12. **Paz et al., “An Efficient On-the-Fly Cycle Collection,” 2005/2007。** 展示如何在 reference-counted runtime 中进一步改进并发 cycle collection；适合在报告中解释“为什么 GC runtime 能做、而标准 `shared_ptr` 本身没有做”。citeturn422686search1turn422686search2

13. **Clang Static Analyzer 官方文档与 SmartPtrModeling 源码。** CSA 当前采用 path-sensitive interprocedural symbolic execution，并支持 CTU；SmartPtr 模型当前识别标准三种智能指针。citeturn496791search1turn496791search0turn118891search1

14. **Clang Lifetime Safety Analysis。** 当前 LLVM 对 owner/pointer、lifetime dependency、`lifetimebound` 和 `noescape` 的最新工程化工作，对设计 ownership inference 很有参考价值。citeturn715608view2

15. **clang-tidy 官方 checker 列表。** 可以确认目前存在 `modernize-make-shared`、shared-pointer array mismatch 等规则，但没有公开的通用 strong-cycle→weak-pointer checker。citeturn118891search9turn457959search9

16. **CodeQL C/C++ data-flow 与 PointerWrapper 文档。** 如果希望快速实现跨函数/跨文件的研究原型，CodeQL 是 Clang 之外非常值得考虑的平台；它已有 shared-pointer wrapper abstraction 与 whole-program/global dataflow 基础设施。citeturn823507search7turn496791search23

17. **PVS-Studio 当前 warning 文档。** 可作为工业工具比较基线，尤其是 V1006 与 V824。citeturn898144search1turn898144search6

18. **Cppcheck 官方文档与源码。** 可作为轻量 unsound static analyzer 对照，并支持 smart-pointer configuration 与 whole-program analysis。citeturn496791search33turn457959search5turn496791search37

综合这些资料，最清晰的研究定位可以概括为：**“循环引用检测已经有人做过；如何以可解释、低误报、尽可能安全的方式推断哪条 `shared_ptr` 边实际上是 observer，并建议将其改成 `weak_ptr`，仍然是一个有实际研究空间、且非常适合软件分析课程的题目。”** citeturn259130view0turn618752view1turn715608view2