#pragma once

#include <cstddef>
#include <memory>
#include <string>
#include <vector>
#include <ostream>

struct IRContext;
class BaseAST;
class InitListAST;

// 计算数组各维长度
std::vector<int> CalculateDims(const std::vector<std::unique_ptr<BaseAST>> &dims, const IRContext &context);

// 生成 Koopa 数组类型
std::string GetArrayType(const std::vector<int> &dims);

// 计算数组元素总数
std::size_t GetArraySize(const std::vector<int> &dims);

// 展开数组初始化列表，nullptr 表示隐式补零
std::vector<const BaseAST *> FlattenInitList(const InitListAST &init, const std::vector<int> &dims);

// 生成数组定义及初始化的 IR
void GenerateArrayIR(std::ostream &out, IRContext &context, const std::string &ident, const std::vector<int> &dims, const BaseAST *init_val, bool is_const);