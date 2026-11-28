// Shader translator control flow: which condition each conditional exec tests.
// COND_EXEC_PRED_CLEAN tests a bool constant, like COND_EXEC (issue #11: Tenchu Z's shadow
// receivers sit in such blocks on g_bShadowEnable; testing the predicate dropped every shadow).
// COND_PRED_EXEC tests the predicate. Synthetic microcode, no game data.
#include "gpu/xenos/translator.h"

#include <cstdio>
#include <string>
#include <vector>

using namespace tz::xenos;

namespace {
int failures = 0;

void expect(bool ok, const char* what) {
    std::printf("%s: %s\n", ok ? "pass" : "FAIL", what);
    if (!ok) ++failures;
}

// A control-flow instruction (48 bits): opcode in 44-47, exec address 0-11, count 12-14,
// bool constant 34-41, condition 42 (ucode.h).
uint64_t cfExec(uint32_t opcode, uint32_t address, uint32_t count, uint32_t boolAddress = 0, bool condition = false) {
    return (uint64_t(opcode) << 44) | (uint64_t(condition) << 42) | (uint64_t(boolAddress) << 34) |
           (uint64_t(count) << 12) | address;
}

// Packs control-flow instructions two per three dwords, as decode() reads them.
void pack(std::vector<uint32_t>& words, uint64_t first, uint64_t second) {
    words.push_back(uint32_t(first));
    words.push_back(uint32_t(first >> 32) | (uint32_t(second) << 16));
    words.push_back(uint32_t(second >> 16));
}

std::string translatePixel(uint32_t predCleanCondition) {
    constexpr uint32_t kCondExecPredClean = 13, kCondPredExec = 5, kExecEnd = 2, kNop = 0;
    std::vector<uint32_t> words;
    // Slots 0-1 hold the control flow; slot 2 is one ALU instruction (all zero: no writes).
    pack(words, cfExec(kCondExecPredClean, 2, 1, 128, predCleanCondition != 0), cfExec(kCondPredExec, 2, 1, 0, true));
    pack(words, cfExec(kExecEnd, 2, 0), cfExec(kNop, 0, 0));
    words.insert(words.end(), {0u, 0u, 0u});
    const auto translated = translate(decode(ShaderType::Pixel, words));
    if (!translated.error.empty()) std::printf("translator error: %s\n", translated.error.c_str());
    return translated.hlsl;
}
}  // namespace

int main() {
    const std::string onTrue = translatePixel(1);
    expect(onTrue.find("if (BoolConstant(128)) {") != std::string::npos,
           "COND_EXEC_PRED_CLEAN runs on its bool constant");
    expect(onTrue.find("if (p) {") != std::string::npos, "COND_PRED_EXEC runs on the predicate");
    // Exactly one block tests the predicate: the COND_PRED_EXEC one.
    expect(onTrue.find("if (p) {") == onTrue.rfind("if (p) {"), "only COND_PRED_EXEC tests the predicate");
    const std::string onFalse = translatePixel(0);
    expect(onFalse.find("if (!BoolConstant(128)) {") != std::string::npos,
           "COND_EXEC_PRED_CLEAN with condition 0 runs when the bool is clear");
    if (failures) std::printf("%d shader control-flow check(s) failed\n", failures);
    else std::printf("Shader control-flow checks passed.\n");
    return failures ? 1 : 0;
}
