// signal/affinity.h 的测试
//
// 覆盖：affinity_bindings() 单例 / affinity_upsert 的写入语义 / 两层哈希表结构 /
//       weak_ptr 存活标记 / 覆盖行为 / affinity_mutex 可用性
//
// 注意：开头的标准库 include 是临时补丁（affinity.h 经 method_key.h 间接缺
// <cstdint> <cstring> <functional> <cstddef>），header 自包含后可删。

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>

#include "concurrency/signal/affinity.h"

#include <gtest/gtest.h>

namespace {

// work_thread 只被前向声明，affinity 只存指针、不解引用 → 这里用哨兵地址即可
utils::work_thread *make_fake_thread(std::uintptr_t v) {
    return reinterpret_cast<utils::work_thread *>(v);
}

struct receiver_a {
    void slot(int) {}
    void other(int) {}
};
struct receiver_b {
    void slot(int) {}
};

} // namespace

class AffinityTest : public ::testing::Test {
protected:
    void SetUp() override { utils::detail::affinity_bindings().clear(); }
    void TearDown() override { utils::detail::affinity_bindings().clear(); }

    static const void *addr(const void *p) { return p; }
};

// ---------------------------------------------------------------------------
// 单例
// ---------------------------------------------------------------------------

TEST_F(AffinityTest, BindingsSingletonIsStable) {
    EXPECT_EQ(&utils::detail::affinity_bindings(), &utils::detail::affinity_bindings());
    EXPECT_EQ(&utils::detail::affinity_mutex(), &utils::detail::affinity_mutex());
}

TEST_F(AffinityTest, MutexIsLockable) {
    std::lock_guard<std::mutex> lock(utils::detail::affinity_mutex());
    SUCCEED();
}

// ---------------------------------------------------------------------------
// affinity_upsert 的写入语义
// ---------------------------------------------------------------------------

TEST_F(AffinityTest, UpsertStoresTarget) {
    receiver_a r;
    utils::work_thread *t = make_fake_thread(0x1000);

    utils::detail::affinity_upsert(&r, &receiver_a::slot, t, {}, false, {});

    auto &outer = utils::detail::affinity_bindings();
    ASSERT_EQ(outer.count(&r), 1u);

    auto &inner = outer[&r];
    ASSERT_EQ(inner.size(), 1u);

    auto it = inner.find(utils::detail::make_method_key(&receiver_a::slot));
    ASSERT_NE(it, inner.end());
    EXPECT_EQ(it->second.target, t);
    EXPECT_FALSE(it->second.has_receiver_alive);
}

TEST_F(AffinityTest, UpsertStoresAliveHandles) {
    receiver_a r;
    utils::work_thread *t = make_fake_thread(0x2000);

    auto target_owner = std::make_shared<int>(1);   // 代表「线程对象还活着」
    auto receiver_owner = std::make_shared<int>(2); // 代表「接收者还活着」

    utils::detail::affinity_upsert(
        &r, &receiver_a::slot, t, std::weak_ptr<void>(target_owner), true,
        std::weak_ptr<void>(receiver_owner));

    auto &inner = utils::detail::affinity_bindings()[&r];
    auto it = inner.find(utils::detail::make_method_key(&receiver_a::slot));
    ASSERT_NE(it, inner.end());

    EXPECT_TRUE(it->second.has_receiver_alive);
    EXPECT_EQ(it->second.target_alive.lock(), target_owner);
    EXPECT_EQ(it->second.receiver_alive.lock(), receiver_owner);
}

TEST_F(AffinityTest, UpsertWithoutReceiverAliveResetsSlot) {
    receiver_a r;

    utils::detail::affinity_upsert(&r, &receiver_a::slot, make_fake_thread(0x1),
                                   {}, false, {});
    auto &inner = utils::detail::affinity_bindings()[&r];
    auto it = inner.find(utils::detail::make_method_key(&receiver_a::slot));
    ASSERT_NE(it, inner.end());
    EXPECT_TRUE(it->second.receiver_alive.expired());
}

