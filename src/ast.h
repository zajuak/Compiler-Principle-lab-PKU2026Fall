#pragma once

#include <ostream>
#include <string>
#include <memory>
#include <cstddef>
#include <vector>
#include <unordered_map>

struct FunctionInfo {
    bool is_void = false;
    std::size_t param_count = 0;
};

struct Symbol {
    enum class Kind {
        Constant,
        Variable,
        Function,
        Array,          // 普通数组和常量数组
        ArrayParam      // 数组形参
    };

    Kind kind;
    int value = 0;          // 常量使用
    std::string address;    // 变量使用

    FunctionInfo function{};
    // 数组各维长度
    std::vector<int> dims{};
    // 是否为常量数组
    bool is_const_array = false;
};

struct LoopTargets {
    std::string continue_target;
    std::string break_target;
};

// 同一次 IR 生成共用临时值编号；每次 GenerateIR 都会创建新的上下文。
struct IRContext {
    std::size_t next_temp = 0;
    bool terminated = false;
    std::vector<std::unordered_map<std::string, Symbol>> scopes;
    std::size_t next_label = 0;
    std::vector<LoopTargets> loops;
    bool current_function_is_void = false;
    
    std::string NewTemp();
    void EnterScope();
    void ExitScope();
    void Declare(const std::string &name, const Symbol &symbol);
    const Symbol &Lookup(const std::string &name) const;
    std::string NewLabel(const std::string &prefix);
    void ResetFunctionState(bool is_void);
};

// 所有 AST 的基类
class BaseAST {
    public:
    virtual ~BaseAST() = default;
    void GenerateIR(std::ostream &out) const;
    virtual std::string GenerateIR(std::ostream &out, IRContext &context) const = 0;
    virtual int Calculate(const IRContext &context) const;
    //根据表达式结果生成条件跳转
    virtual void GenerateCond(std::ostream &out, IRContext &context, const std::string &true_label, const std::string &false_label) const;
};

// CompUnit 是 BaseAST
class CompUnitAST : public BaseAST {
    public:
    using BaseAST::GenerateIR;
    // 用智能指针管理对象
    std::vector<std::unique_ptr<BaseAST>> items;

    std::string GenerateIR(std::ostream &out, IRContext &context) const override;

};

// FuncDef 也是 BaseAST
class FuncDefAST : public BaseAST {
    public:
    using BaseAST::GenerateIR;
    std::unique_ptr<BaseAST> func_type;
    std::string ident;
    std::unique_ptr<BaseAST> block;
    std::vector<std::unique_ptr<BaseAST>> params;

    std::string GenerateIR(std::ostream &out, IRContext &context) const override;

};

// FuncType
class FuncTypeAST : public BaseAST {
    public:
    using BaseAST::GenerateIR;
    bool is_void = false;

    std::string GenerateIR(std::ostream &, IRContext &) const override;

};

class FuncFParamAST : public BaseAST {
public:
    using BaseAST::GenerateIR;
    std::string ident;
    // 是否为数组形参
    bool is_array = false;
    // 第一维之后的各维长度表达式
    std::vector<std::unique_ptr<BaseAST>> dims;

    std::string GenerateIR(std::ostream &out, IRContext &context) const override;
};

class CallExprAST : public BaseAST {
public:
    using BaseAST::GenerateIR;

    std::string ident;
    std::vector<std::unique_ptr<BaseAST>> args;

    std::string GenerateIR(std::ostream &out, IRContext &context) const override;
    int Calculate(const IRContext &context) const override;
};

// Block
class BlockAST  : public BaseAST{
    public:
    using BaseAST::GenerateIR;
    std::vector<std::unique_ptr<BaseAST>> items;

    std::string GenerateIR(std::ostream &out, IRContext &context) const override;

};

class StmtAST : public BaseAST{
    public :
    using BaseAST::GenerateIR;
    std::unique_ptr<BaseAST> exp;
    std::string GenerateIR(std::ostream &out, IRContext &context) const override;

};

class ExprStmtAST : public BaseAST {
public:
    using BaseAST::GenerateIR;
    // 为空表示单独的分号。
    std::unique_ptr<BaseAST> exp;
    std::string GenerateIR(std::ostream &out, IRContext &context) const override;
};

