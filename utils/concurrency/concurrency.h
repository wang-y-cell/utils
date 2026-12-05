#pragma once

/**
 * 并发主题：信号/槽（含线程亲和与事件循环）、线程池、有界通道。
 *
 *   #include "concurrency/concurrency.h"
 */

#include "concurrency/signal/fwd.h"
#include "concurrency/signal/method_key.h"
#include "concurrency/signal/affinity.h"
#include "concurrency/signal/connection.h"
#include "concurrency/signal/event_loop.h"
#include "concurrency/signal/work_thread.h"
#include "concurrency/signal/signal.h"
#include "concurrency/signal/invoke.h"
#include "concurrency/thread_pool/thread_pool.h"
#include "concurrency/channel/channel.h"
