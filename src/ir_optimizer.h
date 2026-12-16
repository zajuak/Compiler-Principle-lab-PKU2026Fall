#pragma once

#include <unordered_map>
#include "koopa.h"

// 每个函数单独分析，保留原始 Koopa IR 和基本块定义。
class IROptimizer {
public:
    void Analyze(koopa_raw_function_t func);
    koopa_raw_basic_block_t JumpTarget(koopa_raw_basic_block_t bb) const;

private:
    std::unordered_map<koopa_raw_basic_block_t, koopa_raw_basic_block_t> targets;
};
