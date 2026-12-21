#pragma once
#include <clang-c/Index.h>
#include <map>
#include <vector>
#include <string>

using Cursor = CXCursor;
using Children = std::vector<Cursor>;

std::string str(CXString value);
std::string name(Cursor c);
Children children(Cursor c);
unsigned position(Cursor c, bool line=false);
// A macro invocation can expand to several declarations at the same offset.
// Each analysis (including a nested repair trial) has its own cursor lifetime.
class DeclarationSlots {
    struct Entry { Cursor declaration; unsigned slot; };
    std::map<unsigned,std::vector<Entry>> by_offset;
    std::vector<unsigned> extra_offsets;
    DeclarationSlots* previous;
    static thread_local DeclarationSlots* current;
    friend unsigned slot_id(Cursor);
    friend unsigned slot_offset(unsigned);
public:
    DeclarationSlots();
    ~DeclarationSlots();
    DeclarationSlots(const DeclarationSlots&)=delete;
    DeclarationSlots& operator=(const DeclarationSlots&)=delete;
};
unsigned slot_id(Cursor declaration);
unsigned slot_offset(unsigned slot);
bool in_std(Cursor decl);
std::string pointer_kind(CXType type);
std::string pointer_kind(Cursor c);
std::string field_id(Cursor c);
unsigned end_line(Cursor c);

Cursor expression_call(Cursor c);
