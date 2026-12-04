#pragma once

// Exact union of inclusive intervals for one signed 32-bit input. Comparison
// against a literal never requires approximating or enumerating this domain.
struct IntegerDomain {
    std::string name;
    using Interval = std::pair<long long,long long>;
    std::vector<Interval> ranges{{-2147483648LL,2147483647LL}};

    bool restrict_to(CXBinaryOperatorKind op, long long n, bool truth) {
        std::vector<Interval> remaining;
        for (auto [lo,hi] : ranges) {
            auto keep=[&](long long l,long long h,bool matches) {
                l=std::max(l,lo); h=std::min(h,hi);
                if (l>h || matches!=truth) return;
                if (!remaining.empty() && remaining.back().second+1==l) remaining.back().second=h;
                else remaining.emplace_back(l,h);
            };
            keep(lo,n-1,op==CXBinaryOperator_LT || op==CXBinaryOperator_LE || op==CXBinaryOperator_NE);
            keep(n,n,op==CXBinaryOperator_EQ || op==CXBinaryOperator_LE || op==CXBinaryOperator_GE);
            keep(n+1,hi,op==CXBinaryOperator_GT || op==CXBinaryOperator_GE || op==CXBinaryOperator_NE);
        }
        ranges=std::move(remaining);
        return !ranges.empty();
    }
};