class VarDeclAST : public BaseAST {
public:
    using BaseAST::GenerateIR;
    std::vector<std::unique_ptr<BaseAST>> defs;
    std::string GenerateIR(std::ostream &out, IRContext &context) const override;
};

class VarDefAST : public BaseAST {
public:
    using BaseAST::GenerateIR;
    std::string ident;
    std::vector<std::unique_ptr<BaseAST>> dims;
    std::unique_ptr<BaseAST> init_val;
    std::string GenerateIR(std::ostream &out, IRContext &context) const override;
};

class InitListAST : public BaseAST {
public:
    using BaseAST::GenerateIR;
    std::vector<std::unique_ptr<BaseAST>> elements;

    std::string GenerateIR(std::ostream &out, IRContext &context) const override;
};

class ConstDeclAST : public BaseAST {
public:
    using BaseAST::GenerateIR;
    std::vector<std::unique_ptr<BaseAST>> defs;

    std::string GenerateIR(std::ostream &out, IRContext &context) const override;
};

class ConstDefAST : public BaseAST {
public:
    using BaseAST::GenerateIR;
    std::string ident;
    std::vector<std::unique_ptr<BaseAST>> dims;
    std::unique_ptr<BaseAST> init_val;

    std::string GenerateIR(std::ostream &out, IRContext &context) const override;
};

class LValAST : public BaseAST {
public:
    using BaseAST::GenerateIR;
    std::string ident;
    std::vector<std::unique_ptr<BaseAST>> indices;
    std::string GetAddress(std::ostream &out, IRContext &context) const;
    std::string GenerateIR(std::ostream &out, IRContext &context) const override;
    int Calculate(const IRContext &context) const override;
};

class AssignStmtAST : public BaseAST {
public:
    using BaseAST::GenerateIR;
    std::unique_ptr<LValAST> lval;
    std::unique_ptr<BaseAST> exp;
    std::string GenerateIR(std::ostream &out, IRContext &context) const override;
};

class NumAST : public BaseAST{
    public:
    using BaseAST::GenerateIR;
    int num;

    std::string GenerateIR(std::ostream &, IRContext &) const override;
    int Calculate(const IRContext &context) const override;
};

// 一元表达式：op 为 '+'、'-' 或 '!'，operand 可继续嵌套表达式。
class ExpAST : public BaseAST{
    public:
    using BaseAST::GenerateIR;
    char op ;
    std::unique_ptr<BaseAST> operand;

    std::string GenerateIR(std::ostream &out, IRContext &context) const override;
    int Calculate(const IRContext &context) const override;
        virtual void GenerateCond(std::ostream &out, IRContext &context, const std::string &true_label, const std::string &false_label) const override;
};

class BinaryAST : public BaseAST{
    public:
    using BaseAST::GenerateIR;
    std::string op;
    std::unique_ptr<BaseAST> lhs;
    std::unique_ptr<BaseAST> rhs;

    std::string GenerateIR(std::ostream &out, IRContext &context) const override;
    int Calculate(const IRContext &context) const override;   
        virtual void GenerateCond(std::ostream &out, IRContext &context, const std::string &true_label, const std::string &false_label) const override;
};

class IfStmtAST : public BaseAST {
public:
    using BaseAST::GenerateIR;
    std::unique_ptr<BaseAST> condition;
    std::unique_ptr<BaseAST> then_stmt;
    std::unique_ptr<BaseAST> else_stmt;

    std::string GenerateIR(std::ostream &out, IRContext &context) const override;
};

class WhileStmtAST : public BaseAST {
public:
    using BaseAST::GenerateIR;
    std::unique_ptr<BaseAST> condition;
    std::unique_ptr<BaseAST> body;

    std::string GenerateIR(std::ostream &out, IRContext &context) const override;
};

class BreakStmtAST : public BaseAST {
public:
    using BaseAST::GenerateIR;

    std::string GenerateIR(std::ostream &out, IRContext &context) const override;
};

class ContinueStmtAST : public BaseAST {
public:
    using BaseAST::GenerateIR;

    std::string GenerateIR(std::ostream &out, IRContext &context) const override;
};