TEST_F(AffinityTest, UpsertWithLiveReceiverThenWithoutClearsHandle) {
    receiver_a r;
    auto receiver_owner = std::make_shared<int>(3);

    utils::detail::affinity_upsert(&r, &receiver_a::slot, make_fake_thread(0x1),
                                   {}, true, std::weak_ptr<void>(receiver_owner));
    auto key = utils::detail::make_method_key(&receiver_a::slot);
    ASSERT_FALSE(utils::detail::affinity_bindings()[&r][key].receiver_alive.expired());

    // 同一个 (receiver, method) 再写一次，这次不带 alive → 必须清空旧句柄
    utils::detail::affinity_upsert(&r, &receiver_a::slot, make_fake_thread(0x2),
                                   {}, false, {});
    auto &entry = utils::detail::affinity_bindings()[&r][key];
    EXPECT_TRUE(entry.receiver_alive.expired());
    EXPECT_EQ(entry.target, make_fake_thread(0x2));
}

TEST_F(AffinityTest, UpsertOverwritesSameEntry) {
    receiver_a r;
    auto key = utils::detail::make_method_key(&receiver_a::slot);

    utils::detail::affinity_upsert(&r, &receiver_a::slot, make_fake_thread(0xAAA),
                                   {}, false, {});
    utils::detail::affinity_upsert(&r, &receiver_a::slot, make_fake_thread(0xBBB),
                                   {}, false, {});

    auto &inner = utils::detail::affinity_bindings()[&r];
    EXPECT_EQ(inner.size(), 1u); // 覆盖，不是新增
    EXPECT_EQ(inner[key].target, make_fake_thread(0xBBB));
}

// ---------------------------------------------------------------------------
// 两层哈希表的结构
// ---------------------------------------------------------------------------

TEST_F(AffinityTest, DifferentMethodsAreSeparateEntries) {
    receiver_a r;
    utils::detail::affinity_upsert(&r, &receiver_a::slot, make_fake_thread(0x1), {}, false, {});
    utils::detail::affinity_upsert(&r, &receiver_a::other, make_fake_thread(0x2), {}, false, {});

    auto &inner = utils::detail::affinity_bindings()[&r];
    EXPECT_EQ(inner.size(), 2u);
    EXPECT_EQ(inner[utils::detail::make_method_key(&receiver_a::slot)].target,
              make_fake_thread(0x1));
    EXPECT_EQ(inner[utils::detail::make_method_key(&receiver_a::other)].target,
              make_fake_thread(0x2));
}

TEST_F(AffinityTest, DifferentReceiversAreSeparateOuterEntries) {
    receiver_a a;
    receiver_b b;
    utils::detail::affinity_upsert(&a, &receiver_a::slot, make_fake_thread(0x1), {}, false, {});
    utils::detail::affinity_upsert(&b, &receiver_b::slot, make_fake_thread(0x2), {}, false, {});

    auto &outer = utils::detail::affinity_bindings();
    EXPECT_EQ(outer.size(), 2u);
    EXPECT_EQ(outer[&a][utils::detail::make_method_key(&receiver_a::slot)].target,
              make_fake_thread(0x1));
    EXPECT_EQ(outer[&b][utils::detail::make_method_key(&receiver_b::slot)].target,
              make_fake_thread(0x2));
}

TEST_F(AffinityTest, SameMethodOnDifferentReceiversDoNotCollide) {
    // 两个不同对象、同一个成员函数 → 必须落在不同的外层 key 下
    receiver_a a1;
    receiver_a a2;
    utils::detail::affinity_upsert(&a1, &receiver_a::slot, make_fake_thread(0x11), {}, false, {});
    utils::detail::affinity_upsert(&a2, &receiver_a::slot, make_fake_thread(0x22), {}, false, {});

    auto &outer = utils::detail::affinity_bindings();
    EXPECT_EQ(outer.size(), 2u);
    EXPECT_EQ(outer[&a1][utils::detail::make_method_key(&receiver_a::slot)].target,
              make_fake_thread(0x11));
    EXPECT_EQ(outer[&a2][utils::detail::make_method_key(&receiver_a::slot)].target,
              make_fake_thread(0x22));
}

// ---------------------------------------------------------------------------
// 存活标记失效
// ---------------------------------------------------------------------------

