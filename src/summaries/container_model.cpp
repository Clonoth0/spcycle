#include "summaries/container_model.hpp"

ContainerKind container_kind(CXType type) {
    auto canonical=clang_getCanonicalType(type);
    auto container=pointer_kind(canonical);
    bool map=container=="map" || container=="unordered_map";
    if (!map && container!="vector" && container!="deque" && container!="list")
        return ContainerKind::Other;
    auto element=clang_Type_getTemplateArgumentAsType(canonical,map?1:0);
    if (pointer_kind(element)!="shared_ptr") return ContainerKind::Other;
    if (map && clang_getCanonicalType(clang_Type_getTemplateArgumentAsType(canonical,0)).kind!=CXType_Int)
        return ContainerKind::Other;
    // User-provided allocators, hashers or comparisons could have side effects.
    int count=clang_Type_getNumTemplateArguments(canonical);
    int expected=map?(container=="map"?4:5):2;
    if (count!=expected || pointer_kind(clang_Type_getTemplateArgumentAsType(canonical,count-1))!="allocator")
        return ContainerKind::Other;
    if (container=="map" && pointer_kind(clang_Type_getTemplateArgumentAsType(canonical,2))!="less")
        return ContainerKind::Other;
    if (container=="unordered_map" &&
        (pointer_kind(clang_Type_getTemplateArgumentAsType(canonical,2))!="hash" ||
         pointer_kind(clang_Type_getTemplateArgumentAsType(canonical,3))!="equal_to"))
        return ContainerKind::Other;
    return map?ContainerKind::IntegerMap:ContainerKind::Sequence;
}
