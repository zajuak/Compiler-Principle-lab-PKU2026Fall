#pragma once

#include <unordered_map>
#include <ostream>
#include <string>
#include "koopa.h"

// 判断是否满足 12 位有符号立即数范围
bool FitsImm12(int value);

//修改栈指针
void EmitStackAdjust(int delta, std::ostream &out);
//load
void EmitStackLoad(const std::string &reg, int offset, std::ostream &out);
//store
void EmitStackStore(const std::string &reg, int offset, std::ostream &out);
// 计算 Koopa 类型占用的字节数
int GetTypeSize(koopa_raw_type_t type);
// 获取栈上对象的地址
void EmitStackAddress(const std::string &reg, int offset, std::ostream &out);

class StackFrame {
public:
    // 扫描函数，安排各个对象的栈位置。
    void Analyze(const koopa_raw_function_t &func);

    // 查询对象相对于 sp 的偏移量。
    int GetOffset(koopa_raw_value_t value) const;

    // 获取对齐后的栈帧大小。
    int GetSize() const;

    // 当前函数是否包含函数调用。
    bool HasCall() const;

    // 保存 ra 的位置；仅在 HasCall() 为 true 时使用。
    int GetRaOffset() const;

private:
    std::unordered_map<koopa_raw_value_t, int> offsets;
    int stack_size = 0;
    bool has_call = false;
};
