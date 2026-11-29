#pragma once

/**
 * utils 伞头 — 三主题一键引入
 *
 *   #include "utils.h"
 *
 * 库的 include 根是 utils/，所以主题头按 "主题/文件" 引入：
 *   #include "concurrency/concurrency.h"   // 仅并发主题
 *   #include "reliability/reliability.h"   // 仅可靠性主题
 *   #include "memory/memory.h"              // 仅内存主题
 *
 * 按需另含：
 *   #include "concurrency/adapters.h"      // thread_pool / event_loop 适配
 *   #include "concurrency/signal_and_slots.h"
 *   #include "Tools/runtime_test.h"         // 微基准计时（库目录之外，需额外 include 仓库根）
 */

#include "concurrency/concurrency.h"
#include "memory/memory.h"
#include "reliability/reliability.h"