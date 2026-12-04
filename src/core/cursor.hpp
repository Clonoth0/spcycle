#pragma once
#include <clang-c/Index.h>
#include <vector>
#include <string>

using Cursor = CXCursor;
using Children = std::vector<Cursor>;

std::string str(CXString value);
std::string name(Cursor c);
Children children(Cursor c);
unsigned position(Cursor c, bool line=false);
bool in_std(Cursor decl);
std::string pointer_kind(CXType type);
std::string pointer_kind(Cursor c);
std::string field_id(Cursor c);
unsigned end_line(Cursor c);

Cursor expression_call(Cursor c);
