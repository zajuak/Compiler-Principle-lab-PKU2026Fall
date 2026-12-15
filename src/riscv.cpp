#include "riscv.h"
#include "stack_frame.h"

#include <cstddef>
#include <string>
#include <stdexcept>

namespace {

struct RiscvContext {
    StackFrame stack;
    std::string function_name;
};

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
        case KOOPA_RVT_GET_ELEM_PTR:
            EmitStackLoad(reg, context.stack.GetOffset(value), out);
            break;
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
    }
}

// 计算指针偏移
void EmitPointerOffset(koopa_raw_value_t src, koopa_raw_value_t index, int stride, std::ostream &out, RiscvContext &context) {
    // t0 保存基地址
    LoadValue(src, "t0", out, context);
    // t1 保存下标
    LoadValue(index, "t1", out, context);
    // t2 保存步长
    out << "  li t2, " << stride << '\n';
    // 计算字节偏移量
    out << "  mul t1, t1, t2\n";
    // 计算最终地址
    out << "  add t0, t0, t1\n";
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

//生成汇编标签
std::string BlockLabel(koopa_raw_basic_block_t bb, const RiscvContext &context) {
    return ".L" + context.function_name + "_" + std::string(bb->name + 1);
}

// 提前声明所有重载，供下面的 Visit 函数相互调用。
void Visit(const koopa_raw_program_t &program, std::ostream &out, RiscvContext &context);
void Visit(const koopa_raw_slice_t &slice, std::ostream &out, RiscvContext &context);
void Visit(const koopa_raw_function_t &func, std::ostream &out, RiscvContext &context);
void Visit(const koopa_raw_basic_block_t &bb, std::ostream &out, RiscvContext &context);
void Visit(const koopa_raw_value_t &value, std::ostream &out, RiscvContext &context);
void Visit(const koopa_raw_return_t &ret, std::ostream &out, RiscvContext &context);
void Visit(const koopa_raw_binary_t &binary, std::ostream &out, RiscvContext &context);
void Visit(const koopa_raw_load_t &load, std::ostream &out, RiscvContext &context);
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
    out << BlockLabel(bb, context) << ":\n";
    Visit(bb->insts, out, context);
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
            Visit(kind.data.load, out, context);
            EmitStackStore("t0", context.stack.GetOffset(value), out);
            break;
        case KOOPA_RVT_STORE:
            Visit(kind.data.store, out, context);
            break;
        case KOOPA_RVT_RETURN:
            Visit(kind.data.ret, out, context);
            break;
        case KOOPA_RVT_BINARY:
            Visit(kind.data.binary, out, context);
            EmitStackStore("t0", context.stack.GetOffset(value), out);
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
                EmitStackStore("a0", context.stack.GetOffset(value), out);
            }
            break;

        case KOOPA_RVT_GET_ELEM_PTR:{ 
            const auto &gep = kind.data.get_elem_ptr;
            // 计算每个元素占用的字节数
            const int stride = GetTypeSize(value->ty->data.pointer.base);
            EmitPointerOffset(gep.src, gep.index, stride, out, context);
            // 保存计算得到的指针
            EmitStackStore("t0", context.stack.GetOffset(value), out);
            break;
        }

        case KOOPA_RVT_GET_PTR: {
            const auto &gp = kind.data.get_ptr;
            const int stride = GetTypeSize(value->ty->data.pointer.base);
            EmitPointerOffset(gp.src, gp.index, stride, out, context);
            // 保存计算得到的指针
            EmitStackStore("t0", context.stack.GetOffset(value), out);
            break;
        }
           
        default:
            break;
    }
}

// 访问返回指令
void Visit(const koopa_raw_return_t &ret, std::ostream &out, RiscvContext &context) {
    if (ret.value != nullptr) {
        LoadValue(ret.value, "a0", out, context);
    }
    // 此时 sp 仍指向当前函数的栈帧。
    if (context.stack.HasCall()) {
        EmitStackLoad("ra", context.stack.GetRaOffset(), out);
    }
    EmitStackAdjust(context.stack.GetSize(), out);
    out << "  ret\n";
}

// 访问二元运算结果
void Visit(const koopa_raw_binary_t &binary, std::ostream &out, RiscvContext &context){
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
    }    

    LoadValue(binary.lhs, "t0", out, context);
    LoadValue(binary.rhs, "t1", out, context);

    out << "  " << instruction << " t0, t0, t1\n";

    if (binary.op == KOOPA_RBO_EQ ||
        binary.op == KOOPA_RBO_GE ||
        binary.op == KOOPA_RBO_LE) {
        out << "  seqz t0, t0\n";
    } else if (binary.op == KOOPA_RBO_NOT_EQ) {
        out << "  snez t0, t0\n";
    }
}

void Visit(const koopa_raw_load_t &load, std::ostream &out, RiscvContext &context) {
    // 获取源地址
    LoadValue(load.src, "t0", out, context);
    // 读取地址中的内容
    out << "  lw t0, 0(t0)\n";
}

void Visit(const koopa_raw_store_t &store, std::ostream &out, RiscvContext &context) {
    // 读取要写入的值。
    LoadValue(store.value, "t0", out, context);
    // 获取目标地址
    LoadValue(store.dest, "t1", out, context);

    // 将值写入目标地址
    out << "  sw t0, 0(t1)\n";
}

void Visit(const koopa_raw_branch_t &branch, std::ostream &out, RiscvContext &context) {
    LoadValue(branch.cond, "t0", out, context);
    out << "  beqz t0, 1f\n";
    out << "  tail " << BlockLabel(branch.true_bb, context) << '\n';
    out << "1:\n";
    out << "  tail " << BlockLabel(branch.false_bb, context) << '\n';
}

void Visit(const koopa_raw_jump_t &jump, std::ostream &out, RiscvContext &context) {
    out << "  tail "<< BlockLabel(jump.target, context) << '\n';
}

void Visit(const koopa_raw_call_t &call, std::ostream &out, RiscvContext &context) {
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

