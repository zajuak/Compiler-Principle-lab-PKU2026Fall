#pragma once

#include <array>
#include <cstddef>
#include <ostream>
#include <string>
#include <unordered_map>
#include <vector>
#include "koopa.h"
#include "stack_frame.h"

class RegisterAllocator {
public:
    // 查询某个 Value 是否已经存在于寄存器中
    std::string Lookup(koopa_raw_value_t value);

    // 为新的计算结果分配寄存器
    std::string Allocate(koopa_raw_value_t value, const StackFrame &stack, std::ostream &out);

    // 将所有脏寄存器写回内存，并清空缓存
    void Flush( const StackFrame &stack, std::ostream &out);

    // 直接清空寄存器状态
    void Clear();

    // 分析基本块中各个临时值的最后使用位置
    void Analyze(const koopa_raw_basic_block_t &bb);

    // 释放在当前指令之后不再使用的寄存器
    void ReleaseAfter(koopa_raw_value_t instruction);

    // 查询局部变量是否已经缓存在寄存器中
    std::string LookupLocal(koopa_raw_value_t local);

    // 建立局部变量与寄存器的对应关系
    void BindLocal(koopa_raw_value_t local, const std::string &name);

    // 清除所有局部变量缓存
    void InvalidateLocals();

    // 尝试直接复用缓存局部变量的寄存器
    bool ReuseLocal(koopa_raw_value_t local, koopa_raw_value_t value);
private:
    // 单个寄存器的状态
    struct RegisterInfo {
        std::string name;
        koopa_raw_value_t value = nullptr;
        bool dirty = false;
        std::size_t last_used = 0;
        bool local_dirty = false;
        // 当前寄存器缓存的局部变量
        koopa_raw_value_t local = nullptr;
    };

    // 可供分配的寄存器
    std::array<RegisterInfo, 11> registers{{{"t3"}, {"t4"}, {"t5"} ,{"a7"}, {"a6"}, {"a5"}, {"a4"},{"a3"}, {"a2"}, {"a1"}, {"a0"}}};

    // 记录使用顺序，用于 LRU 替换
    std::size_t timestamp = 0;

    // 选择空闲寄存器或需要被替换的寄存器
    RegisterInfo &SelectRegister();

    // 每条指令执行完成后，可以释放的临时值
    std::unordered_map<koopa_raw_value_t, std::vector<koopa_raw_value_t>> release_after;

    // 将单个寄存器写回内存
    void Spill(RegisterInfo &reg, const StackFrame &stack, std::ostream &out);
};