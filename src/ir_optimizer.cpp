#include "ir_optimizer.h"

#include <cstddef>
#include <vector>

namespace {

// 只有不传参、仅执行一条无条件跳转的块可以跳过。
koopa_raw_basic_block_t ForwardTarget(koopa_raw_basic_block_t bb) {
    if (bb->params.len != 0 || bb->insts.len != 1) {
        return nullptr;
    }
    auto inst = reinterpret_cast<koopa_raw_value_t>(bb->insts.buffer[0]);
    if (inst->kind.tag != KOOPA_RVT_JUMP) {
        return nullptr;
    }
    const auto &jump = inst->kind.data.jump;
    return jump.args.len == 0 ? jump.target : nullptr;
}

}  // namespace

void IROptimizer::Analyze(koopa_raw_function_t func) {
    targets.clear();
    std::vector<koopa_raw_basic_block_t> path;
    for (std::size_t i = 0; i < func->bbs.len; ++i) {
        auto bb = reinterpret_cast<koopa_raw_basic_block_t>(func->bbs.buffer[i]);
        path.clear();
        while (true) {
            // nullptr 表示当前路径上尚未解析完的块。再次遇到它说明有环。
            auto [it, inserted] = targets.emplace(bb, nullptr);
            if (!inserted) {
                bb = it->second;
                break;
            }
            path.push_back(bb);
            auto next = ForwardTarget(bb);
            if (!next) {
                break;
            }
            bb = next;
        }
        // 缓存整条路径的终点。遇到环则保留原有跳转。
        for (auto block : path) {
            targets[block] = bb ? bb : block;
        }
    }
}

koopa_raw_basic_block_t IROptimizer::JumpTarget(koopa_raw_basic_block_t bb) const {
    return targets.at(bb);
}
