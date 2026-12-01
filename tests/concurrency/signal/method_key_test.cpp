// signal/method_key.h 的测试
//
// 覆盖：type_token / type_id_of / method_key 相等语义 / method_key_hash / make_method_key
//
// 注意：开头的标准库 include 是临时补丁（method_key.h 缺 <cstdint> <cstring>
// <functional> <cstddef>），header 自包含后可删。

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <type_traits>
#include <unordered_map>

#include "concurrency/signal/method_key.h"

#include <gtest/gtest.h>

namespace {

struct sample {
    void first(int) {}
    void second(int) {}          // 与 first 签名相同 → 同一个 method_key 类型
    void const_first(int) const {}
    void noexcept_first(int) noexcept {}
    int returning() const { return 0; }
};

using pmf_t = void (sample::*)(int);

} // namespace

// ---------------------------------------------------------------------------
// type_token / type_id_of
// ---------------------------------------------------------------------------

TEST(MethodKey, TypeIdIsStableForSameType) {
    const void *a = utils::detail::type_id_of<int>();
    const void *b = utils::detail::type_id_of<int>();
    EXPECT_EQ(a, b);
    EXPECT_NE(a, nullptr);
}

TEST(MethodKey, TypeIdDiffersForDifferentTypes) {
    EXPECT_NE(utils::detail::type_id_of<int>(), utils::detail::type_id_of<double>());
    EXPECT_NE(utils::detail::type_id_of<int>(), utils::detail::type_id_of<long>());
    // 签名不同 → 类型不同
    EXPECT_NE(utils::detail::type_id_of<pmf_t>(),
              utils::detail::type_id_of<void (sample::*)(int) const>());
    // noexcept 是函数类型的一部分 → 也必须是不同令牌
    EXPECT_NE(utils::detail::type_id_of<pmf_t>(),
              utils::detail::type_id_of<void (sample::*)(int) noexcept>());
}

// ---------------------------------------------------------------------------
// make_method_key
// ---------------------------------------------------------------------------

TEST(MethodKey, SameMethodProducesEqualKeys) {
    auto k1 = utils::detail::make_method_key(&sample::first);
    auto k2 = utils::detail::make_method_key(&sample::first);
    EXPECT_EQ(k1, k2);
    EXPECT_EQ(k1.type, k2.type);
    EXPECT_EQ(k1.size, k2.size);
}

TEST(MethodKey, DifferentMethodsOfSameSignatureAreNotEqual) {
    // 同一个类型令牌 + 不同的函数 → 必须靠字节区分
    auto k1 = utils::detail::make_method_key(&sample::first);
    auto k2 = utils::detail::make_method_key(&sample::second);
    EXPECT_EQ(k1.type, k2.type); // 类型相同
    EXPECT_NE(k1, k2);           // 但键不相等
}

TEST(MethodKey, DifferentSignaturesAreNotEqual) {
    auto k1 = utils::detail::make_method_key(&sample::first);
    auto k2 = utils::detail::make_method_key(&sample::const_first);
    EXPECT_NE(k1.type, k2.type);
    EXPECT_NE(k1, k2);
}

TEST(MethodKey, NoexceptMemberFunctionIsAccepted) {
    // noexcept 是函数类型的一部分；make_method_key 是纯模板，不应该拒绝它
    static_assert(std::is_member_function_pointer_v<void (sample::*)(int) noexcept>);
    auto k = utils::detail::make_method_key(&sample::noexcept_first);
    EXPECT_NE(k.type, nullptr);
    EXPECT_EQ(k.size, sizeof(void (sample::*)(int) noexcept));
}

TEST(MethodKey, MemberDataPointerIsRejectedAtCompileTime) {
    // make_method_key 里 static_assert(std::is_member_function_pointer_v<M>)：
    // 用类型特征直接验证同一个约束（不能真的实例化，否则编译失败）
    static_assert(!std::is_member_function_pointer_v<int sample::*>);
    static_assert(std::is_member_function_pointer_v<decltype(&sample::first)>);
    SUCCEED();
}

TEST(MethodKey, SizeAndBytesMatchRawPmf) {
    auto pmf = &sample::first;
    auto k = utils::detail::make_method_key(pmf);

    EXPECT_EQ(k.size, sizeof(pmf));
    EXPECT_EQ(std::memcmp(k.bytes.data(), &pmf, sizeof(pmf)), 0);

    // 缓冲区（32 字节）应当被零初始化，size 之后的部分保持 0
    for (std::size_t i = sizeof(pmf); i < k.bytes.size(); ++i) {
        EXPECT_EQ(k.bytes[i], 0u) << "越界字节 " << i << " 未被零初始化";
    }
}

TEST(MethodKey, PmfSizeFitsInBuffer) {
    // 32 是 method_key::bytes 的容量，也是 make_method_key 里 static_assert 的上界
    static_assert(sizeof(pmf_t) <= 32);
    EXPECT_LE(sizeof(pmf_t), 32u);
}

// ---------------------------------------------------------------------------
// method_key_hash
// ---------------------------------------------------------------------------

TEST(MethodKey, EqualKeysHaveEqualHash) {
    utils::detail::method_key_hash hasher;
    auto k1 = utils::detail::make_method_key(&sample::first);
    auto k2 = utils::detail::make_method_key(&sample::first);
    EXPECT_EQ(hasher(k1), hasher(k2));
}

TEST(MethodKey, HashIsUsableInUnorderedMap) {
    std::unordered_map<utils::detail::method_key, int, utils::detail::method_key_hash> map;

    map.emplace(utils::detail::make_method_key(&sample::first), 1);
    map.emplace(utils::detail::make_method_key(&sample::second), 2);
    ASSERT_EQ(map.size(), 2u);

    // 用重新构造的 key 查找（模拟亲和表 find 的用法）
    auto probe = utils::detail::make_method_key(&sample::first);
    auto it = map.find(probe);
    ASSERT_NE(it, map.end());
    EXPECT_EQ(it->second, 1);

    auto probe2 = utils::detail::make_method_key(&sample::second);
    auto it2 = map.find(probe2);
    ASSERT_NE(it2, map.end());
    EXPECT_EQ(it2->second, 2);
}

TEST(MethodKey, DefaultConstructedKeyIsNullish) {
    utils::detail::method_key k{};
    EXPECT_EQ(k.type, nullptr);
    EXPECT_EQ(k.size, 0);
}
