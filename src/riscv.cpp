#include "riscv.h"
#include "stack_frame.h"
#include "reg_alloc.h"
#include "ir_optimizer.h"

#include <cstddef>
#include <string>
#include <stdexcept>
#include <utility>
#include <cstdint>
#include <limits>

namespace {

struct RiscvContext {
    StackFrame stack;
    IROptimizer optimizer;
    std::string function_name;
    RegisterAllocator reg_alloc;
    koopa_raw_basic_block_t next_bb = nullptr;
};

//生成汇编标签
std::string BlockLabel(koopa_raw_basic_block_t bb, const RiscvContext &context) {
    return ".L" + context.function_name + "_" + std::string(bb->name + 1);
}

std::string JumpLabel(koopa_raw_basic_block_t bb, const RiscvContext &context) {
    return BlockLabel(context.optimizer.JumpTarget(bb), context);
}

//读取操作数
void LoadValue(koopa_raw_value_t value, const std::string &reg, std::ostream &out, RiscvContext &context) {
    switch (value->kind.tag) {
        case KOOPA_RVT_INTEGER:
            out << "  li " << reg << ", " << value->kind.data.integer.value << '\n';
            break;
        // 局部对象的地址
        case KOOPA_RVT_ALLOC:
            EmitStackAddress(reg, context.stack.GetOffset(value), out);
            break;
        // 全局对象的地址
        case KOOPA_RVT_GLOBAL_ALLOC:
            out << "  la " << reg << ", " << (value->name + 1) << '\n';
            break;
        case KOOPA_RVT_BINARY:
        case KOOPA_RVT_LOAD:
        case KOOPA_RVT_CALL:
        case KOOPA_RVT_GET_PTR:
        case KOOPA_RVT_GET_ELEM_PTR:{
            // 查询寄存器缓存
            const auto cached = context.reg_alloc.Lookup(value);
            if (!cached.empty()) {
                // 缓存命中
                if (cached != reg) {
                    out << "  mv " << reg << ", " << cached << '\n';
                }
            } 
            else  EmitStackLoad(reg, context.stack.GetOffset(value), out);
            break;}
        case KOOPA_RVT_FUNC_ARG_REF: {
            // index 从 0 开始。
            const auto index = value->kind.data.func_arg_ref.index;

            if (index < 8) {
                // 前八个参数由 a0～a7 传入。
                out << "  mv " << reg << ", a" << index << '\n';
            } else {
                // 其余参数位于调用者的栈帧中。
                const int offset = context.stack.GetSize() + (static_cast<int>(index) - 8) * 4;
                EmitStackLoad(reg, offset, out);
            }
            break;
        }
        default:
            throw std::logic_error("Unsupported operand type");
    }
}

// 保存指令的计算结果
void SaveValue(koopa_raw_value_t value, const std::string &reg, std::ostream &out, RiscvContext &context) {
    // 为计算结果分配寄存器
    const auto target = context.reg_alloc.Allocate(value, context.stack, out);
    // 将计算结果保存到分配的寄存器
    if (target != reg) {
        out << "  mv " << target << ", " << reg << '\n';
    }
}

//存放操作数的寄存器
std::string GetOperand(koopa_raw_value_t value, const std::string &fallback, std::ostream &out, RiscvContext &context) {
    // 常量 0 可以直接使用 zero 寄存器
    if (value->kind.tag == KOOPA_RVT_INTEGER && value->kind.data.integer.value == 0) {
        return "zero";
    }
    // 如果已经存在于寄存器中，直接使用
    auto reg = context.reg_alloc.Lookup(value);
    if (!reg.empty()) {
        return reg;
    }
    // 否则加载到备用寄存器
    LoadValue(value, fallback, out, context);
    return fallback;
}
//优化立即数
bool TryEmitImmediate(const koopa_raw_binary_t &binary, koopa_raw_value_t value, std::ostream &out, RiscvContext &context) {
    auto lhs = binary.lhs;
    auto rhs = binary.rhs;

    // 对于满足交换律的运算，将常量放在右侧
    if (lhs->kind.tag == KOOPA_RVT_INTEGER && rhs->kind.tag != KOOPA_RVT_INTEGER) {
        switch (binary.op) {
            case KOOPA_RBO_ADD:
            case KOOPA_RBO_AND:
            case KOOPA_RBO_OR:
            case KOOPA_RBO_XOR:
            case KOOPA_RBO_MUL:
                std::swap(lhs, rhs);
                break;
            default:
                break;
        }
    }
    // 右操作数必须是常量
    if (rhs->kind.tag != KOOPA_RVT_INTEGER) {
        return false;
    }
    int imm = rhs->kind.data.integer.value;

    const char *instruction;
    switch (binary.op) {
        case KOOPA_RBO_ADD:
            instruction = "addi";
            break;
        case KOOPA_RBO_SUB:
            // x - c 等价于 x + (-c)
            if (imm < -2047 || imm > 2048) {
                return false;
            }
            imm = -imm;
            instruction = "addi";
            break;
        case KOOPA_RBO_MUL:
         // x * 0 = 0
            if (imm == 0) {
                context.reg_alloc.ReleaseAfter(value);
                auto dest = context.reg_alloc.Allocate(value, context.stack, out);
                out << "  li " << dest << ", 0\n";
                return true;
            }
            // x * 1 = x
            else if (imm == 1) {
                auto src = GetOperand(lhs, "t0", out, context);
                context.reg_alloc.ReleaseAfter(value);
                auto dest = context.reg_alloc.Allocate( value, context.stack, out);
                if (src != dest) {
                    out << "  mv " << dest << ", " << src << '\n';
                }
                return true;
            }
            // 判断是否为正的 2 的幂
            if (imm > 0 && (imm & (imm - 1)) == 0) {
                instruction = "slli";
                imm = __builtin_ctz(static_cast<unsigned>(imm));
            } else {
                return false;
            }
            break;
        case KOOPA_RBO_AND:
            instruction = "andi";
            break;
        case KOOPA_RBO_OR:
            instruction = "ori";
            break;
        case KOOPA_RBO_XOR:
            instruction = "xori";
            break;
        case KOOPA_RBO_LT:
            instruction = "slti";
            break;
        default:
            return false;
    }
    // 超出立即数范围，交给原来的实现处理
    if (!FitsImm12(imm)) {
        return false;
    }
    auto src = GetOperand(lhs, "t0", out, context);
    context.reg_alloc.ReleaseAfter(value);

    auto dest = context.reg_alloc.Allocate(value, context.stack, out);

    out << "  " << instruction << " " << dest << ", " << src << ", " << imm << '\n';

    return true;
}

// 尝试合并比较指令与条件分支
bool TryEmitCompareBranch(koopa_raw_value_t compare, koopa_raw_value_t branch_value, std::ostream &out, RiscvContext &context) {
    // 第一条必须是二元运算
    if (compare->kind.tag != KOOPA_RVT_BINARY) {
        return false;
    }
    // 第二条必须是条件分支
    if (branch_value->kind.tag != KOOPA_RVT_BRANCH) {
        return false;
    }

    const auto &binary = compare->kind.data.binary;
    const auto &branch = branch_value->kind.data.branch;

    // 分支必须使用当前比较结果,比较结果只能被当前分支使用
    if (branch.cond != compare || compare->used_by.len != 1) {
        return false;
    }

    auto lhs = binary.lhs;
    auto rhs = binary.rhs;

    const char *instruction;

    // 根据比较类型选择反向分支指令
    switch (binary.op) {
        case KOOPA_RBO_EQ:
            instruction = "bne";
            break;
        case KOOPA_RBO_NOT_EQ:
            instruction = "beq";
            break;
        case KOOPA_RBO_LT:
            instruction = "bge";
            break;
        case KOOPA_RBO_GE:
            instruction = "blt";
            break;
        case KOOPA_RBO_GT:
            instruction = "bge";
            std::swap(lhs, rhs);
            break;
        case KOOPA_RBO_LE:
            instruction = "blt";
            std::swap(lhs, rhs);
            break;
        default:
            return false;
    }

    // 获取左右操作数
    auto left = GetOperand(lhs, "t0", out, context);
    auto right = GetOperand(rhs, "t1", out, context);

    // 释放已经完成最后一次使用的临时值
    context.reg_alloc.ReleaseAfter(compare);
    context.reg_alloc.ReleaseAfter(branch_value);

    // 写回其他仍然需要的值
    context.reg_alloc.Flush(context.stack, out);

    // 直接比较并跳转
    out << "  " << instruction << " " << left << ", " << right << ", 1f\n";
    out << "  j " << JumpLabel(branch.true_bb, context) << '\n';
    out << "1:\n";
    out << "  j " << JumpLabel(branch.false_bb, context) << '\n';

    return true;
}

// 计算指针偏移
void EmitPointerOffset(koopa_raw_value_t value, koopa_raw_value_t src, koopa_raw_value_t index, int stride, std::ostream &out, RiscvContext &context) {
    // 获取数组基地址
    auto base = GetOperand(src, "t0", out, context);
    // 情况一：下标为常量
    if (index->kind.tag == KOOPA_RVT_INTEGER) {
        const int idx = index->kind.data.integer.value;
        // 编译阶段计算字节偏移量
        const std::int64_t offset = static_cast<std::int64_t>(idx) * stride;
        // 确保偏移量能够使用 32 位整数表示
        if (offset >= std::numeric_limits<std::int32_t>::min() && offset <= std::numeric_limits<std::int32_t>::max()) {
            context.reg_alloc.ReleaseAfter(value);
            auto dest = context.reg_alloc.Allocate(value, context.stack, out);
            // 偏移量为零，直接使用基地址
            if (offset == 0) {
                if (dest != base) {
                    out << "  mv " << dest << ", " << base << '\n';
                }
                return;
            }
            // 偏移量满足 12 位立即数范围
            if (FitsImm12(static_cast<int>(offset))) {
                out << "  addi " << dest << ", " << base << ", " << offset << '\n';
            } 
            else {
                // 大偏移量
                out << "  li t2, " << offset << '\n';
                out << "  add " << dest << ", " << base << ", t2\n";
            }
            return;
        }
    }
    // 情况二：动态下标或常量偏移超出 32 位范围
    auto idx = GetOperand(index, "t1", out, context);
    // 提前释放不再使用的操作数
    context.reg_alloc.ReleaseAfter(value);
    // 分配结果寄存器
    auto dest = context.reg_alloc.Allocate(value, context.stack, out);
    // 步长为 2 的幂，使用左移
    if (stride > 0 && (stride & (stride - 1)) == 0) {
        const int shift =__builtin_ctz(static_cast<unsigned>(stride));
        out << "  slli t2, " << idx << ", " << shift << '\n';
    } else {
        // 普通步长，保留乘法
        out << "  li t2, " << stride << '\n';
        out << "  mul t2, " << idx << ", t2\n";
    }
    // 计算最终地址
    out << "  add " << dest << ", " << base << ", t2\n";
}

// 生成全局对象的初始化数据
void EmitGlobalInitializer(koopa_raw_value_t init, std::ostream &out) {
    switch (init->kind.tag) {
        // 零初始化
        case KOOPA_RVT_ZERO_INIT:
            out << "  .zero " << GetTypeSize(init->ty) << '\n';
            break;

        // 整数初始化
        case KOOPA_RVT_INTEGER:
            out << "  .word " << init->kind.data.integer.value << '\n';
            break;

        // 数组初始化
        case KOOPA_RVT_AGGREGATE: {
            const auto &elements = init->kind.data.aggregate.elems;
            for (std::size_t i = 0; i < elements.len; ++i) {
                auto element = reinterpret_cast<koopa_raw_value_t>(elements.buffer[i]);
                EmitGlobalInitializer(element, out);
            }
            break;
        }

        default:
            throw std::logic_error("Unsupported global initializer");
    }
}



// 提前声明所有重载，供下面的 Visit 函数相互调用。
void Visit(const koopa_raw_program_t &program, std::ostream &out, RiscvContext &context);
void Visit(const koopa_raw_slice_t &slice, std::ostream &out, RiscvContext &context);
void Visit(const koopa_raw_function_t &func, std::ostream &out, RiscvContext &context);
void Visit(const koopa_raw_basic_block_t &bb, std::ostream &out, RiscvContext &context);
void Visit(const koopa_raw_value_t &value, std::ostream &out, RiscvContext &context);
void Visit(const koopa_raw_return_t &ret, std::ostream &out, RiscvContext &context);
void Visit(const koopa_raw_binary_t &binary, koopa_raw_value_t value, std::ostream &out, RiscvContext &context);
void Visit(const koopa_raw_load_t &load, koopa_raw_value_t value, std::ostream &out, RiscvContext &context);
void Visit(const koopa_raw_store_t &store, std::ostream &out, RiscvContext &context);
void Visit(const koopa_raw_branch_t &branch, std::ostream &out, RiscvContext &context);
void Visit(const koopa_raw_jump_t &jump, std::ostream &out, RiscvContext &context);
void Visit(const koopa_raw_call_t &call, std::ostream &out, RiscvContext &context);

// 访问 raw program。
void Visit(const koopa_raw_program_t &program, std::ostream &out, RiscvContext &context) {
    // 访问所有全局变量
    Visit(program.values, out, context);
    // 访问所有函数
    Visit(program.funcs, out, context);
}

// 访问 raw slice
void Visit(const koopa_raw_slice_t &slice, std::ostream &out, RiscvContext &context) {
    for (size_t i = 0; i < slice.len; ++i) {
        auto ptr = slice.buffer[i];
        // 根据slice.kind进行分类处理
        switch (slice.kind) {
            case KOOPA_RSIK_FUNCTION:
                Visit(reinterpret_cast<koopa_raw_function_t>(ptr), out, context);
                break;
            case KOOPA_RSIK_BASIC_BLOCK:
                // 按实际输出顺序记录下一个基本块，最后一个块没有后继布局。
                context.next_bb = i + 1 < slice.len
                    ? reinterpret_cast<koopa_raw_basic_block_t>(slice.buffer[i + 1])
                    : nullptr;
                Visit(reinterpret_cast<koopa_raw_basic_block_t>(ptr), out, context);
                break;
            case KOOPA_RSIK_VALUE:
                Visit(reinterpret_cast<koopa_raw_value_t>(ptr), out, context);
                break;
            default:
                break;
        }
    }
}

// 访问函数。
void Visit(const koopa_raw_function_t &func, std::ostream &out, RiscvContext &context) {
    // 输出函数入口相关的汇编。
    if (func -> bbs.len == 0) return;

    context = RiscvContext{};
    context.optimizer.Analyze(func);
    context.stack.Analyze(func);
    const char *name = func -> name +1;
    context.function_name = name;
    
    out << "  .text \n";
    out << "  .globl " << name <<"\n";
    out << name << ":\n"; 
    EmitStackAdjust(-context.stack.GetSize(), out);
    // 如果函数内部还会调用其他函数，保存进入时的返回地址。
    if (context.stack.HasCall()) {
        EmitStackStore("ra", context.stack.GetRaOffset(), out);
    }
    Visit(func->bbs, out, context);
}

// 访问基本块。
void Visit(const koopa_raw_basic_block_t &bb, std::ostream &out, RiscvContext &context) {
        // 新基本块从空缓存开始
    context.reg_alloc.Clear();
    // 分析当前基本块的最后使用位置
    context.reg_alloc.Analyze(bb);
    out << BlockLabel(bb, context) << ":\n";
    const auto &insts = bb->insts;

    for (std::size_t i = 0; i < insts.len; ++i) {
        auto value = reinterpret_cast<koopa_raw_value_t>(insts.buffer[i]);
        // 尝试合并相邻的比较和分支指令
        if (i + 1 < insts.len && value->kind.tag == KOOPA_RVT_BINARY) {
            auto next = reinterpret_cast<koopa_raw_value_t>(insts.buffer[i + 1]);

            if (TryEmitCompareBranch(value, next, out, context)) {
                // 下一条分支指令已经处理
                ++i;
                continue;
            }
        }
        // 无法优化时正常生成汇编
        Visit(value, out, context);
    }
}

// 访问 Value，根据具体种类分派处理。
void Visit(const koopa_raw_value_t &value, std::ostream &out, RiscvContext &context) {
    const auto &kind = value->kind;
    switch (kind.tag) {
        case KOOPA_RVT_ALLOC:
            // Analyze 已经为对象安排了空间。
            break;
        case KOOPA_RVT_GLOBAL_ALLOC: {
            const char *name = value->name + 1;
            const auto init = kind.data.global_alloc.init;
            out << "  .data\n";
            out << "  .globl " << name << '\n';
            out << "  .align 2\n";
            out << name << ":\n";
            EmitGlobalInitializer(init, out);
            out << '\n';
            break;
        }
        case KOOPA_RVT_LOAD:
            Visit(kind.data.load, value, out, context);
            break;
        case KOOPA_RVT_STORE:
            Visit(kind.data.store, out, context);
            break;
        case KOOPA_RVT_RETURN:
            Visit(kind.data.ret, out, context);
            break;
        case KOOPA_RVT_BINARY:
            Visit(kind.data.binary, value, out, context);
            break;
        case KOOPA_RVT_BRANCH:
            Visit(kind.data.branch, out, context);
            break;
        case KOOPA_RVT_JUMP:
            Visit(kind.data.jump, out, context);
            break;
        case KOOPA_RVT_CALL:
            Visit(kind.data.call, out, context);
            // 只有带返回值的调用才有结果栈槽。
            if (value->ty->tag != KOOPA_RTT_UNIT) {
                SaveValue(value, "a0", out, context);
            }
            break;

        case KOOPA_RVT_GET_ELEM_PTR:{ 
            const auto &gep = kind.data.get_elem_ptr;
            // 计算每个元素占用的字节数
            const int stride = GetTypeSize(value->ty->data.pointer.base);
            EmitPointerOffset(value, gep.src, gep.index, stride, out, context);
            break;
        }

        case KOOPA_RVT_GET_PTR: {
            const auto &gp = kind.data.get_ptr;
            const int stride = GetTypeSize(value->ty->data.pointer.base);
            EmitPointerOffset(value, gp.src, gp.index, stride, out, context);
            break;
        }
           
        default:
            throw std::logic_error("Unsupported value type");
    }
    // 当前指令已经生成，释放不再使用的临时值
    context.reg_alloc.ReleaseAfter(value);
}

// 访问返回指令
void Visit(const koopa_raw_return_t &ret, std::ostream &out, RiscvContext &context) {
    if (ret.value != nullptr) {
        LoadValue(ret.value, "a0", out, context);
    }
    // 函数即将结束，直接丢弃中间结果
    context.reg_alloc.Clear();
    // 此时 sp 仍指向当前函数的栈帧。
    if (context.stack.HasCall()) {
        EmitStackLoad("ra", context.stack.GetRaOffset(), out);
    }
    EmitStackAdjust(context.stack.GetSize(), out);
    out << "  ret\n";
}

// 访问二元运算结果
void Visit(const koopa_raw_binary_t &binary,koopa_raw_value_t value, std::ostream &out, RiscvContext &context){
    // 尝试立即数优化
    if (TryEmitImmediate(binary, value, out, context)) {
        return;
    }
    const char *instruction;
    switch (binary.op) {
        case KOOPA_RBO_ADD:
            instruction = "add";
            break;
        case KOOPA_RBO_SUB:
            instruction = "sub";
            break;
        case KOOPA_RBO_MUL:
            instruction = "mul";
            break;
        case KOOPA_RBO_DIV:
            instruction = "div";
            break;
        case KOOPA_RBO_MOD:
            instruction = "rem";
            break;
        case KOOPA_RBO_AND:
            instruction = "and";
            break;
        case KOOPA_RBO_OR:
            instruction = "or";
            break;
        // 相等、不等：先计算两个操作数的异或。
        case KOOPA_RBO_EQ:
        case KOOPA_RBO_NOT_EQ:
            instruction = "xor";
            break;
        // 小于直接使用 slt；大于等于先计算“小于”，之后取反。
        case KOOPA_RBO_LT:
        case KOOPA_RBO_GE:
            instruction = "slt";
            break;
        // 大于使用 sgt；小于等于先计算“大于”，之后取反。
        case KOOPA_RBO_GT:
        case KOOPA_RBO_LE:
            instruction = "sgt";
            break;           
        case KOOPA_RBO_XOR:
            instruction = "xor";
            break;
        case KOOPA_RBO_SHL:
            instruction = "sll";
            break;
        case KOOPA_RBO_SHR:
            instruction = "srl";
            break;
        case KOOPA_RBO_SAR:
            instruction = "sra";
            break;
        default:
            throw std::logic_error("Unsupported binary operator");
    }    

    // 获取左右操作数所在的寄存器和结果寄存器
    auto lhs = GetOperand(binary.lhs, "t0", out, context);
    auto rhs = GetOperand(binary.rhs, "t1", out, context);
    // 提前释放完成最后一次使用的操作数寄存器
    context.reg_alloc.ReleaseAfter(value);
    auto dest = context.reg_alloc.Allocate(value, context.stack, out);
   
    out << "  " << instruction << " " << dest << ", " << lhs << ", " << rhs << '\n';

    if (binary.op == KOOPA_RBO_EQ || binary.op == KOOPA_RBO_GE || binary.op == KOOPA_RBO_LE) {
        out << "  seqz " << dest << ", " << dest << '\n';
    } else if (binary.op == KOOPA_RBO_NOT_EQ) {
        out << "  snez " << dest << ", " << dest << '\n';
    }
}

void Visit(const koopa_raw_load_t &load, koopa_raw_value_t value, std::ostream &out, RiscvContext &context) {
    // 局部变量直接通过栈偏移访问
    if (load.src->kind.tag == KOOPA_RVT_ALLOC) {
        // 尝试直接复用已有寄存器
        if (context.reg_alloc.ReuseLocal(load.src, value)) {
            return;
        }
        // 查询局部变量缓存
        auto cached = context.reg_alloc.LookupLocal(load.src);
        auto dest = context.reg_alloc.Allocate(value, context.stack, out);
        if (!cached.empty()) {
            // 缓存命中，直接使用寄存器中的值
            if (cached != dest) {
                out << "  mv " << dest << ", " << cached << '\n';
            }
        } else {
            // 缓存未命中，从栈中读取
            EmitStackLoad(dest, context.stack.GetOffset(load.src), out);
        }
        // 建立局部变量缓存
        context.reg_alloc.BindLocal(load.src, dest);
        return;
    }
    // 全局变量或计算得到的指针
    auto addr = GetOperand(load.src, "t0", out, context);
    // 提前释放完成最后一次使用的操作数寄存器
    context.reg_alloc.ReleaseAfter(value);
    auto dest = context.reg_alloc.Allocate(value, context.stack, out);
    out << "  lw " << dest << ", 0(" << addr << ")\n";
}

void Visit(const koopa_raw_store_t &store, std::ostream &out, RiscvContext &context) {
    // 获取需要写入的值
    auto src = GetOperand(store.value, "t0", out, context);
    // 局部变量直接通过栈偏移写入
    if (store.dest->kind.tag == KOOPA_RVT_ALLOC) {
        EmitStackStore(src, context.stack.GetOffset(store.dest), out);
         // 更新局部变量缓存
        context.reg_alloc.BindLocal(store.dest, src);
        return;
    }
    // 全局变量或计算得到的指针
    auto addr = GetOperand(store.dest, "t1", out, context);

    out << "  sw " << src << ", 0(" << addr << ")\n";

    // 间接写入可能修改被缓存的局部变量
    if (store.dest->kind.tag != KOOPA_RVT_GLOBAL_ALLOC) {
        context.reg_alloc.InvalidateLocals();
    }
}

void Visit(const koopa_raw_branch_t &branch, std::ostream &out, RiscvContext &context) {
    LoadValue(branch.cond, "t0", out, context);
    // 跳转前写回并清空缓存
    context.reg_alloc.Flush(context.stack, out);
    out << "  beqz t0, 1f\n";
    out << "  j " << JumpLabel(branch.true_bb, context) << '\n';
    out << "1:\n";
    out << "  j " << JumpLabel(branch.false_bb, context) << '\n';
}

void Visit(const koopa_raw_jump_t &jump, std::ostream &out, RiscvContext &context) {
    context.reg_alloc.Flush(context.stack, out);
    auto target = context.optimizer.JumpTarget(jump.target);
    if (target != context.next_bb) {
        out << "  j " << BlockLabel(target, context) << '\n';
    }
}

void Visit(const koopa_raw_call_t &call, std::ostream &out, RiscvContext &context) {
    // 调用前写回所有缓存
    context.reg_alloc.Flush(context.stack, out);
    // 将实参放到调用约定指定的位置。
    for (std::size_t i = 0; i < call.args.len; ++i) {
        auto arg = reinterpret_cast<koopa_raw_value_t>(call.args.buffer[i]);

        if (i < 8) {
            // 前八个参数放入 a0～a7。
            const auto reg = "a" + std::to_string(i);
            LoadValue(arg, reg, out, context);
        } else {
            // 第九个及之后的参数放入当前栈帧的传出参数区。
            LoadValue(arg, "t0", out, context);

            const int offset = static_cast<int>(i - 8) * 4;
            EmitStackStore("t0", offset, out);
        }
    }

    // 去掉 Koopa 函数名开头的 @。
    out << "  call " << (call.callee->name + 1) << '\n';
}

}  // namespace

void GenerateRiscv(const koopa_raw_program_t &raw, std::ostream &out) {
    RiscvContext context;
    Visit(raw, out, context);
}

