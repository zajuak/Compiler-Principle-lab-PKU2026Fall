#include "ast.h"
#include "sysy_library.h"
#include "array.h"

#include <cstdint>
#include <charconv>
#include <optional>
#include <limits>
#include <stdexcept>

// 尝试将 IR 操作数解析为整数常量
std::optional<int> TryGetConstant(const std::string &value) {
    if (value.empty()) {
        return std::nullopt;
    }
    int result;
    const auto begin = value.data();
    const auto end = begin + value.size();
    auto [ptr, ec] = std::from_chars(begin, end, result);
    if (ec == std::errc{} && ptr == end) {
        return result;
    }
    return std::nullopt;
}

std::string IRContext::NewTemp() {
    return "%" + std::to_string(next_temp++);
}
void IRContext::EnterScope() {
    scopes.emplace_back();
}
void IRContext::ExitScope() {
    scopes.pop_back();
}
void IRContext::Declare(const std::string &name, const Symbol &symbol) {
    auto &current = scopes.back();
    if (!current.emplace(name, symbol).second) {
        throw std::runtime_error("Duplicate definition: " + name);
    }
}
const Symbol &IRContext::Lookup(const std::string &name) const {
    for (auto scope = scopes.rbegin(); scope != scopes.rend(); ++scope) {
        const auto it = scope->find(name);
        if (it != scope->end()) {
            return it->second;
        }
    }
    throw std::runtime_error("Undefined identifier: " + name);
}
std::string IRContext::NewLabel(const std::string &prefix) {
    return "%" + prefix + "_" + std::to_string(next_label++);
}

void IRContext::ResetFunctionState(bool is_void) {
    next_temp = 0;
    next_label = 0;
    terminated = false;
    loops.clear();
    current_function_is_void = is_void;
}

void BaseAST::GenerateIR(std::ostream &out) const {
    IRContext context;
    GenerateIR(out, context);
}
int BaseAST::Calculate(const IRContext &) const {
    return 0;
}

void BaseAST::GenerateCond(std::ostream &out, IRContext &context, const std::string &true_label, const std::string &false_label) const {
    // 生成普通表达式
    const auto value = GenerateIR(out, context);
    // 尝试判断是否为常量
    auto constant = TryGetConstant(value);
    if (constant) {
        // 常量条件直接无条件跳转
        out << "  jump " << (*constant != 0 ? true_label : false_label) << '\n';
    } else {
        // 普通条件生成条件跳转
        out << "  br " << value << ", " << true_label << ", " << false_label << '\n';
    }
    context.terminated = true;
}

std::string CompUnitAST::GenerateIR(std::ostream &out, IRContext &context) const {
    context = IRContext{};

    // 整个编译单元共享一个全局作用域。
    context.EnterScope();
    // 声明库函数
    InitSysYLibrary(out, context);
    for (const auto &item : items) {
        item->GenerateIR(out, context);
    }

    context.ExitScope();
    return "";
}

