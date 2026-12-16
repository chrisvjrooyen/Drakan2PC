#include "MiniTest.h"
#include <cstdlib>
#include <iostream>

void register_code_generator_tests();
void register_r5900_decoder_tests();
void register_pad_input_tests();
void register_ps2_runtime_io_tests();
void register_ps2_runtime_kernel_tests();
void register_ps2_runtime_interrupt_tests();
void register_ps2_memory_tests();
void register_ps2_vu1_tests();
void register_ps2_vu_tests();
void register_ps2_gs_tests();
void register_ps2_iop_tests();
void register_ps2_sif_rpc_tests();
void register_ps2_sif_dma_tests();
void register_ps2_recompiler_tests();
void register_ps2_runtime_expansion_tests();
void register_ps2_float_semantics_tests();
void reset_ps2_test_function_table();

#include <cstring>
#include <utility>

// ps2x_tests [suite...]: with no names every suite runs; with names (io, kernel, memory, ...) only those do, so a
// broken suite does not hide the result of another.
int main(int argc, char** argv) {
    MiniTest::BeforeEach(reset_ps2_test_function_table);

    const std::pair<const char*, void (*)()> suites[] = {
        {"codegen", register_code_generator_tests},
        {"decoder", register_r5900_decoder_tests},
        {"pad", register_pad_input_tests},
        {"io", register_ps2_runtime_io_tests},
        {"kernel", register_ps2_runtime_kernel_tests},
        {"interrupt", register_ps2_runtime_interrupt_tests},
        {"memory", register_ps2_memory_tests},
        {"vu1", register_ps2_vu1_tests},
        {"vu", register_ps2_vu_tests},
        {"gs", register_ps2_gs_tests},
        {"iop", register_ps2_iop_tests},
        {"sifrpc", register_ps2_sif_rpc_tests},
        {"sifdma", register_ps2_sif_dma_tests},
        {"recompiler", register_ps2_recompiler_tests},
        {"expansion", register_ps2_runtime_expansion_tests},
        {"float", register_ps2_float_semantics_tests},
    };
    int chosen = 0;
    for (int i = 1; i < argc; ++i) {
        bool known = false;
        for (const auto& [name, add] : suites) {
            if (std::strcmp(argv[i], name) == 0) {
                add();
                known = true;
                ++chosen;
            }
        }
        if (!known) {
            std::cerr << "unknown suite: " << argv[i] << "\n";
            return 2;
        }
    }
    if (chosen == 0) {
        for (const auto& [name, add] : suites) {
            add();
        }
    }
    int res = MiniTest::Run();
    std::cout.flush();
    std::cerr.flush();
    std::_Exit(res);
}
