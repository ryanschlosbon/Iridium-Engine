// Compiler code-generation canary. MSVC 19.52.37029 (toolset 14.52.37025) at
// /O2 omits the zero-extension of a uint32_t loop index initialised from a
// {uint32_t, uint32_t} argument passed packed in one register: the first
// iteration indexes with (end << 32 | begin) and reads far outside the array.
// It took down TaskSystem::parallelFor loops (TransformSystemTests) and
// VirtualShadowMapTests in Release. The shape below mirrors parallelFor's
// FunctionTaskSet<Reference>; with an affected compiler it crashes (access
// violation) instead of printing "passed". Meaningful in optimized builds.
#include <cstdint>
#include <cstdio>
#include <vector>

namespace {

    struct Range {
        uint32_t begin;
        uint32_t end;
    };

    struct Component {
        float local[16];
        float world[16];
        int dirty;
        float pad[9];
    };

    struct Task {
        virtual ~Task() = default;
        virtual void execute(Range range, uint32_t thread) = 0;
    };

    template <class Fn>
    struct FunctionTask final : Task {
        explicit FunctionTask(Fn fn) : fn_(fn) {}
        void execute(Range range, uint32_t thread) override { fn_(range, thread); }
        Fn fn_;
    };

    __declspec(noinline) void run(Task& task, Range range) {
        task.execute(range, 0);
    }

    __declspec(noinline) void updateLocal(Component& component) {
        component.local[0] += 1.0f;
    }

    struct System {
        std::vector<uint32_t> scratch;

        __declspec(noinline) void update(std::vector<Component>& components, Range range) {
            const auto updateRoot = [&components, this](size_t root) {
                Component& component = components[scratch[root]];
                updateLocal(component);
                for (int index = 0; index < 16; ++index)
                    component.world[index] = component.local[index];
            };
            auto body = [&updateRoot](Range taskRange, uint32_t) {
                for (uint32_t root = taskRange.begin; root < taskRange.end; ++root)
                    updateRoot(root);
            };
            struct Reference {
                decltype(body)* fn;
                void operator()(Range taskRange, uint32_t thread) const {
                    (*fn)(taskRange, thread);
                }
            };
            FunctionTask<Reference> task(Reference{ &body });
            run(task, range);
        }
    };

} // namespace

int main() {
    std::vector<Component> components(1000);
    System system;
    for (uint32_t index = 0; index < 1000; ++index) system.scratch.push_back(index);
    system.update(components, Range{ 3, 400 });
    int failures = 0;
    for (uint32_t index = 0; index < 1000; ++index) {
        const float expected = index >= 3 && index < 400 ? 1.0f : 0.0f;
        if (components[index].world[0] != expected) ++failures;
    }
    if (failures != 0) {
        std::fprintf(stderr, "CompilerCodegenCanaryTests: %d wrong components\n", failures);
        return 1;
    }
    std::printf("CompilerCodegenCanaryTests passed\n");
    return 0;
}