std::string FuncDefAST::GenerateIR(std::ostream &out, IRContext &context) const {
    const auto *type_node = static_cast<const FuncTypeAST*>(func_type.get());
    context.ResetFunctionState(type_node->is_void);

    // 先登记函数，让函数体能够递归调用自己。
    Symbol symbol{};
    symbol.kind = Symbol::Kind::Function;
    symbol.function = FunctionInfo{type_node->is_void, params.size()};
    context.Declare(ident, symbol);

    // 为传入的形参值生成 IR 名称。
    // 保存形参的 IR 名称、类型和维度
    std::vector<std::string> param_values;
    std::vector<std::string> param_types;
    std::vector<std::vector<int>> param_dims;

    for (const auto &param : params) {
        const auto *node = static_cast<const FuncFParamAST *>(param.get());
        // 生成形参的 IR 名称
        param_values.push_back(context.NewTemp());
        // 计算形参维度
        const auto dimensions = CalculateDims(node->dims, context);
        param_dims.push_back(dimensions);
        // 构造形参类型
        if (node->is_array) {
            param_types.push_back("*" + GetArrayType(dimensions));
        } else {
            param_types.push_back("i32");
        }
    }

    out << "fun @" << ident << "(";
    for (std::size_t i = 0; i < params.size(); ++i) {
        if (i != 0) {
            out << ", ";
        }
        out << param_values[i] << ": " << param_types[i];
    }
    out<< ")";

    const auto type = func_type->GenerateIR(out, context);
    if (!type.empty()) {
        out << ": " << type;
    }
    out << " {\n%entry:\n";

    // 为形参建立作用域。
    context.EnterScope();
 
    for (std::size_t i = 0; i < params.size(); ++i) {
        const auto *node = static_cast<const FuncFParamAST *>(params[i].get());
        const auto address = context.NewTemp();

        // 根据参数类型分配空间
            out << "  " << address << " = alloc " << param_types[i] << '\n';
            // 保存传入的参数值
            out << "  store " << param_values[i] << ", " << address << '\n';

            // 登记形参
            Symbol param_symbol{};
            param_symbol.address = address;

            if (node->is_array) {
                param_symbol.kind = Symbol::Kind::ArrayParam;
                param_symbol.dims = param_dims[i];
            } else {
                param_symbol.kind = Symbol::Kind::Variable;
            }
            context.Declare(node->ident, param_symbol);
    }
 
    block->GenerateIR(out, context);

    // 为没有显式返回的路径补终结指令。
    if (!context.terminated) {
        out << (type_node->is_void ? "  ret\n" : "  ret 0\n");
        context.terminated = true;
    }

    context.ExitScope();
    out << "}\n";
    return "";
}

std::string FuncTypeAST::GenerateIR(std::ostream &, IRContext &) const {
    return is_void ? "" : "i32";
}

std::string FuncFParamAST::GenerateIR(std::ostream &, IRContext &) const {

    return ident;
}

std::string CallExprAST::GenerateIR(std::ostream &out, IRContext &context) const {
    const auto &symbol = context.Lookup(ident);
    const auto function = symbol.function;

    // 先生成所有实参，收集各自的结果操作数。
    std::vector<std::string> arg_values;
    arg_values.reserve(args.size());

    for (const auto &arg : args) {
        const auto value = arg->GenerateIR(out, context);
        arg_values.push_back(value);
    }

    // int 调用产生结果，void 调用不产生结果。
    std::string result;
    if (!function.is_void) {
        result = context.NewTemp();
    }

    out << "  ";

    if (!result.empty()) {
        out << result << " = ";
    }

    out << "call @" << ident << "(";

    for (std::size_t i = 0; i < arg_values.size(); ++i) {
        if (i != 0) {
            out << ", ";
        }
        out << arg_values[i];
    }

    out << ")\n";

    return result;
}

int CallExprAST::Calculate(const IRContext &) const {
    throw std::logic_error("Function call is not a constant expression");
}

std::string BlockAST::GenerateIR(std::ostream &out, IRContext &context) const {
    context.EnterScope();
    for (const auto &item : items){
        if (context.terminated) break;
        item->GenerateIR(out, context);
    }
    context.ExitScope();
    return "";
}

std::string StmtAST::GenerateIR(std::ostream &out, IRContext &context) const {
    if (context.current_function_is_void) {
        out << "  ret\n";
    } else {
        const auto value = exp->GenerateIR(out, context);
        out << "  ret " << value << "\n";
    }
    context.terminated = true;
    return "";
}

std::string ExprStmtAST::GenerateIR(std::ostream &out, IRContext &context) const {
    if (exp != nullptr) {
        exp->GenerateIR(out, context);
    }
    return "";
}

std::string VarDeclAST::GenerateIR(std::ostream &out, IRContext &context) const {
    for (const auto &def : defs) {
        def->GenerateIR(out, context);
    }
    return "";
}

