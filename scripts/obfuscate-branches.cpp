#include "llvm/ADT/StringSwitch.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/Module.h"
#include "llvm/Passes/PassBuilder.h"
#include "llvm/Passes/PassPlugin.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/raw_ostream.h"

using namespace llvm;

namespace {
bool selected(StringRef name) {
    return StringSwitch<bool>(name.split('.').first)
        .Cases("request_android_books", "android_books_receipt", "draw_android_books", true)
        .Cases("kl_dav_set", "kl_auto_sync_checkpoint", true)
        .Default(false);
}

std::string sectionName(StringRef name) {
    uint64_t hash = 0x95a4576c083df6b1ULL;
    for (unsigned char byte : name.bytes()) {
        hash ^= byte;
        hash *= 0x100000001b3ULL;
    }
    return ".text.kl." + utohexstr(hash, true);
}

// Keep the same successors and predecessors, so PHI nodes retain their inputs.
// A volatile target load keeps the indirect jump through later optimization.
void indirectBranch(BranchInst &branch, bool swap) {
    IRBuilder<> builder(&branch);
    Module &module = *branch.getModule();
    Value *condition = branch.getCondition();
    BasicBlock *onTrue = branch.getSuccessor(0);
    BasicBlock *onFalse = branch.getSuccessor(1);
    Constant *targets[] = {
        BlockAddress::get(swap ? onTrue : onFalse),
        BlockAddress::get(swap ? onFalse : onTrue),
    };
    auto *tableType = ArrayType::get(builder.getPtrTy(), 2);
    auto *table = new GlobalVariable(module, tableType, true, GlobalValue::PrivateLinkage,
                                     ConstantArray::get(tableType, targets));
    Value *index = builder.CreateZExt(condition, builder.getInt32Ty());
    if (swap) index = builder.CreateXor(index, builder.getInt32(1));
    Value *entry = builder.CreateInBoundsGEP(tableType, table, {builder.getInt32(0), index});
    Value *address = builder.CreateLoad(builder.getPtrTy(), entry, true);
    IndirectBrInst *jump = builder.CreateIndirectBr(address, 2);
    jump->setDebugLoc(branch.getDebugLoc());
    jump->addDestination(onTrue);
    jump->addDestination(onFalse);
    branch.eraseFromParent();
}

class ObfuscateBranches : public PassInfoMixin<ObfuscateBranches> {
public:
    PreservedAnalyses run(Module &module, ModuleAnalysisManager &) {
        unsigned replaced = 0;
        for (Function &function : module) {
            if (!function.isDeclaration() && !function.hasSection())
                function.setSection(sectionName(function.getName()));
            if (!selected(function.getName())) continue;
            for (BasicBlock &block : function) {
                auto *branch = dyn_cast<BranchInst>(block.getTerminator());
                if (!branch || !branch->isConditional() || branch->getSuccessor(0) == branch->getSuccessor(1))
                    continue;
                indirectBranch(*branch, replaced % 2 != 0);
                ++replaced;
            }
        }
        if (!replaced) report_fatal_error("no Kindle branches selected for obfuscation");
        errs() << "Obfuscated " << replaced << " conditional branches\n";
        return PreservedAnalyses::none();
    }
};
}

extern "C" LLVM_ATTRIBUTE_WEAK PassPluginLibraryInfo llvmGetPassPluginInfo() {
    return {LLVM_PLUGIN_API_VERSION, "Kindle branch obfuscation", LLVM_VERSION_STRING,
            [](PassBuilder &builder) {
                builder.registerPipelineParsingCallback(
                    [](StringRef name, ModulePassManager &passes, ArrayRef<PassBuilder::PipelineElement>) {
                        if (name != "kindle-obfuscate-branches") return false;
                        passes.addPass(ObfuscateBranches());
                        return true;
                    });
            }};
}
