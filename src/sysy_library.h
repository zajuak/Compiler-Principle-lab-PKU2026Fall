#pragma once

#include <ostream>

// 提前声明，完整定义由实现文件包含。
struct IRContext;

// 在全局作用域登记库函数，并输出 Koopa 函数声明。
void InitSysYLibrary(std::ostream &out, IRContext &context);