std::string VarDefAST::GenerateIR(std::ostream &out, IRContext &context) const {
    // 数组变量
    if (!dims.empty()) {
        const auto dimensions = CalculateDims(dims, context);
        GenerateArrayIR(out, context, ident, dimensions, init_val.get(), false);
        return "";
    }
    //全局变量
    if (context.scopes.size() == 1) {
        // 全局变量使用全局名称。
        const auto address = "@" + ident;

        // 全局初始化表达式必须在编译期计算。
        int value;
        if (init_val != nullptr) {
            value = init_val->Calculate(context);
        } else {
            value = 0;
        }

        context.Declare(ident, Symbol{Symbol::Kind::Variable, 0, address});

        out << "global " << address << " = alloc i32, ";

        if (init_val != nullptr) {
            out << value;
        } else {
            out << "zeroinit";
        }
        out << '\n';
        return "";
    }

    // 局部变量
    // 为变量的存储位置生成唯一的 IR 名称。
    const auto address = context.NewTemp();
    out << "  " << address << " = alloc i32\n";

    // 将变量名与存储地址关联。
    context.Declare(ident, Symbol{Symbol::Kind::Variable, 0, address});

    // 有初始化表达式时，计算并写入。
    if (init_val != nullptr) {
        const auto value = init_val->GenerateIR(out, context);
        out << "  store " << value << ", " << address << '\n';
    }

    return "";
}

std::string InitListAST::GenerateIR(std::ostream &, IRContext &) const {
    throw std::logic_error("Initializer list cannot generate IR independently");
}

std::string ConstDeclAST::GenerateIR(std::ostream &out, IRContext &context) const {
    for (const auto &def : defs) {
        def->GenerateIR(out, context);
    }
    return "";
}

std::string ConstDefAST::GenerateIR(std::ostream &out, IRContext &context) const {
    // 常量数组
    if (!dims.empty()) {
        const auto dimensions = CalculateDims(dims, context);
        GenerateArrayIR(out, context, ident, dimensions, init_val.get(), true);
        return "";
    }
    // 普通常量整数
    const auto value = init_val->Calculate(context);
    context.Declare(ident, Symbol{Symbol::Kind::Constant, value, ""});
    return "";
}

std::string LValAST::GenerateIR(std::ostream &out, IRContext &context) const {
    const auto &symbol = context.Lookup(ident);
    if (symbol.kind == Symbol::Kind::Constant) {
        return std::to_string(symbol.value);
    }
    // 计算地址
    const auto address = GetAddress(out, context);

    // 处理数组
    if (symbol.kind == Symbol::Kind::Array || symbol.kind == Symbol::Kind::ArrayParam) {
        // 数组形参省略了第一维
        const std::size_t dimension = symbol.dims.size() + (symbol.kind == Symbol::Kind::ArrayParam ? 1 : 0);
        // 下标不足，仍然是数组
        if (indices.size() < dimension) {
            // 数组形参本身已经是指针
            if (symbol.kind == Symbol::Kind::ArrayParam && indices.empty()) {
                return address;
            }
            // 数组退化为指向首元素的指针
            const auto ptr = context.NewTemp();

            out << "  " << ptr << " = getelemptr " << address << ", 0\n";
            return ptr;
        }
    }

    // 普通变量或者完整寻址的数组元素
    const auto result = context.NewTemp();
    out << "  " << result << " = load " << address << '\n';
    return result;
}
int LValAST::Calculate(const IRContext &context) const {
    const auto &it = context.Lookup(ident);
    return it.value;
}
std::string LValAST::GetAddress(std::ostream &out, IRContext &context) const {
    const auto &symbol = context.Lookup(ident);
    // 普通整数变量
    if (symbol.kind == Symbol::Kind::Variable) {
        return symbol.address;
    }
    std::string address = symbol.address;
    // 数组形参需要先取出保存的指针
    if (symbol.kind == Symbol::Kind::ArrayParam) {
        const auto ptr = context.NewTemp();
        out << "  " << ptr << " = load " << address << '\n';
        address = ptr;
    }

    // 逐维计算地址
    for (std::size_t i = 0; i < indices.size(); ++i) {
        const auto index = indices[i]->GenerateIR(out, context);
        const auto ptr = context.NewTemp();

        if (symbol.kind == Symbol::Kind::ArrayParam && i == 0) {
            out << "  " << ptr << " = getptr " << address << ", " << index << '\n';
        } else {
            out << "  " << ptr << " = getelemptr " << address << ", " << index << '\n';
        }

        address = ptr;
    }

    return address;
}

