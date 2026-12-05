# utils

C++20 **header-only** 工具库，面向日常业务里的并发、错误处理与内存热点路径。无强制第三方运行时依赖（测试依赖 GoogleTest：系统包 / `third_party/googletest` / 自动下载，三选一）。

三大主题：

| 目录 | 内容 |
|------|------|
| `concurrency/` | 信号槽与事件循环、线程池、Channel |
| `reliability/` | `result`返回值错误检查 / expected、Try 宏、重试、截止时间 |
| `memory/` | 固定块池 / 对象池 / 多档分配器；高档带泄漏与浪费诊断，低档零记账 |

设计取向：接口小、可按主题单独 include；内存池默认无锁（调用方保证线程边界），并提供可关掉的泄漏 / 浪费诊断档。

```cpp
#include "utils.h"                       // 三主题一并引入（库的 include 根是 utils/）
// 或按需：
#include "concurrency/concurrency.h"
#include "reliability/reliability.h"
#include "memory/memory.h"
```

主题伞头：`concurrency/concurrency.h`、`reliability/reliability.h`、`memory/memory.h`。

---

## 文档

以下为**使用教程**（心智模型 / 可行操作 / Tips），不是纯 API 说明书。

### 并发与事件

- [信号与槽 / 事件循环 / invoke](./docs/concurrency/signal.md)
- [线程池](./docs/concurrency/thread_pool.md)
- [Channel](./docs/concurrency/channel.md)

### 可靠性与错误

- [Result / Expected](./docs/reliability/result.md)
- [Retry](./docs/reliability/retry.md)
- [Deadline](./docs/reliability/time.md)

### 内存管理

- [Memory Pool / Allocator / Object Pool](./docs/memory/memory.md)

可运行示例已随 `demo/` 移除；用法见上面各主题文档，行为验证看 `tests/`：

```bash
cmake --preset debug
cmake --build --preset debug
ctest --preset debug --output-on-failure
```
