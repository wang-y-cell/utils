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
 * 并发主题内部再按需细引：
 *   #include "concurrency/signal/signal.h"
 *   #include "concurrency/thread_pool/thread_pool.h"
 *   #include "concurrency/channel/channel.h"
 */

#include "concurrency/concurrency.h"
#include "memory/memory.h"
#include "reliability/reliability.h"