std::string AssignStmtAST::GenerateIR(std::ostream &out, IRContext &context) const {
    const auto address = lval->GetAddress(out, context);
    const auto value = exp->GenerateIR(out, context);
    out << "  store " << value << ", " << address << '\n';
    return "";
}

std::string NumAST::GenerateIR(std::ostream &, IRContext &) const {
    return std::to_string(num);
}
int NumAST::Calculate(const IRContext &) const {
    return num;
}

std::string ExpAST::GenerateIR(std::ostream &out, IRContext &context) const {
    const auto value = operand->GenerateIR(out, context);
    if (op == '+') {
        return value;
    }
    // 尝试常量折叠
    auto constant = TryGetConstant(value);
       if (constant) {
        switch (op) {
            case '-':
                if (*constant != std::numeric_limits<int>::min()) {
                    return std::to_string(-*constant);
                }
                break;
            case '!':
                return std::to_string(*constant == 0);
        }
    }
    //无法折叠
    const auto result = context.NewTemp();
    switch (op) {
        case '-':
            out << "  " << result << " = sub 0, " << value << '\n';
            break;
        case '!':
            out << "  " << result << " = eq " << value << ", 0\n";
            break;
        default:
            return "";
    }
    return result;
}

int ExpAST::Calculate(const IRContext &context) const {
    const auto value = operand->Calculate(context);
    switch (op) {
        case '+':
            return value;
        case '-':
            return static_cast<int>(-static_cast<std::int64_t>(value));
        case '!':
            return value == 0;
        default:
            return 0;
    }
}

void ExpAST::GenerateCond(std::ostream &out, IRContext &context, const std::string &true_label, const std::string &false_label) const {
    // 逻辑非：交换真假跳转目标
    if (op == '!') {
        operand->GenerateCond(out, context, false_label, true_label);
        return;
    }
    // 一元正号不影响真假
    if (op == '+') {
        operand->GenerateCond(out, context, true_label, false_label);
        return;
    }
    BaseAST::GenerateCond(out, context, true_label, false_label);
}

// 尝试计算二元常量表达式
std::optional<int> FoldBinary(const std::string &op, int lhs, int rhs) {
    const std::int64_t left = lhs;
    const std::int64_t right = rhs;

    std::int64_t result;

    // 算术运算
    if (op == "+")      result = left + right;
    else if (op == "-") result = left - right;
    else if (op == "*") result = left * right;
    else if (op == "/") {
        if (right == 0) return std::nullopt;
        result = left / right;
    }
    else if (op == "%") {
        if (right == 0) return std::nullopt;
        result = left % right;
    }
    // 比较运算
    else if (op == "<")  return left < right;
    else if (op == ">")  return left > right;
    else if (op == "<=") return left <= right;
    else if (op == ">=") return left >= right;
    else if (op == "==") return left == right;
    else if (op == "!=") return left != right;
    else                 return std::nullopt;

    // 超出 i32 范围时保留原来的计算
    if (result < std::numeric_limits<int>::min() || result > std::numeric_limits<int>::max()) {
        return std::nullopt;
    }
    return static_cast<int>(result);
}