TEST_F(AffinityTest, ExpiredAliveHandlesAreReportedExpired) {
    receiver_a r;
    {
        auto target_owner = std::make_shared<int>(1);
        auto receiver_owner = std::make_shared<int>(2);
        utils::detail::affinity_upsert(&r, &receiver_a::slot, make_fake_thread(0x1),
                                       std::weak_ptr<void>(target_owner), true,
                                       std::weak_ptr<void>(receiver_owner));
    } // 两个 owner 在此销毁

    auto &entry =
        utils::detail::affinity_bindings()[&r][utils::detail::make_method_key(&receiver_a::slot)];
    EXPECT_TRUE(entry.target_alive.expired());
    EXPECT_TRUE(entry.receiver_alive.expired());
    EXPECT_NE(entry.target, nullptr); // 原始指针本身不清空
}

TEST_F(AffinityTest, ClearingBindingsEmptiesTable) {
    receiver_a r;
    utils::detail::affinity_upsert(&r, &receiver_a::slot, make_fake_thread(0x1), {}, false, {});
    ASSERT_FALSE(utils::detail::affinity_bindings().empty());

    utils::detail::affinity_bindings().clear();
    EXPECT_TRUE(utils::detail::affinity_bindings().empty());
}

// ===========================================================================
// find_slot_affinity / clear_slot_affinity
// ===========================================================================

TEST_F(AffinityTest, FindReturnsBoundThread) {
    auto alive = std::make_shared<int>(1);
    receiver_a r;
    auto *t = make_fake_thread(0x1000);

    utils::detail::affinity_upsert(&r, &receiver_a::slot, t,
                                   std::weak_ptr<void>(alive), false, {});

    EXPECT_EQ(utils::find_slot_affinity(static_cast<const void *>(&r),
                                        &receiver_a::slot), t);
    EXPECT_EQ(utils::find_slot_affinity(static_cast<const void *>(&r),
                                        &receiver_a::other), nullptr);
}

TEST_F(AffinityTest, FindReturnsNullWhenTargetDead) {
    receiver_a r;
    auto *t = make_fake_thread(0x1000);
    std::weak_ptr<void> dead;
    {
        auto alive = std::make_shared<int>(1);
        dead = alive;
    } // alive 销毁 → 目标线程判定失效

    utils::detail::affinity_upsert(&r, &receiver_a::slot, t, dead, false, {});
    EXPECT_EQ(utils::find_slot_affinity(static_cast<const void *>(&r),
                                        &receiver_a::slot), nullptr);
}

TEST_F(AffinityTest, ClearRemovesReceiverBindings) {
    auto alive = std::make_shared<int>(1);
    receiver_a r;
    auto *t = make_fake_thread(0x1000);

    utils::detail::affinity_upsert(&r, &receiver_a::slot, t,
                                   std::weak_ptr<void>(alive), false, {});
    utils::detail::affinity_upsert(&r, &receiver_a::other, t,
                                   std::weak_ptr<void>(alive), false, {});
    ASSERT_EQ(utils::find_slot_affinity(static_cast<const void *>(&r),
                                        &receiver_a::slot), t);

    utils::clear_slot_affinity(static_cast<const void *>(&r));

    EXPECT_EQ(utils::find_slot_affinity(static_cast<const void *>(&r),
                                        &receiver_a::slot), nullptr);
    EXPECT_EQ(utils::find_slot_affinity(static_cast<const void *>(&r),
                                        &receiver_a::other), nullptr);
}

TEST_F(AffinityTest, ClearDropsDeadEntries) {
    receiver_a a, b;
    auto *t = make_fake_thread(0x1000);
    std::weak_ptr<void> dead;
    {
        auto alive = std::make_shared<int>(1);
        dead = alive;
    }
    utils::detail::affinity_upsert(&a, &receiver_a::slot, t, dead, false, {});
    utils::detail::affinity_upsert(&b, &receiver_a::slot, t, dead, false, {});

    // 清理 a 时应当顺手把已失效的条目都回收（包括 b 的）
    utils::clear_slot_affinity(static_cast<const void *>(&a));
    EXPECT_EQ(utils::find_slot_affinity(static_cast<const void *>(&b),
                                        &receiver_a::slot), nullptr);
}