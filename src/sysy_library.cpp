#include "sysy_library.h"
#include "ast.h"

#include <cstddef>
#include <string>

namespace {

// 只在当前实现文件中使用的辅助函数。
void AddLibrary(IRContext &context, const std::string &name, bool is_void, std::size_t param_count) {
    Symbol symbol{};
    symbol.kind = Symbol::Kind::Function;
    symbol.function = FunctionInfo{is_void, param_count};

    context.Declare(name, symbol);
}

}  // namespace

void InitSysYLibrary(std::ostream &out, IRContext &context) {
    AddLibrary(context, "getint", false, 0);
    AddLibrary(context, "getch", false, 0);
    AddLibrary(context, "getarray", false, 1);
    AddLibrary(context, "putint", true, 1);
    AddLibrary(context, "putch", true, 1);
    AddLibrary(context, "putarray", true, 2);
    AddLibrary(context, "starttime", true, 0);
    AddLibrary(context, "stoptime", true, 0);

    out << "decl @getint(): i32\n"
        << "decl @getch(): i32\n"
        << "decl @getarray(*i32): i32\n"
        << "decl @putint(i32)\n"
        << "decl @putch(i32)\n"
        << "decl @putarray(i32, *i32)\n"
        << "decl @starttime()\n"
        << "decl @stoptime()\n\n";
}