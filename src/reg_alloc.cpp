#include "reg_alloc.h"

std::string RegisterAllocator::Lookup(koopa_raw_value_t value) {
    for (auto &reg : registers) {
        if (reg.value != nullptr && reg.value == value) {
            // 更新时间戳
            reg.last_used = ++timestamp;
            return reg.name;
        }
    }
    // 未命中
    return "";
}

RegisterAllocator::RegisterInfo & RegisterAllocator::SelectRegister() {
    // 优先寻找空闲寄存器
    for (auto &reg : registers) {
        if (reg.value == nullptr && reg.local == nullptr) {
            return reg;
        }
    }
    // 第二优先级：仅缓存局部变量的寄存器
    RegisterInfo *candidate = nullptr;
    for (auto &reg : registers) {
        if (reg.value == nullptr) {
            if (candidate == nullptr || reg.last_used < candidate->last_used) {
                candidate = &reg;
            }
        }
    }

    if (candidate != nullptr) {
        return *candidate;
    }
    // 所有寄存器均被占用，采用 LRU 替换
    auto *victim = &registers[0];
    for (auto &reg : registers) {
        if (reg.last_used < victim->last_used) {
            victim = &reg;
        }
    }
    return *victim;
}

std::string RegisterAllocator::Allocate(koopa_raw_value_t value, const StackFrame &stack, std::ostream &out) {
    // 如果已经分配过，直接复用
    for (auto &reg : registers) {
        if (reg.value == value) {
            reg.last_used = ++timestamp;
            reg.dirty = true;
            return reg.name;
        }
    }
    // 选择一个寄存器
    auto &reg = SelectRegister();
    // 必要时写回原有内容
    Spill(reg, stack, out);
    // 建立新的映射
    reg.value = value;
    reg.dirty = true;
    reg.local = nullptr;
    reg.last_used = ++timestamp;
    return reg.name;
}

void RegisterAllocator::Flush(const StackFrame &stack, std::ostream &out) {
    // 写回所有脏寄存器
    for (auto &reg : registers) {
        Spill(reg, stack, out);
    }
    // 清空映射
    Clear();
}

void RegisterAllocator::Clear() {
    for (auto &reg : registers) {
        reg.value = nullptr;
        reg.dirty = false;
        reg.last_used = 0;
        reg.local = nullptr;
    }
    timestamp = 0;
}

void RegisterAllocator::Analyze(const koopa_raw_basic_block_t &bb) {
    release_after.clear();

    // 记录每条指令在当前基本块中的位置
    std::unordered_map<koopa_raw_value_t, std::size_t> positions;

    for (std::size_t i = 0; i < bb->insts.len; ++i) {
        auto value = reinterpret_cast<koopa_raw_value_t>(bb->insts.buffer[i]);
        positions[value] = i;
    }

    // 分析每个值的最后使用位置
    for (std::size_t i = 0; i < bb->insts.len; ++i) {
        auto value = reinterpret_cast<koopa_raw_value_t>(bb->insts.buffer[i]);
        // 没有返回值的指令无需分配寄存器,  alloc 对应的是实际内存对象
        if (value->ty->tag == KOOPA_RTT_UNIT || value->kind.tag == KOOPA_RVT_ALLOC) {
            continue;
        }

        std::size_t last_pos = i;
        bool cross_block = false;

        const auto &users = value->used_by;

        for (std::size_t j = 0; j < users.len; ++j) {
            auto user = reinterpret_cast<koopa_raw_value_t>(users.buffer[j]);

            auto it = positions.find(user);

            // 其他基本块仍然需要使用这个值
            if (it == positions.end()) {
                cross_block = true;
                break;
            }

            // 更新最后使用位置
            if (it->second > last_pos) {
                last_pos = it->second;
            }
        }

        // 只处理完全在当前基本块内使用的值
        if (!cross_block) {
            auto last_instruction = reinterpret_cast<koopa_raw_value_t>(bb->insts.buffer[last_pos]);
            release_after[last_instruction].push_back(value);
        }
    }
}

void RegisterAllocator::ReleaseAfter(koopa_raw_value_t instruction) {
    auto it = release_after.find(instruction);

    if (it == release_after.end()) {
        return;
    }

    // 遍历当前指令执行后可以释放的值
    for (auto value : it->second) {
        for (auto &reg : registers) {
            if (reg.value == value) {
                reg.value = nullptr;
                reg.dirty = false;
                 // 如果仍然缓存局部变量，保留使用时间
                if (reg.local == nullptr) {
                    reg.last_used = 0;
                }
                break;
            }
        }
    }
}

std::string RegisterAllocator::LookupLocal( koopa_raw_value_t local) {
    for (auto &reg : registers) {
        if (reg.local != nullptr && reg.local == local) {
            reg.last_used = ++timestamp;
            return reg.name;
        }
    }
    return "";
}

void RegisterAllocator::BindLocal(koopa_raw_value_t local, const std::string &name) {
    // 清除该变量原来的缓存
    for (auto &reg : registers) {
        if (reg.local == local) {
            reg.local = nullptr;
        }
    }
    // 建立新的缓存关系
    for (auto &reg : registers) {
        if (reg.name == name) {
            reg.local = local;
            reg.last_used = ++timestamp;
            return;
        }
    }
}

void RegisterAllocator::InvalidateLocals() {
    for (auto &reg : registers) {
        reg.local = nullptr;
    }
}

bool RegisterAllocator::ReuseLocal( koopa_raw_value_t local, koopa_raw_value_t value) {
    for (auto &reg : registers) {
        // 缓存命中，并且原来的临时值已经失效
        if (reg.local == local && reg.value == nullptr) {
            // 直接建立新的临时值映射
            reg.value = value;
            reg.dirty = true;
            reg.last_used = ++timestamp;
            return true;
        }
    }

    return false;
}

void RegisterAllocator::Spill(RegisterInfo &reg, const StackFrame &stack, std::ostream &out) {
    // 空闲或者已经写回的寄存器无需处理
    if (reg.value == nullptr || !reg.dirty) {
        return;
    }
    // 将寄存器中的值写回对应栈槽
    EmitStackStore(reg.name, stack.GetOffset(reg.value), out);
    reg.dirty = false;
}