std::string BinaryAST::GenerateIR(std::ostream &out, IRContext &context) const {
    if (op == "&&" || op == "||") {
        const bool is_and = (op == "&&");

        // 为整个逻辑表达式的结果安排临时存储。
        const auto result_address = context.NewTemp();
        out << "  " << result_address << " = alloc i32\n";

        // && 的默认结果为 0，|| 的默认结果为 1。
        out << "  store " << (is_and ? 0 : 1) << ", " << result_address << '\n';

        const auto left = lhs->GenerateIR(out, context);

        const auto rhs_label = context.NewLabel("logic_rhs");
        const auto end_label = context.NewLabel("logic_end");

        if (is_and) {
            // 左侧为真才需要计算右侧。
            out << "  br " << left << ", " << rhs_label << ", " << end_label << '\n';
        } else {
            // 左侧为假才需要计算右侧。
            out << "  br " << left << ", " << end_label << ", " << rhs_label << '\n';
        }
        context.terminated = true;

        // 右侧表达式的指令放在这个基本块中。
        out << '\n' << rhs_label << ":\n";
        context.terminated = false;

        const auto right = rhs->GenerateIR(out, context);

        // 将右侧结果规范化为 0 或 1。
        const auto right_bool = context.NewTemp();
        out << "  " << right_bool << " = ne " << right << ", 0\n";
        out << "  store " << right_bool << ", " << result_address << '\n';
        out << "  jump " << end_label << '\n';
        context.terminated = true;

        // 两条路径在这里汇合，读取最终结果。
        out << '\n' << end_label << ":\n";
        context.terminated = false;

        const auto result = context.NewTemp();
        out << "  " << result << " = load " << result_address << '\n';
        return result;
    }

    const auto left = lhs ->GenerateIR(out,context);
    const auto right = rhs ->GenerateIR(out,context);

    // 尝试获取左右操作数的常量值
    auto left_const = TryGetConstant(left);
    auto right_const = TryGetConstant(right);
    // 两个操作数均为常量
    if (left_const && right_const) {
        auto result = FoldBinary(op, *left_const, *right_const);
        if (result)     return std::to_string(*result);
    }

    const char *instruction;
    if (op == "+") {
        instruction = "add";
    } else if (op == "-") {
        instruction = "sub";
    } else if (op == "*") {
        instruction = "mul";
    } else if (op == "/") {
        instruction = "div";
    } else if (op == "%") {
        instruction = "mod";
    } else if (op == "<") {
        instruction = "lt";
    } else if (op == ">") {
        instruction = "gt";
    } else if (op == "<=") {
        instruction = "le";
    } else if (op == ">=") {
        instruction = "ge";
    } else if (op == "==") {
        instruction = "eq";
    } else if (op == "!=") {
        instruction = "ne";
    } else {
        return "";
    }

    const auto result = context.NewTemp();
    out << "  " << result << " = " << instruction<< " " << left << ", " << right << '\n';

    return result;
}
int BinaryAST::Calculate(const IRContext &context) const {
    const std::int64_t left = lhs->Calculate(context);

    if (op == "&&") {
        return left != 0 && rhs->Calculate(context) != 0;
    }
    if (op == "||") {
        return left != 0 || rhs->Calculate(context) != 0;
    }

    const std::int64_t right = rhs->Calculate(context);

    if (op == "+") {
        return static_cast<int>(left + right);
    }
    if (op == "-") {
        return static_cast<int>(left - right);
    }
    if (op == "*") {
        return static_cast<int>(left * right);
    }

    if (op == "/") {
        return static_cast<int>(left / right);
    }
    if (op == "%") {
        return static_cast<int>(left % right);
    }

    if (op == "<")  return left < right;
    if (op == ">")  return left > right;
    if (op == "<=") return left <= right;
    if (op == ">=") return left >= right;
    if (op == "==") return left == right;
    if (op == "!=") return left != right;

    return 0;
}

