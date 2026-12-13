#include "stack_frame.h"

#include <cstddef>
#include <algorithm>
#include <stdexcept>

namespace {

bool FitsImm12(int value) {
    return value >= -2048 && value <= 2047;
}

}

void EmitStackAdjust(int delta, std::ostream &out) {
    if (delta == 0) {
        return;
    }
    if (FitsImm12(delta)) {
        out << "  addi sp, sp, " << delta << '\n';
    } else {
        out << "  li t6, " << delta << '\n';
        out << "  add sp, sp, t6\n";
    }
}

void EmitStackLoad(const std::string &reg, int offset, std::ostream &out) {
    if (FitsImm12(offset)) {
        out << "  lw " << reg << ", " << offset << "(sp)\n";
    } else {
        out << "  li t6, " << offset << '\n';
        out << "  add t6, sp, t6\n";
        out << "  lw " << reg << ", 0(t6)\n";
    }
}

void EmitStackStore(const std::string &reg, int offset, std::ostream &out) {
    if (FitsImm12(offset)) {
        out << "  sw " << reg << ", " << offset << "(sp)\n";
    } else {
        out << "  li t6, " << offset << '\n';
        out << "  add t6, sp, t6\n";
        out << "  sw " << reg << ", 0(t6)\n";
    }
}

int GetTypeSize(koopa_raw_type_t type) {
    switch (type->tag) {
        case KOOPA_RTT_INT32:
            return 4;

        case KOOPA_RTT_POINTER:
            return 4;

        case KOOPA_RTT_ARRAY:
            return static_cast<int>(type->data.array.len) * GetTypeSize(type->data.array.base);

        case KOOPA_RTT_UNIT:
            return 0;

        default:
            throw std::logic_error("Unsupported Koopa type");
    }
}

void EmitStackAddress(const std::string &reg, int offset, std::ostream &out) {
    if (FitsImm12(offset)) {
        out << "  addi " << reg << ", sp, " << offset << '\n';
    } else {
        out << "  li " << reg << ", " << offset << '\n';
        out << "  add " << reg << ", sp, " << reg << '\n';
    }
}

void StackFrame::Analyze(const koopa_raw_function_t &func) {
    offsets.clear();
    stack_size = 0;
    has_call = false;
    
    int outgoing_size = 0;
    // 第一遍：检查 call，确定传出参数区的最大大小。
    for (std::size_t i = 0; i < func->bbs.len; ++i) {
        auto bb = reinterpret_cast<koopa_raw_basic_block_t>(func->bbs.buffer[i]);
        for (std::size_t j = 0; j < bb->insts.len; ++j) {
            auto value = reinterpret_cast<koopa_raw_value_t>(bb->insts.buffer[j]);
            if (value->kind.tag != KOOPA_RVT_CALL) {
                continue;
            }
            has_call = true;
            const auto &call = value->kind.data.call;
            const int extra_count = std::max(static_cast<int>(call.args.len) - 8, 0);
            outgoing_size = std::max(outgoing_size, extra_count * 4);
        }
    }

    // 最低地址先留给传出参数。
    int next_offset = outgoing_size;

    // 第二遍：为局部变量和指令结果安排位置。
    for (std::size_t i = 0; i < func->bbs.len; ++i) {
        auto bb = reinterpret_cast<koopa_raw_basic_block_t>(func->bbs.buffer[i]);
        for (std::size_t j = 0; j < bb->insts.len; ++j) {
            auto value = reinterpret_cast<koopa_raw_value_t>(bb->insts.buffer[j]);
            // store、return 等没有结果，不分配位置。
            if (value->ty->tag == KOOPA_RTT_UNIT) {
                continue;
            }
            offsets.emplace(value, next_offset);
            if (value->kind.tag == KOOPA_RVT_ALLOC) {
                // alloc 分配实际对象所需的空间
                next_offset += GetTypeSize(value->ty->data.pointer.base);
            } else {
                // 其他指令保存计算结果
                next_offset += GetTypeSize(value->ty);
            }
        }
    }
    // 此时 next_offset 已经包含 A 和 S。
    const int ra_size = has_call ? 4 : 0;
    const int total_size = next_offset + ra_size;
    // 向上对齐到 16 字节。
    stack_size = (total_size + 15) / 16 * 16;
}

int StackFrame::GetOffset(koopa_raw_value_t value) const {
    return offsets.at(value);
}

int StackFrame::GetSize() const {
    return stack_size;
}

bool StackFrame::HasCall() const {
    return has_call;
}

int StackFrame::GetRaOffset() const {
    return stack_size - 4;
}