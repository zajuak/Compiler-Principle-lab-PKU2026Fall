#include "array.h"
#include "ast.h"

#include <stdexcept>

std::vector<int> CalculateDims(const std::vector<std::unique_ptr<BaseAST>> &dims, const IRContext &context) {
    std::vector<int> result;
    result.reserve(dims.size());
    for (const auto &dim : dims) {
        result.push_back(dim->Calculate(context));
    }
    return result;
}

std::string GetArrayType(const std::vector<int> &dims) {
    std::string type = "i32";
    for (auto it = dims.rbegin(); it != dims.rend(); ++it) {
        type = "[" + type + ", " + std::to_string(*it) + "]";
    }
    return type;
}

std::size_t GetArraySize(const std::vector<int> &dims) {
    std::size_t size = 1;
    for (int dim : dims) {
        size *= dim;
    }
    return size;
}

namespace {

void FillInitList(const InitListAST &init, const std::vector<std::size_t> &sizes, std::size_t depth, std::size_t start, std::vector<const BaseAST *> &result) {
    // 当前初始化列表负责的区间
    std::size_t pos = start;
    const std::size_t end = start + sizes[depth];
    for (const auto &element : init.elements) {
        if (pos >= end) {
            throw std::logic_error("Too many initializers");
        }
        // 判断当前元素是否为嵌套初始化列表
        const auto *sub_list = dynamic_cast<const InitListAST *>(element.get());
        if (sub_list == nullptr) {
            // 普通表达式，直接占用一个位置
            result[pos++] = element.get();
        } else {
            // 寻找当前能够对齐的最大子数组
            std::size_t next_depth = depth + 1;
            while (next_depth < sizes.size() - 1 && (pos - start) % sizes[next_depth] != 0) {
                ++next_depth;
            }
            if (next_depth >= sizes.size() - 1) {
                throw std::logic_error("Invalid initializer alignment");
            }
            // 递归填充子数组
            FillInitList( *sub_list, sizes, next_depth, pos, result);
            // 跳过整个子数组，包括隐式补零的部分
            pos += sizes[next_depth];
        }
    }
}

//全局数组初始化
void EmitGlobalInit(std::ostream &out, const IRContext &context, const std::vector<int> &dims, const std::vector<const BaseAST *> &values, std::size_t depth, std::size_t &pos) {
    // 到达整数元素
    if (depth == dims.size()) {
        const auto *value = values[pos++];
        if (value == nullptr) {
            out << 0;
        } else {
            out << value->Calculate(context);
        }
        return;
    }
    // 当前层是数组
    out << "{";
    for (int i = 0; i < dims[depth]; ++i) {
        if (i != 0) {
            out << ", ";
        }
        EmitGlobalInit(out, context, dims, values, depth + 1, pos);
    }
    out << "}";
}

//局部数组初始化
void EmitLocalInit(std::ostream &out, IRContext &context, const std::vector<int> &dims, const std::vector<const BaseAST *> &values, std::size_t depth, std::size_t &pos, const std::string &address, bool is_const) {
    // 到达整数元素
    if (depth == dims.size()) {
        const auto *element = values[pos++];
        std::string value;
        if (element == nullptr) {
            value = "0";
        } else if (is_const) {
            value = std::to_string(
                element->Calculate(context));
        } else {
            value = element->GenerateIR(out, context);
        }
        out << "  store " << value << ", " << address << '\n';
        return;
    }

    // 依次计算当前维度中每个元素的地址
    for (int i = 0; i < dims[depth]; ++i) {
        const auto ptr = context.NewTemp();
        out << "  " << ptr << " = getelemptr " << address << ", " << i << '\n';
        EmitLocalInit(out, context, dims, values, depth + 1, pos, ptr, is_const);
    }
}
}  // namespace

std::vector<const BaseAST *> FlattenInitList(const InitListAST &init, const std::vector<int> &dims) {
    // 计算每一层子数组的元素数量
    std::vector<std::size_t> sizes(dims.size() + 1, 1);
    for (std::size_t i = dims.size(); i > 0; --i) {
        sizes[i - 1] = sizes[i] * dims[i - 1];
    }
    // 默认所有元素均为隐式的 0
    std::vector<const BaseAST *> result(sizes[0], nullptr);
    if (sizes[0] == 0) {
        return result;
    }
    // 从最外层初始化列表开始递归
    FillInitList(init, sizes, 0, 0, result);
    return result;
}

void GenerateArrayIR(std::ostream &out, IRContext &context, const std::string &ident, const std::vector<int> &dims, const BaseAST *init_val, bool is_const) {
    const bool is_global = context.scopes.size() == 1;
    // 构造数组类型
    const auto type = GetArrayType(dims);
    // 确定数组地址
    const auto address = is_global ? "@" + ident : context.NewTemp();
    // 登记数组符号
    Symbol symbol{};
    symbol.kind = Symbol::Kind::Array;
    symbol.address = address;
    symbol.dims = dims;
    symbol.is_const_array = is_const;

    context.Declare(ident, symbol);

    // 没有指定初始化列表
    if (init_val == nullptr) {
        if (is_global) {
            out << "global " << address << " = alloc " << type << ", zeroinit\n";
        } else {
            out << "  " << address << " = alloc " << type << '\n';
        }
        return;
    }
    // 取得初始化列表
    const auto *init = dynamic_cast<const InitListAST *>(init_val);
    if (init == nullptr) {
        throw std::logic_error( "Expected array initializer list");
    }

    // 展开初始化列表并补零
    const auto values = FlattenInitList(*init, dims);
    std::size_t pos = 0;
    if (is_global) {
        out << "global " << address << " = alloc " << type << ", ";
        EmitGlobalInit(out, context, dims, values, 0, pos);
        out << '\n';
    } else {
        out << "  " << address << " = alloc " << type << '\n';
        EmitLocalInit(out, context, dims, values, 0, pos, address, is_const);
    }
}