void BinaryAST::GenerateCond(std::ostream &out, IRContext &context, const std::string &true_label, const std::string &false_label) const {
    // 逻辑与
    if (op == "&&") {
        const auto rhs_label = context.NewLabel("and_rhs");
        // 左侧成立才计算右侧
        lhs->GenerateCond( out, context, rhs_label, false_label);
        // 生成右侧基本块
        out << '\n' << rhs_label << ":\n";
        context.terminated = false;
        rhs->GenerateCond(out, context, true_label, false_label);
        return;
    }
    // 逻辑或
    if (op == "||") {
        const auto rhs_label = context.NewLabel("or_rhs");
        // 左侧不成立才计算右侧
        lhs->GenerateCond(out, context, true_label, rhs_label);
        // 生成右侧基本块
        out << '\n' << rhs_label << ":\n";
        context.terminated = false;
        rhs->GenerateCond( out, context, true_label, false_label);
        return;
    }
    // 其他二元表达式使用默认处理方式
    BaseAST::GenerateCond(out, context, true_label, false_label);
}

std::string IfStmtAST::GenerateIR(std::ostream &out, IRContext &context) const {
    const auto then_label = context.NewLabel("then");
    const auto else_label = context.NewLabel("else");
    const auto end_label = context.NewLabel("end");

    // 直接生成条件控制流
    condition->GenerateCond(out, context, then_label, else_stmt ? else_label : end_label);
    context.terminated = true;

    // 没有 else 时，假分支一定需要汇合块。
    bool need_end = (else_stmt == nullptr);

    // 生成成立分支。
    out << '\n' << then_label << ":\n";
    context.terminated = false;
    then_stmt->GenerateIR(out, context);

    if (!context.terminated) {
        out << "  jump " << end_label << '\n';
        context.terminated = true;
        need_end = true;
    }

    // 生成不成立分支。
    if (else_stmt != nullptr) {
        out << '\n' << else_label << ":\n";
        context.terminated = false;
        else_stmt->GenerateIR(out, context);

        if (!context.terminated) {
            out << "  jump " << end_label << '\n';
            context.terminated = true;
            need_end = true;
        }
    }

    // 仅在确实存在后续路径时生成汇合块。
    if (need_end) {
        out << '\n' << end_label << ":\n";
        context.terminated = false;
    }

    return "";
}

std::string WhileStmtAST::GenerateIR(std::ostream &out, IRContext &context) const {
    const auto condition_label = context.NewLabel("while_cond");
    const auto body_label = context.NewLabel("while_body");
    const auto end_label = context.NewLabel("while_end");

    // 从当前块进入条件块。
    out << "  jump " << condition_label << '\n';
    context.terminated = true;

    // 每轮都从这里重新计算条件。
    out << '\n' << condition_label << ":\n";
    context.terminated = false;

    condition->GenerateCond(out, context, body_label, end_label);
    context.terminated = true;

    // 生成循环体，记录当前循环的跳转目标。
    out << '\n' << body_label << ":\n";
    context.terminated = false;

    context.loops.push_back({condition_label, end_label});
    body->GenerateIR(out, context);
    context.loops.pop_back();

    // 正常执行完循环体，回到条件块。
    if (!context.terminated) {
        out << "  jump " << condition_label << '\n';
        context.terminated = true;
    }

    // 循环结束后继续执行。
    out << '\n' << end_label << ":\n";
    context.terminated = false;

    return "";
}

std::string BreakStmtAST::GenerateIR(std::ostream &out, IRContext &context) const {
    if (context.loops.empty()) {
        throw std::runtime_error("break outside loop");
    }
    out << "  jump " << context.loops.back().break_target << '\n';
    context.terminated = true;
    return "";
}

std::string ContinueStmtAST::GenerateIR(std::ostream &out, IRContext &context) const {
    if (context.loops.empty()) {
        throw std::runtime_error("continue outside loop");
    }
    out << "  jump " << context.loops.back().continue_target << '\n';
    context.terminated = true;
    return "";
}